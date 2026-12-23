#define _DEFAULT_SOURCE
#include "linux_demo.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <video/artinchip_fb.h>
#include "fusion_display.h"
#include "h264_unit.h"
#include "mpp_decoder.h"
#include "rtcp_linux.h"

enum
{
    FRAME_COUNT = 3,
    FRAME_CAP = 1024 * 1024,
    CONFIG_CAP = 16 * 1024
};
typedef struct
{
    uint8_t *bytes;
    size_t size;
    uint64_t timestamp;
    bool idr;
} encoded_frame_t;

static struct
{
    int fd;
    uint16_t width, height;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t ready;
    encoded_frame_t frames[FRAME_COUNT];
    unsigned first, count, generation;
    unsigned overflows, duplicates, skipped, coalesced, resets, disconnects, epoch;
    uint64_t session, retry_at;
    uint32_t stream;
    bool running, stopping, streaming, waiting_idr, failed;
    atomic_bool visible, needs_keyframe;
    uint8_t config[CONFIG_CAP];
    size_t config_size;
} video = {
    .fd = -1,
    .mutex = PTHREAD_MUTEX_INITIALIZER,
    .ready = PTHREAD_COND_INITIALIZER,
};

static void report(const char *reason, int result, unsigned count)
{
    if (count && (count & (count - 1)))
        return;
    fprintf(stderr, "carplay: video reason=%s rc=%d session=%llu stream=%u decoder=%u depth=%u "
                    "overflow=%u duplicate=%u skipped=%u coalesced=%u reset=%u disconnect=%u\n",
            reason, result, (unsigned long long)video.session, video.stream, video.generation,
            video.count, video.overflows, video.duplicates, video.skipped, video.coalesced, video.resets, video.disconnects);
}

static void discard_queue(void)
{
    video.first = 0;
    video.count = 0;
    video.waiting_idr = true;
    atomic_store(&video.needs_keyframe, true);
}

static void reset_decoder(const char *reason, int result)
{
    discard_queue();
    ++video.generation;
    ++video.resets;
    report(reason, result, 0);
    pthread_cond_signal(&video.ready);
}

void demo_video_source(uint64_t session, uint32_t stream)
{
    pthread_mutex_lock(&video.mutex);
    video.session = session;
    video.stream = stream;
    pthread_mutex_unlock(&video.mutex);
}

unsigned demo_video_generation(void)
{
    pthread_mutex_lock(&video.mutex);
    unsigned generation = video.generation;
    pthread_mutex_unlock(&video.mutex);
    return generation;
}

void demo_video_resync(int error)
{
    pthread_mutex_lock(&video.mutex);
    report("video-ipc-disconnect", error, ++video.disconnects);
    discard_queue();
    pthread_mutex_unlock(&video.mutex);
}

demo_video_result_t demo_video_enqueue(bool configuration, const uint8_t *bytes, size_t size, uint64_t timestamp_us)
{
    if (!bytes || !size || !video.running || timestamp_us > INT64_MAX || (configuration && size > CONFIG_CAP))
        return DEMO_VIDEO_FATAL;
    demo_video_result_t result = DEMO_VIDEO_QUEUED;
    pthread_mutex_lock(&video.mutex);
    if (video.failed)
        result = DEMO_VIDEO_FATAL;
    else if (configuration)
    {
        if (video.config_size == size && !memcmp(video.config, bytes, size))
        {
            ++video.duplicates;
            result = DEMO_VIDEO_DUPLICATE;
        }
        else
        {
            memcpy(video.config, bytes, size);
            video.config_size = size;
            reset_decoder("configuration", 0);
        }
    }
    else
    {
        bool idr = size <= FRAME_CAP && h264_starts_idr(bytes, size);
        if (video.count == FRAME_COUNT || size > FRAME_CAP)
        {
            report(size > FRAME_CAP ? "oversize" : "queue-overflow", 0, ++video.overflows);
            discard_queue();
            result = DEMO_VIDEO_OVERFLOW;
        }
        if ((!video.waiting_idr || idr) && size <= FRAME_CAP && video.config_size)
        {
            unsigned next = (video.first + video.count) % FRAME_COUNT;
            encoded_frame_t *frame = &video.frames[next];
            memcpy(frame->bytes, bytes, size);
            frame->size = size;
            frame->timestamp = timestamp_us;
            frame->idr = idr;
            ++video.count;
            video.waiting_idr = false;
            atomic_store(&video.needs_keyframe, false);
            result = DEMO_VIDEO_QUEUED;
            pthread_cond_signal(&video.ready);
        }
        else
        {
            ++video.skipped;
            if (result != DEMO_VIDEO_OVERFLOW)
                result = DEMO_VIDEO_WAIT_IDR;
        }
    }
    pthread_mutex_unlock(&video.mutex);
    return result;
}

static int packet_in(rtcp_video_message_type_t type, uint8_t *bytes, size_t size,
                     size_t prefix, uint64_t timestamp, uint64_t arrival, void *context)
{
    (void)prefix;
    (void)arrival;
    (void)context;
    return demo_video_enqueue(type == RTCP_VIDEO_CONFIG_H264, bytes, size, timestamp / 1000) == DEMO_VIDEO_FATAL
               ? RTCP_EINVAL
               : RTCP_OK;
}

static struct mpp_decoder *open_decoder(void)
{
    struct decode_config config = {
        .pix_fmt = MPP_FMT_YUV420P,
        .bitstream_buffer_size = 2 * FRAME_CAP,
        .packet_count = 4,
        .extra_frame_num = 2,
    };
    struct mpp_decoder *decoder = mpp_decoder_create(MPP_CODEC_VIDEO_DECODER_H264);
    if (decoder && mpp_decoder_init(decoder, &config) == DEC_OK)
        return decoder;
    if (decoder)
        mpp_decoder_destory(decoder);
    return NULL;
}

static int submit(struct mpp_decoder *decoder, const encoded_frame_t *frame, unsigned flags)
{
    struct mpp_packet packet = { 0 };
    int result = mpp_decoder_get_packet(decoder, &packet, (int)frame->size);
    if (result != DEC_OK)
        return result;
    memcpy(packet.data, frame->bytes, frame->size);
    packet.size = (int)frame->size;
    packet.flag = flags;
    packet.pts = (long long)frame->timestamp;
    return mpp_decoder_put_packet(decoder, &packet);
}

static int layer(struct mpp_frame *frame, rtcp_display_rect_t *destination,
                 rtcp_display_rect_t *viewport, uint32_t *layout_generation)
{
    struct aicfb_layer_data data = { .layer_id = AICFB_LAYER_TYPE_VIDEO };
    if (frame)
    {
        data.enable = 1;
        data.buf = frame->buf;
        const struct mpp_buf *buffer = &frame->buf;
        if (!carplay_fusion_video_target(video.width, video.height, viewport, layout_generation) ||
            !rtcp_display_fit(viewport, buffer->crop_en ? buffer->crop.width : buffer->size.width,
                              buffer->crop_en ? buffer->crop.height : buffer->size.height, destination))
            return -1;
        data.pos.x = destination->x;
        data.pos.y = destination->y;
        data.scale_size.width = destination->width;
        data.scale_size.height = destination->height;
    }
    return ioctl(video.fd, AICFB_UPDATE_LAYER_CONFIG, &data);
}

static void remove_buffers(struct mpp_frame *frame, unsigned planes)
{
    while (planes > 0)
    {
        struct dma_buf_info buffer = { .fd = frame->buf.fd[--planes] };
        ioctl(video.fd, AICFB_RM_DMABUF, &buffer);
    }
}

typedef struct
{
    struct mpp_frame frame;
    struct mpp_decoder *owner;
} scanout_t;

static int retire(scanout_t *held, struct mpp_decoder *decoder)
{
    if (!held->owner)
        return DEC_OK;
    remove_buffers(&held->frame, 3);
    int result = mpp_decoder_put_frame(held->owner, &held->frame);
    if (held->owner != decoder)
        mpp_decoder_destory(held->owner);
    held->owner = NULL;
    return result;
}

static bool fence(void)
{
    for (unsigned attempt = 0; attempt < 3; ++attempt)
        if (!ioctl(video.fd, AICFB_WAIT_FOR_VSYNC, 0))
            return true;
    return false;
}

static int show_frame(struct mpp_frame *frame, scanout_t *held, scanout_t *pending,
                      struct mpp_decoder *decoder, unsigned generation)
{
    if (frame->buf.format != MPP_FMT_YUV420P || (frame->flags & FRAME_FLAG_ERROR))
    {
        mpp_decoder_put_frame(decoder, frame);
        return RTCP_EIO;
    }
    pthread_mutex_lock(&video.mutex);
    bool behind = held->owner == decoder && video.count >= 2;
    if (behind)
        ++video.coalesced;
    pthread_mutex_unlock(&video.mutex);
    if (behind)
        return mpp_decoder_put_frame(decoder, frame);
    unsigned plane = 0;
    while (plane < 3)
    {
        struct dma_buf_info buffer = { .fd = frame->buf.fd[plane] };
        if (ioctl(video.fd, AICFB_ADD_DMABUF, &buffer) < 0)
            break;
        ++plane;
    }
    rtcp_display_rect_t destination, viewport;
    uint32_t layout_generation;
    pthread_mutex_lock(&video.mutex);
    bool current = generation == video.generation && !video.stopping;
    bool submitted = current && plane == 3 && layer(frame, &destination, &viewport, &layout_generation) == 0;
    pthread_mutex_unlock(&video.mutex);
    if (!submitted)
    {
        remove_buffers(frame, plane);
        int result = mpp_decoder_put_frame(decoder, frame);
        return current ? RTCP_EIO : result;
    }
    *pending = (scanout_t){ .frame = *frame, .owner = decoder };
    if (!fence())
        return RTCP_EIO;
    if (!held->owner)
        fprintf(stderr, "carplay: video source %ux%u, viewport %ux%u, output %ux%u\n",
                frame->buf.crop_en ? frame->buf.crop.width : frame->buf.size.width,
                frame->buf.crop_en ? frame->buf.crop.height : frame->buf.size.height,
                viewport.width, viewport.height, destination.width, destination.height);
    int result = retire(held, decoder);
    *held = *pending;
    pending->owner = NULL;
    pthread_mutex_lock(&video.mutex);
    if (generation == video.generation && !video.stopping)
    {
        carplay_fusion_video_latched(&destination, viewport.width, viewport.height, layout_generation,
                                     (uint32_t)rtcp_os_linux.now_ms(), true);
        atomic_store(&video.visible, true);
    }
    pthread_mutex_unlock(&video.mutex);
    return result;
}

static bool release_output(struct mpp_decoder *decoder, scanout_t *held, scanout_t *pending)
{
    if (held->owner || pending->owner)
    {
        if (layer(NULL, NULL, NULL, NULL) < 0 || !fence())
            return false;
        retire(held, decoder);
        retire(pending, decoder);
    }
    return true;
}

static int decode_packet(struct mpp_decoder *decoder, scanout_t *held, scanout_t *pending,
                         unsigned generation, const char **stage)
{
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        *stage = "decode";
        int result = mpp_decoder_decode(decoder);
        if (result != DEC_OK && result != DEC_NO_EMPTY_FRAME && result != DEC_NO_READY_PACKET)
            return result;
        for (unsigned index = 0; index < FRAME_COUNT; ++index)
        {
            struct mpp_frame frame;
            *stage = "get-frame";
            int status = mpp_decoder_get_frame(decoder, &frame);
            if (status == DEC_NO_RENDER_FRAME || status == DEC_ERR_FM_NOT_CREATE)
                break;
            if (status != DEC_OK)
                return status;
            *stage = "present";
            status = show_frame(&frame, held, pending, decoder, generation);
            if (status != DEC_OK)
                return status;
        }
        if (result != DEC_NO_EMPTY_FRAME)
            return DEC_OK;
    }
    *stage = "frame-starvation";
    return DEC_NO_EMPTY_FRAME;
}

static void *decode(void *context)
{
    struct mpp_decoder *decoder = context;
    scanout_t held = { 0 }, pending = { 0 };
    uint8_t extra[CONFIG_CAP];
    unsigned generation = 0, epoch = 0, packet_retries = 0;
    bool configured = false;
    for (;;)
    {
        pthread_mutex_lock(&video.mutex);
        while (!video.count && generation == video.generation && !video.stopping)
            pthread_cond_wait(&video.ready, &video.mutex);
        if (video.stopping)
        {
            pthread_mutex_unlock(&video.mutex);
            break;
        }
        if (generation != video.generation)
        {
            generation = video.generation;
            packet_retries = 0;
            bool ended = epoch != video.epoch;
            epoch = video.epoch;
            pthread_mutex_unlock(&video.mutex);
            if ((ended || pending.owner) && !release_output(decoder, &held, &pending))
                break;
            if (configured && decoder && decoder != held.owner)
                mpp_decoder_destory(decoder);
            if (configured)
                decoder = NULL;
            configured = false;
            continue;
        }
        const char *stage = "configure";
        int result;
        if (!configured)
        {
            encoded_frame_t config = { .bytes = extra, .size = video.config_size };
            memcpy(extra, video.config, config.size);
            pthread_mutex_unlock(&video.mutex);
            if (!decoder)
                decoder = open_decoder();
            configured = true;
            result = decoder ? submit(decoder, &config, 0) : RTCP_EIO;
            if (result == DEC_OK)
                result = mpp_decoder_decode(decoder);
        }
        else
        {
            encoded_frame_t *frame = &video.frames[video.first];
            stage = "submit";
            result = submit(decoder, frame, frame->idr ? PACKET_FLAG_KEY : 0);
            bool drain = result == DEC_NO_EMPTY_PACKET && packet_retries < 2;
            if (drain)
                ++packet_retries;
            else
            {
                packet_retries = 0;
                video.first = (video.first + 1) % FRAME_COUNT;
                --video.count;
            }
            pthread_mutex_unlock(&video.mutex);
            if (result == DEC_OK || drain)
                result = decode_packet(decoder, &held, &pending, generation, &stage);
        }
        if (result != DEC_OK)
        {
            pthread_mutex_lock(&video.mutex);
            if (generation == video.generation)
                reset_decoder(stage, result);
            pthread_mutex_unlock(&video.mutex);
        }
    }
    bool released = release_output(decoder, &held, &pending);
    if (decoder && released)
        mpp_decoder_destory(decoder);
    pthread_mutex_lock(&video.mutex);
    video.failed = !video.stopping || !released;
    if (video.failed)
        report("display-fence-failure", RTCP_EIO, 0);
    atomic_store(&video.visible, false);
    carplay_fusion_video_stopped();
    pthread_mutex_unlock(&video.mutex);
    return NULL;
}

int demo_video_open(const demo_options_t *options, rtcp_media_backend_t *media)
{
    if (video.running || video.failed)
        return RTCP_EIO;
    video.stopping = video.streaming = false;
    video.config_size = video.count = video.first = 0;
    video.retry_at = 0;
    atomic_store(&video.needs_keyframe, false);
    video.fd = open(options->framebuffer, O_RDWR | O_CLOEXEC);
    if (video.fd < 0)
        return RTCP_EIO;
    struct mpp_decoder *decoder = open_decoder();
    if (!decoder)
        return RTCP_EIO;
    video.width = options->width;
    video.height = options->height;
    if (carplay_fusion_init(video.width, video.height) != RTCP_OK)
    {
        mpp_decoder_destory(decoder);
        return RTCP_ENOTSUP;
    }
    carplay_fusion_set_mode(CARPLAY_FULLSCREEN);
    carplay_fusion_set_vehicle(&(carplay_vehicle_sample_t){ 0 });
    video.waiting_idr = true;
    for (unsigned index = 0; index < FRAME_COUNT; ++index)
    {
        video.frames[index].bytes = malloc(FRAME_CAP);
        if (!video.frames[index].bytes)
        {
            mpp_decoder_destory(decoder);
            return RTCP_ENOMEM;
        }
    }
    if (pthread_create(&video.thread, NULL, decode, decoder) != 0)
    {
        mpp_decoder_destory(decoder);
        return RTCP_EIO;
    }
    video.running = true;
    media->on_video = packet_in;
    return RTCP_OK;
}

void demo_video_session(bool live)
{
    if (!video.running || video.streaming == live)
        return;
    video.streaming = live;
    if (!live)
    {
        pthread_mutex_lock(&video.mutex);
        video.config_size = 0;
        ++video.epoch;
        reset_decoder("stream-ended", 0);
        atomic_store(&video.visible, false);
        atomic_store(&video.needs_keyframe, false);
        video.retry_at = 0;
        carplay_fusion_video_stopped();
        pthread_mutex_unlock(&video.mutex);
    }
}

bool demo_video_needs_keyframe(void)
{
    if (!atomic_load(&video.needs_keyframe))
        return false;
    uint64_t now = rtcp_os_linux.now_ms();
    if (now < video.retry_at)
        return false;
    video.retry_at = now + 500;
    return true;
}

bool demo_video_visible(void)
{
    return atomic_load(&video.visible);
}

void demo_video_close(void)
{
    if (video.running)
    {
        pthread_mutex_lock(&video.mutex);
        video.stopping = true;
        pthread_cond_signal(&video.ready);
        pthread_mutex_unlock(&video.mutex);
        pthread_join(video.thread, NULL);
        video.running = false;
    }
    for (unsigned index = 0; index < FRAME_COUNT; ++index)
    {
        free(video.frames[index].bytes);
        video.frames[index].bytes = NULL;
    }
    if (video.fd >= 0)
        close(video.fd);
    video.fd = -1;
}

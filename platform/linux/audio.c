#define _DEFAULT_SOURCE
#include "linux_demo.h"

#include <alsa/asoundlib.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "airplay_audio_sender.h"
#include "audio_codec.h"
#include "audio_focus.h"
#include "audio_jitter.h"
#include "audio_mixer.h"
#include "rtcp_linux.h"

enum
{
    QUEUE_SIZE = 32,
    PAYLOAD_MAX = 4096,
    MIXER_CAPACITY = 4096,
    PERIOD_FRAMES = 480,
    PCM_SAMPLES = 11520,
    REORDER_US = 20000,
    STARTUP_US = 60000,
    IDLE_US = 150000,
    PLAYBACK_IDLE_MS = 250,
    SHORT_CLIP_MS = 30
};

#ifdef PROJECTION_ANDROIDAUTO
enum
{
    MIC_BLOCK_FRAMES = 320,
    MIC_BLOCK_COUNT = 4
};
static struct
{
    uint8_t blocks[MIC_BLOCK_COUNT][MIC_BLOCK_FRAMES * 2];
    uint64_t timestamps[MIC_BLOCK_COUNT];
    atomic_uint produced, consumed;
    atomic_bool failed;
} pcm_input;
#endif
typedef struct
{
    rtcp_audio_format_t format;
    unsigned slot, generation;
    size_t size;
    uint8_t bytes[PAYLOAD_MAX];
} audio_packet_t;

typedef struct
{
    rtcp_audio_decoder_t *decoder;
    rtcp_audio_format_t format;
    unsigned generation;
} audio_lane_t;

typedef struct
{
    rtcp_audio_jitter_t *queue;
    rtcp_audio_format_t format;
    uint64_t start, last;
} wireless_lane_t;

static struct
{
    pthread_mutex_t mutex;
    pthread_t worker;
    const char *name;
    snd_pcm_t *device;
    rtcp_audio_mixer_t *mixer;
    audio_packet_t queue[QUEUE_SIZE];
    unsigned first, count, generations[RTCP_AUDIO_MAX_STREAMS];
    unsigned gain;
    wireless_lane_t media[RTCP_AUDIO_MAX_STREAMS];
    rtcp_audio_stats_t previous;
    bool wireless;
    atomic_uint rejected, decode_errors, xruns, stale, gap_us, written;
    atomic_int pcm_error;
    bool mute, duck, running;
    rtcp_audio_focus_t focus;
    atomic_bool stopping;
} player = { .mutex = PTHREAD_MUTEX_INITIALIZER, .gain = 32768 };

static struct
{
    const char *name;
    snd_pcm_t *device;
    airplay_audio_sender_t *sender;
    rtcp_audio_input_config_t config;
    pthread_t worker;
    int fd;
    atomic_bool stopping;
    bool running;
} microphone = { .fd = -1 };

static atomic_uint local_volume = 100;
static atomic_bool mic_muted;

void demo_audio_set_local_volume(unsigned percent)
{
    atomic_store(&local_volume, percent);
}

void demo_audio_set_mic_muted(bool muted)
{
    atomic_store(&mic_muted, muted);
}

static snd_pcm_t *open_pcm(const char *name, snd_pcm_stream_t direction, unsigned rate, unsigned channels)
{
    snd_pcm_t *pcm;
    int result = snd_pcm_open(&pcm, name, direction, SND_PCM_NONBLOCK);
    if (result >= 0)
    {
        result = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                                    channels, rate, 1, 40000);
        if (result == 0)
            return pcm;
        snd_pcm_close(pcm);
    }
    if (direction == SND_PCM_STREAM_PLAYBACK)
        atomic_store(&player.pcm_error, result);
    return NULL;
}

static void enqueue(unsigned slot, const uint8_t *bytes, size_t size, const rtcp_audio_format_t *format)
{
    audio_packet_t *packet = &player.queue[(player.first + player.count++) % QUEUE_SIZE];
    packet->slot = slot;
    packet->generation = player.generations[slot];
    packet->format = *format;
    packet->size = size;
    memcpy(packet->bytes, bytes, size);
}

bool demo_audio_queue_pcm(const rtcp_audio_format_t *format, const uint8_t *bytes, size_t size,
                          const volatile sig_atomic_t *stop)
{
    if (!bytes || !format || format->codec != RTCP_AUDIO_LPCM || (format->channels != 1 && format->channels != 2) || !size || size > QUEUE_SIZE * PAYLOAD_MAX || size % (2 * format->channels) || format->stream_slot >= RTCP_AUDIO_MAX_STREAMS)
        return false;
    unsigned required = (unsigned)((size + PAYLOAD_MAX - 1) / PAYLOAD_MAX);
    uint64_t deadline = rtcp_os_linux.now_ms() + 500;
    do
    {
        pthread_mutex_lock(&player.mutex);
        if (QUEUE_SIZE - player.count >= required)
        {
            while (size)
            {
                size_t chunk = size < PAYLOAD_MAX ? size : PAYLOAD_MAX;
                enqueue(format->stream_slot, bytes, chunk, format);
                bytes += chunk;
                size -= chunk;
            }
            pthread_mutex_unlock(&player.mutex);
            return true;
        }
        pthread_mutex_unlock(&player.mutex);
        rtcp_os_linux.sleep_ms(4);
    } while (!*stop && rtcp_os_linux.now_ms() < deadline);
    return false;
}

static void reset_media(unsigned slot)
{
    wireless_lane_t *lane = &player.media[slot];
    rtcp_audio_jitter_destroy(lane->queue);
    *lane = (wireless_lane_t){ 0 };
    ++player.generations[slot];
}

void demo_audio_transport(bool wireless)
{
    pthread_mutex_lock(&player.mutex);
    for (unsigned slot = 0; slot < RTCP_AUDIO_MAX_STREAMS; ++slot)
        reset_media(slot);
    player.first = player.count = 0;
    player.wireless = wireless;
    player.previous = (rtcp_audio_stats_t){ 0 };
    pthread_mutex_unlock(&player.mutex);
}

static int push_media(unsigned slot, const uint8_t *bytes, size_t size, const rtcp_audio_format_t *format,
                      uint32_t timestamp, uint64_t arrival)
{
    wireless_lane_t *lane = &player.media[slot];
    if (!arrival)
        arrival = rtcp_os_linux.now_us();
    if (lane->queue && (lane->format.codec != format->codec || lane->format.channels != format->channels ||
                        lane->format.sample_rate != format->sample_rate))
        reset_media(slot);
    if (!lane->queue)
    {
        lane->queue = rtcp_audio_jitter_create(QUEUE_SIZE, REORDER_US);
        if (!lane->queue)
            return RTCP_ENOMEM;
        lane->format = *format;
    }
    if (!lane->last || arrival > lane->last + IDLE_US)
    {
        rtcp_audio_jitter_stats_t stats;
        rtcp_audio_jitter_stats(lane->queue, &stats);
        if (!stats.queued)
        {
            rtcp_audio_jitter_flush(lane->queue);
            lane->start = arrival + STARTUP_US;
        }
    }
    if (lane->last && arrival > lane->last && arrival - lane->last > atomic_load(&player.gap_us))
        atomic_store(&player.gap_us, (unsigned)(arrival - lane->last));
    lane->last = arrival;
    return rtcp_audio_jitter_push(lane->queue, bytes, size, timestamp, arrival);
}

static bool pop_media(audio_packet_t *packet)
{
    if (!player.wireless)
        return false;
    uint64_t now = rtcp_os_linux.now_us();
    for (unsigned slot = 0; slot < RTCP_AUDIO_MAX_STREAMS; ++slot)
    {
        wireless_lane_t *lane = &player.media[slot];
        if (!lane->queue || now < lane->start)
            continue;
        uint32_t timestamp;
        int size = rtcp_audio_jitter_pop(lane->queue, packet->bytes, sizeof(packet->bytes), &timestamp, now);
        if (size <= 0)
            continue;
        packet->slot = slot;
        packet->generation = player.generations[slot];
        packet->format = lane->format;
        packet->size = (size_t)size;
        return true;
    }
    return false;
}

static int push(uint16_t type, const uint8_t *bytes, size_t size, const rtcp_audio_format_t *format,
                uint32_t timestamp, uint64_t arrival, void *context)
{
    (void)context;
    unsigned slot = format->stream_slot_valid ? format->stream_slot : (type == RTCP_AUDIO_STREAM_HIGH ? 2U : type == RTCP_AUDIO_STREAM_ALT ? 1U
                                                                                                                                           : 0U);
    if (slot >= RTCP_AUDIO_MAX_STREAMS || !size || size > PAYLOAD_MAX)
        return RTCP_EINVAL;
    pthread_mutex_lock(&player.mutex);
    int result = RTCP_ENOMEM;
    if (player.wireless && (slot == 2 || slot == 7))
        result = push_media(slot, bytes, size, format, timestamp, arrival);
    else if (player.count < QUEUE_SIZE)
    {
        enqueue(slot, bytes, size, format);
        result = RTCP_OK;
    }
    pthread_mutex_unlock(&player.mutex);
    if (result == RTCP_ENOMEM)
        atomic_fetch_add(&player.rejected, 1);
    else if (result != RTCP_OK)
        atomic_fetch_add(&player.stale, 1);
    return result;
}

static void stop_lane(unsigned slot, uint16_t type, void *context)
{
    (void)type;
    (void)context;
    if (slot < RTCP_AUDIO_MAX_STREAMS)
    {
        pthread_mutex_lock(&player.mutex);
        reset_media(slot);
        pthread_mutex_unlock(&player.mutex);
    }
}

static void update_modes(const rtcp_audio_modes_t *modes, void *context)
{
    (void)context;
    pthread_mutex_lock(&player.mutex);
    if (modes->has_call)
        player.focus.call_active = modes->call_active;
    if (modes->has_speech)
        player.focus.siri_active = modes->speech_mode == 1 || modes->speech_mode == 2;
    if (modes->has_main_audio)
        player.focus.remote_audio_entity = modes->main_audio_entity;
    pthread_mutex_unlock(&player.mutex);
}

static bool duck(bool active, float db, uint32_t duration, void *context)
{
    (void)db;
    (void)duration;
    (void)context;
    pthread_mutex_lock(&player.mutex);
    player.duck = active;
    pthread_mutex_unlock(&player.mutex);
    return true;
}

static void volume(float db, void *context)
{
    (void)context;
    if (!isfinite(db) || db > 0)
        return;
    pthread_mutex_lock(&player.mutex);
    player.mute = db <= -144;
    player.gain = (unsigned)(32768 * powf(10, db / 20));
    pthread_mutex_unlock(&player.mutex);
}

static size_t decode(audio_lane_t *lane, const audio_packet_t *packet, int16_t *pcm)
{
    const rtcp_audio_format_t *format = &packet->format;
    if (!lane->decoder || lane->format.sample_rate != format->sample_rate ||
        lane->format.channels != format->channels || lane->format.codec != format->codec)
    {
        rtcp_audio_decoder_destroy(lane->decoder);
        lane->decoder = NULL;
        rtcp_audio_mixer_flush(player.mixer, packet->slot);
        if (rtcp_audio_decoder_create(format, &lane->decoder) != RTCP_OK)
        {
            atomic_fetch_add(&player.decode_errors, 1);
            return 0;
        }
        lane->format = *format;
        rtcp_audio_mixer_clock(player.mixer, packet->slot, format->sample_rate / 25);
    }
    size_t samples = 0;
    if (rtcp_audio_decoder_decode(lane->decoder, packet->bytes, packet->size, pcm,
                                  PCM_SAMPLES, &samples) != RTCP_OK)
    {
        atomic_fetch_add(&player.decode_errors, 1);
        return 0;
    }
    return samples / format->channels;
}

static void close_playback(void)
{
    if (player.device)
    {
        snd_pcm_drop(player.device);
        snd_pcm_close(player.device);
        player.device = NULL;
    }
}

static void recover_playback(snd_pcm_sframes_t error)
{
    if (error == -EPIPE)
        atomic_fetch_add(&player.xruns, 1);
    int result = snd_pcm_recover(player.device, (int)error, 1);
    if (result < 0)
    {
        atomic_store(&player.pcm_error, result);
        close_playback();
    }
}

#ifndef PROJECTION_AA_ONLY
void demo_audio_report(rtcp_receiver_t *receiver, const char *interface)
{
    unsigned rejected = atomic_exchange(&player.rejected, 0);
    unsigned errors = atomic_exchange(&player.decode_errors, 0);
    unsigned xruns = atomic_exchange(&player.xruns, 0);
    unsigned stale = atomic_exchange(&player.stale, 0);
    unsigned gap = atomic_exchange(&player.gap_us, 0);
    unsigned written = atomic_exchange(&player.written, 0);
    int pcm_error = atomic_exchange(&player.pcm_error, 0);
    bool report = rejected || errors || xruns || stale || gap >= 40000 || pcm_error;
    rtcp_receiver_diagnostics_t diagnostics;
    if (receiver && player.wireless && rtcp_receiver_get_diagnostics(receiver, &diagnostics) == RTCP_OK)
    {
        const rtcp_audio_stats_t *audio = &diagnostics.audio;
        const rtcp_audio_stats_t *previous = &player.previous;
        report |= audio->active_streams && (audio->active_streams != previous->active_streams ||
                                            audio->sequence_missing != previous->sequence_missing ||
                                            audio->sequence_reordered != previous->sequence_reordered ||
                                            audio->auth_failures != previous->auth_failures || audio->replay_drops != previous->replay_drops ||
                                            audio->malformed != previous->malformed || audio->sink_rejected != previous->sink_rejected ||
                                            (audio->poll_gap_max_us >= 40000 && audio->poll_gap_max_us > previous->poll_gap_max_us));
        player.previous = *audio;
        if (audio->active_streams && report)
            fprintf(stderr, "carplay: wireless RTP rx=%u delivered=%u missing=%u reordered=%u auth_fail=%u replay=%u malformed=%u sink_rejected=%u poll_max_us=%u\n",
                    audio->datagrams, audio->delivered, audio->sequence_missing, audio->sequence_reordered,
                    audio->auth_failures, audio->replay_drops, audio->malformed, audio->sink_rejected, audio->poll_gap_max_us);
    }
    if (report)
        fprintf(stderr, "carplay: audio if=%s queue_full=%u decode_errors=%u alsa_xruns=%u late_or_dup=%u gap_us=%u written=%u pcm_error=%d\n",
                interface, rejected, errors, xruns, stale, gap, written, pcm_error);
}

#endif
static void *play(void *context)
{
    (void)context;
    int16_t decoded[PCM_SAMPLES], mixed[PERIOD_FRAMES * 2];
    audio_lane_t lanes[RTCP_AUDIO_MAX_STREAMS] = { 0 };
    size_t frames = 0, offset = 0;
    audio_packet_t packet = { 0 };
    size_t pending = 0, consumed = 0;
    uint64_t last_write = 0, retry_at = 0;
    bool check_start = false;
    while (!atomic_load(&player.stopping))
    {
        pthread_mutex_lock(&player.mutex);
        if (pending && packet.generation != player.generations[packet.slot])
            pending = 0;
        bool have_packet = !pending && player.count != 0;
        if (have_packet)
        {
            packet = player.queue[player.first];
            player.first = (player.first + 1) % QUEUE_SIZE;
            --player.count;
        }
        else if (!pending)
            have_packet = pop_media(&packet);
        unsigned generations[RTCP_AUDIO_MAX_STREAMS];
        memcpy(generations, player.generations, sizeof(generations));
        unsigned gain = player.gain;
        bool muted = player.mute, ducked = player.duck;
        rtcp_audio_focus_t focus = player.focus;
        pthread_mutex_unlock(&player.mutex);

        rtcp_audio_mixer_master(player.mixer, gain * atomic_load(&local_volume) / 100, muted);
        rtcp_audio_mixer_duck(player.mixer, ducked);
        rtcp_audio_focus_policy_t policy;
        rtcp_audio_focus_policy(&focus, &policy);
        for (unsigned slot = 0; slot < RTCP_AUDIO_MAX_STREAMS; ++slot)
        {
            if (lanes[slot].generation != generations[slot])
            {
                rtcp_audio_decoder_destroy(lanes[slot].decoder);
                lanes[slot] = (audio_lane_t){ .generation = generations[slot] };
                rtcp_audio_mixer_flush(player.mixer, slot);
            }
            unsigned lane_gain = slot == 2 ? policy.media_gain : (slot == 1 ? policy.alternate_gain : policy.main_gain);
            rtcp_audio_mixer_gain(player.mixer, slot, lane_gain, 0);
        }
        if (have_packet && packet.generation == generations[packet.slot])
        {
            pending = decode(&lanes[packet.slot], &packet, decoded);
            consumed = 0;
        }
        if (pending)
        {
            rtcp_audio_lane_stats_t stats;
            rtcp_audio_mixer_stats(player.mixer, packet.slot, &stats);
            size_t space = MIXER_CAPACITY - stats.queued_frames;
            size_t chunk = pending < space ? pending : space;
            const rtcp_audio_format_t *format = &packet.format;
            if (chunk && rtcp_audio_mixer_push(player.mixer, packet.slot, decoded + consumed * format->channels,
                                               chunk, format->sample_rate, format->channels) == RTCP_OK)
            {
                consumed += chunk;
                pending -= chunk;
            }
            else if (chunk)
            {
                atomic_fetch_add(&player.decode_errors, 1);
                pending = 0;
            }
        }

        uint64_t now = rtcp_os_linux.now_ms();
        size_t buffered = rtcp_audio_mixer_buffered(player.mixer);
        bool idle = offset == frames && !buffered;
        if (player.device && idle && now - last_write >= PLAYBACK_IDLE_MS)
            close_playback();
        if (player.device && check_start && now - last_write >= SHORT_CLIP_MS)
        {
            check_start = false;
            if (snd_pcm_state(player.device) == SND_PCM_STATE_PREPARED)
            {
                int result = snd_pcm_start(player.device);
                if (result < 0)
                    recover_playback(result);
            }
        }
        if (!idle && !player.device && now >= retry_at)
        {
            check_start = false;
            player.device = open_pcm(player.name, SND_PCM_STREAM_PLAYBACK, RTCP_AUDIO_MIX_RATE, 2);
            if (!player.device)
                retry_at = now + PLAYBACK_IDLE_MS;
        }
        if (idle || !player.device)
        {
            if (!have_packet)
                rtcp_os_linux.sleep_ms(4);
            continue;
        }
        snd_pcm_sframes_t available = snd_pcm_avail_update(player.device);
        if (available < 0 && available != -EAGAIN)
            recover_playback(available);
        if (available > 0)
        {
            if (offset == frames)
            {
                size_t requested = buffered < PERIOD_FRAMES ? buffered : PERIOD_FRAMES;
                frames = rtcp_audio_mixer_render(player.mixer, mixed, requested);
                offset = 0;
            }
            if (frames > offset)
            {
                size_t count = frames - offset;
                if (count > (size_t)available)
                    count = (size_t)available;
                snd_pcm_sframes_t written = snd_pcm_writei(player.device, mixed + offset * 2, count);
                if (written > 0)
                {
                    offset += (size_t)written;
                    atomic_fetch_add(&player.written, (unsigned)written);
                    last_write = rtcp_os_linux.now_ms();
                    check_start = true;
                    continue;
                }
                else if (written < 0 && written != -EAGAIN)
                    recover_playback(written);
            }
        }
        if (!have_packet)
            rtcp_os_linux.sleep_ms(4);
    }
    for (unsigned slot = 0; slot < RTCP_AUDIO_MAX_STREAMS; ++slot)
        rtcp_audio_decoder_destroy(lanes[slot].decoder);
    close_playback();
    return NULL;
}

static void *capture(void *context)
{
    (void)context;
#ifdef PROJECTION_AA_ONLY
    size_t frames = MIC_BLOCK_FRAMES;
    unsigned channels = 1;
#else
    size_t frames = microphone.sender ? airplay_audio_sender_frames(microphone.sender) : 0;
    unsigned channels = microphone.config.sender.format.channels;
#ifdef PROJECTION_ANDROIDAUTO
    if (!microphone.sender)
    {
        frames = MIC_BLOCK_FRAMES;
        channels = 1;
    }
#endif
    uint8_t datagram[2048];
#endif
    int16_t samples[PCM_SAMPLES];
    size_t offset = 0;
    while (!atomic_load(&microphone.stopping))
    {
#ifdef PROJECTION_ANDROIDAUTO
        unsigned produced = atomic_load(&pcm_input.produced);
        if (!microphone.sender && produced - atomic_load(&pcm_input.consumed) == MIC_BLOCK_COUNT)
        {
            rtcp_os_linux.sleep_ms(2);
            continue;
        }
#endif
        snd_pcm_sframes_t got = snd_pcm_readi(microphone.device, samples + offset * channels, frames - offset);
        if (got <= 0)
        {
            if (got == 0 || got == -EAGAIN)
                snd_pcm_wait(microphone.device, 20);
            else
            {
                if (snd_pcm_recover(microphone.device, (int)got, 1) < 0)
                {
#ifdef PROJECTION_ANDROIDAUTO
                    if (!microphone.sender)
                        atomic_store(&pcm_input.failed, true);
#endif
                    break;
                }
                offset = 0;
            }
            continue;
        }
        offset += (size_t)got;
        if (offset == frames)
        {
            if (atomic_load(&mic_muted))
                memset(samples, 0, frames * channels * sizeof(*samples));
#ifdef PROJECTION_ANDROIDAUTO
            if (!microphone.sender)
            {
                unsigned slot = produced % MIC_BLOCK_COUNT;
                memcpy(pcm_input.blocks[slot], samples, sizeof(pcm_input.blocks[slot]));
                pcm_input.timestamps[slot] = rtcp_os_linux.now_us();
                atomic_store(&pcm_input.produced, produced + 1);
                offset = 0;
                continue;
            }
#endif
#ifndef PROJECTION_AA_ONLY
            int encoded = airplay_audio_sender_encode(microphone.sender, samples, frames, false,
                                                      datagram, sizeof(datagram));
            if (encoded > 0)
                microphone.config.net->udp_sendto(microphone.fd, &microphone.config.peer, datagram, (size_t)encoded);
#endif
            offset = 0;
        }
    }
    return NULL;
}

static void stop_input(void *context)
{
    (void)context;
    if (microphone.running)
    {
        atomic_store(&microphone.stopping, true);
        pthread_join(microphone.worker, NULL);
        microphone.running = false;
    }
    if (microphone.fd >= 0)
        microphone.config.net->close(microphone.fd);
    microphone.fd = -1;
    if (microphone.device)
        snd_pcm_close(microphone.device);
    microphone.device = NULL;
#ifndef PROJECTION_AA_ONLY
    airplay_audio_sender_destroy(microphone.sender);
#endif
    microphone.sender = NULL;
}

#ifndef PROJECTION_AA_ONLY
static bool start_input(const rtcp_audio_input_config_t *config, void *context)
{
    (void)context;
    stop_input(NULL);
    unsigned channels = config->sender.format.channels;
    if (!channels || airplay_audio_sender_create(&config->sender, &microphone.sender) != RTCP_OK)
        return false;
    microphone.config = *config;
    size_t frames = airplay_audio_sender_frames(microphone.sender);
    if (frames && frames <= PCM_SAMPLES / channels)
        microphone.device = open_pcm(microphone.name, SND_PCM_STREAM_CAPTURE,
                                     config->sender.format.sample_rate, channels);
    if (microphone.device)
        microphone.fd = config->net->udp_open(config->peer.family, 0, false);
    atomic_store(&microphone.stopping, false);
    if (microphone.fd < 0 || pthread_create(&microphone.worker, NULL, capture, NULL) != 0)
    {
        stop_input(NULL);
        return false;
    }
    microphone.running = true;
    return true;
}

#endif
#ifdef PROJECTION_ANDROIDAUTO
bool demo_pcm_mic_open(const char *name)
{
    microphone.device = open_pcm(name, SND_PCM_STREAM_CAPTURE, 16000, 1);
    if (microphone.device && snd_pcm_type(microphone.device) == SND_PCM_TYPE_NULL)
    {
        snd_pcm_close(microphone.device);
        microphone.device = NULL;
    }
    return microphone.device != NULL;
}

bool demo_pcm_mic_active(bool open)
{
    if (open)
    {
        if (!microphone.device || microphone.running || snd_pcm_prepare(microphone.device) < 0)
            return false;
        atomic_store(&pcm_input.consumed, 0);
        atomic_store(&pcm_input.produced, 0);
        atomic_store(&pcm_input.failed, false);
        atomic_store(&microphone.stopping, false);
        microphone.running = pthread_create(&microphone.worker, NULL, capture, NULL) == 0;
        return microphone.running;
    }
    if (microphone.running)
    {
        atomic_store(&microphone.stopping, true);
        pthread_join(microphone.worker, NULL);
        microphone.running = false;
        return snd_pcm_drop(microphone.device) >= 0;
    }
    return true;
}

int demo_pcm_mic_next(const uint8_t **bytes, uint64_t *timestamp)
{
    if (!microphone.running)
        return 0;
    if (atomic_load(&pcm_input.failed))
        return -1;
    unsigned consumed = atomic_load(&pcm_input.consumed);
    if (consumed == atomic_load(&pcm_input.produced))
        return 0;
    unsigned slot = consumed % MIC_BLOCK_COUNT;
    if (atomic_load(&mic_muted))
        memset(pcm_input.blocks[slot], 0, sizeof(pcm_input.blocks[slot]));
    *bytes = pcm_input.blocks[slot];
    *timestamp = pcm_input.timestamps[slot];
    return sizeof(pcm_input.blocks[slot]);
}

void demo_pcm_mic_consume(void)
{
    atomic_fetch_add(&pcm_input.consumed, 1);
}

void demo_pcm_mic_close(void)
{
    stop_input(NULL);
}
#endif

void demo_audio_open(const demo_options_t *options, rtcp_media_backend_t *media,
                     bool *playback, bool *capture_ready)
{
    snd_pcm_t *probe;
    if (snd_pcm_open(&probe, options->playback, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0)
    {
        fprintf(stderr, "carplay: ALSA playback unavailable on %s\n", options->playback);
        return;
    }
    snd_pcm_close(probe);
    player.name = options->playback;
    atomic_store(&player.stopping, false);
    player.mixer = rtcp_audio_mixer_create(MIXER_CAPACITY);
    if (!player.mixer || pthread_create(&player.worker, NULL, play, NULL) != 0)
    {
        fprintf(stderr, "carplay: ALSA playback unavailable on %s\n", options->playback);
        return;
    }
    player.running = true;
    *playback = true;
    media->on_audio = push;
    media->on_audio_stop_ex = stop_lane;
    media->on_audio_modes = update_modes;
    media->on_audio_duck = duck;
    media->on_volume = volume;
#ifdef PROJECTION_AA_ONLY
    (void)capture_ready;
#else
    microphone.name = options->capture;
    if (!microphone.name)
        return;
    snd_pcm_t *test = open_pcm(microphone.name, SND_PCM_STREAM_CAPTURE, 16000, 1);
    if (test)
    {
        snd_pcm_close(test);
        *capture_ready = true;
        media->on_audio_input_start = start_input;
        media->on_audio_input_stop = stop_input;
    }
#endif
}

void demo_audio_close(void)
{
    stop_input(NULL);
    if (player.running)
    {
        atomic_store(&player.stopping, true);
        pthread_join(player.worker, NULL);
    }
    rtcp_audio_mixer_destroy(player.mixer);
    player.name = NULL;
    player.mixer = NULL;
    player.running = false;
    demo_audio_transport(false);
    player.mute = player.duck = false;
    player.gain = 32768;
    player.focus = (rtcp_audio_focus_t){ 0 };
}

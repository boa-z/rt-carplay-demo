#define _DEFAULT_SOURCE
#include "linux_demo.h"
#include "androidauto_track.h"
#include "androidauto_phone.h"
#ifdef CARPLAY_ALSA
#include "androidauto_audio.h"
#endif
#ifdef PROJECTION_AIC_DISPLAY
#include "androidauto_h264.h"
#include "fusion_display.h"
#include "rtcp_linux.h"
#endif
#include "rtaa/linux_socket.h"
#include "rtaa/receiver.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <mbedtls/platform_util.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct
{
    uint8_t cert[16385], key[16385], ca[16385];
    uint8_t peer_sha256[32];
} pem_files;

typedef struct
{
    rtaa_transport *transport;
    projection_track_t track;
    demo_phone_status_t phone;
#ifdef CARPLAY_ALSA
    rtcp_media_backend_t audio;
    rtcp_audio_format_t formats[RTAA_SPEECH + 1];
#endif
#ifdef PROJECTION_AIC_DISPLAY
    androidauto_h264_t stream;
    bool display;
    rtcp_touch_contact_t contacts[RTAA_MAX_TOUCH_CONTACTS];
    bool touch_sent[RTAA_MAX_TOUCH_CONTACTS];
    rtaa_receiver *receiver;
#endif
} aa_session;

#ifdef CARPLAY_LVGL
#ifdef CARPLAY_ALSA
static void set_local_volume(unsigned percent, void *context)
{
    (void)context;
    demo_audio_set_local_volume(percent);
}

static void set_mic_muted(bool muted, void *context)
{
    (void)context;
    demo_audio_set_mic_muted(muted);
}
#endif

static int phone_status(void *context, const rtaa_phone_status *value)
{
    androidauto_phone_update(&((aa_session *)context)->phone, value);
    return RTAA_OK;
}

static void phone_reset(void *context)
{
    androidauto_phone_reset(&((aa_session *)context)->phone);
}

static void phone_battery(void *context, const rtaa_battery_status *value)
{
    androidauto_phone_battery(&((aa_session *)context)->phone, value);
}

static int media_metadata(void *context, const rtaa_media_metadata *value)
{
    androidauto_track_metadata(&((aa_session *)context)->track, value);
    return RTAA_OK;
}

static int media_status(void *context, const rtaa_media_status *value)
{
    androidauto_track_status(&((aa_session *)context)->track, value);
    return RTAA_OK;
}

static void reset_track(void *context)
{
    ((aa_session *)context)->track = (projection_track_t){ 0 };
}
#endif

static void *allocate(void *context, size_t size)
{
    (void)context;
    return calloc(1, size);
}

static void release(void *context, void *memory)
{
    (void)context;
    free(memory);
}

static int random_bytes(void *context, uint8_t *output, size_t size)
{
    (void)context;
    while (size)
    {
        ssize_t count = getrandom(output, size, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        size -= (size_t)count;
        output += count;
    }
    return 0;
}

#ifdef CARPLAY_ALSA
static int mic_request(void *context, bool open, uint32_t rate, bool ec, bool anc)
{
    (void)context;
    if (open && (rate != 16000 || ec || anc))
        return RTAA_ENOTSUP;
    return demo_pcm_mic_active(open) ? RTAA_OK : RTAA_EIO;
}

static int send_mic(rtaa_receiver *receiver)
{
    const uint8_t *bytes;
    uint64_t timestamp;
    int size = demo_pcm_mic_next(&bytes, &timestamp);
    if (size <= 0)
        return size < 0 ? RTAA_EIO : RTAA_OK;
    int rc = rtaa_receiver_microphone(receiver, bytes, (size_t)size, timestamp);
    if (rc == RTAA_OK)
        demo_pcm_mic_consume();
    return rc;
}

static int audio_focus(void *context, unsigned request)
{
    aa_session *session = context;
    session->audio.on_volume(request == 4 ? -144.0f : 0.0f, NULL);
    return androidauto_audio_focus(request);
}
#endif

static int start_media(void *context, rtaa_role role, uint32_t rate, uint8_t channels, uint8_t bits)
{
#ifdef CARPLAY_ALSA
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
    {
        aa_session *session = context;
        return androidauto_audio_format(role, rate, channels, bits, &session->formats[role]) ? RTAA_OK : RTAA_ENOTSUP;
    }
#endif
#ifdef PROJECTION_AIC_DISPLAY
    if (role == RTAA_VIDEO && ((aa_session *)context)->display)
        demo_video_session(true);
#endif
    (void)context;
    (void)rate;
    (void)channels;
    (void)bits;
    return role == RTAA_VIDEO ? RTAA_OK : RTAA_ENOTSUP;
}

#ifdef PROJECTION_AIC_DISPLAY
static void send_touch(const rtcp_touch_contact_t *contacts, void *context)
{
    aa_session *session = context;
    uint64_t timestamp = rtcp_os_linux.now_us();
    for (unsigned id = 0; id < RTAA_MAX_TOUCH_CONTACTS; ++id)
    {
        if (!contacts[id].down && session->touch_sent[id])
        {
            rtaa_receiver_touch(session->receiver, 1, id, session->contacts[id].x, session->contacts[id].y, timestamp);
            session->touch_sent[id] = false;
        }
    }
    for (unsigned id = 0; id < RTAA_MAX_TOUCH_CONTACTS; ++id)
    {
        const rtcp_touch_contact_t *previous = &session->contacts[id];
        const rtcp_touch_contact_t *current = &contacts[id];
        if (current->down && !previous->down)
            session->touch_sent[id] = rtaa_receiver_touch(session->receiver, 0, id, current->x, current->y, timestamp) == RTAA_OK;
        else if (current->down && session->touch_sent[id] && (previous->x != current->x || previous->y != current->y))
            rtaa_receiver_touch(session->receiver, 2, id, current->x, current->y, timestamp);
        session->contacts[id] = *current;
    }
}

static bool queue_video(bool configuration, const uint8_t *bytes, size_t size, uint64_t timestamp, void *context)
{
    (void)context;
    return demo_video_enqueue(configuration, bytes, size, timestamp);
}
#endif

static int write_media(void *context, rtaa_role role, const uint8_t *bytes, size_t size, uint64_t timestamp)
{
#ifdef CARPLAY_ALSA
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
        return demo_audio_queue_pcm(&((aa_session *)context)->formats[role], bytes, size, &demo_stop) ? RTAA_OK : RTAA_EIO;
#endif
#ifdef PROJECTION_AIC_DISPLAY
    aa_session *session = context;
    if (session->display)
        return androidauto_h264_submit(&session->stream, bytes, size, timestamp, queue_video, NULL) ? RTAA_OK : RTAA_EIO;
#endif
    (void)role;
    (void)timestamp;
    rtaa_transport *transport = ((aa_session *)context)->transport;
    uint64_t deadline = transport->now_ms(transport->ctx) + 1000;
    while (size && !demo_stop)
    {
        uint64_t now = transport->now_ms(transport->ctx);
        if (now >= deadline)
            return RTAA_ETIMEOUT;
        struct pollfd output = { .fd = STDOUT_FILENO, .events = POLLOUT };
        int ready = poll(&output, 1, (int)(deadline - now));
        if (ready == 0)
            return RTAA_ETIMEOUT;
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0 || !(output.revents & POLLOUT))
            return RTAA_EIO;
        ssize_t count = write(STDOUT_FILENO, bytes, size);
        if (count < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (count <= 0)
            return RTAA_EIO;
        bytes += count;
        size -= (size_t)count;
    }
    return size ? RTAA_ECANCEL : RTAA_OK;
}

static void stop_media(void *context, rtaa_role role)
{
#ifdef CARPLAY_ALSA
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
    {
        aa_session *audio_session = context;
        audio_session->audio.on_audio_stop_ex(audio_session->formats[role].stream_slot, 0, NULL);
    }
#endif
#ifdef PROJECTION_AIC_DISPLAY
    aa_session *session = context;
    if (session->display && role == RTAA_VIDEO)
    {
        demo_video_session(false);
        session->stream = (androidauto_h264_t){ 0 };
    }
#endif
    (void)context;
    (void)role;
}

static int video_focus(void *context, bool focused)
{
#ifdef PROJECTION_AIC_DISPLAY
    if (((aa_session *)context)->display)
        carplay_fusion_set_projection_hidden(!focused);
#endif
    (void)context;
    fprintf(stderr, "Android Auto video focus %s\n", focused ? "projected" : "released");
    return RTAA_OK;
}

static int connect_local(unsigned port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
        return fd;
    if (errno == EINPROGRESS)
    {
        struct pollfd pending = { .fd = fd, .events = POLLOUT };
        int error;
        socklen_t length = sizeof(error);
        if (poll(&pending, 1, 3000) > 0 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) && !error)
            return fd;
    }
    close(fd);
    return -1;
}

static int verify_peer_sha256(void *context, const uint8_t sha256[32])
{
    const pem_files *files = context;
    return memcmp(files->peer_sha256, sha256, sizeof(files->peer_sha256));
}

static int parse_sha256(const char *text, uint8_t digest[32])
{
    if (!text || strlen(text) != 64)
        return -1;
    for (size_t index = 0; index < 32; ++index)
    {
        unsigned value;
        if (sscanf(text + index * 2, "%2x", &value) != 1)
            return -1;
        digest[index] = (uint8_t)value;
    }
    return 0;
}

int demo_androidauto_receive(unsigned port, const char *route, const char *cert, const char *key,
                             const char *ca, const char *hostname, rtaa_tls_trust_policy trust_policy,
                             const char *peer_sha256, bool dashboard, bool display,
                             demo_options_t *options, bool mic_status_first)
{
    struct stat output;
    int flags = display ? 0 : fcntl(STDOUT_FILENO, F_GETFL);
    if (!display && (flags < 0 || fstat(STDOUT_FILENO, &output) || (!S_ISREG(output.st_mode) && !S_ISFIFO(output.st_mode))))
    {
        fprintf(stderr, "Android Auto requires a file or decoder pipe on stdout\n");
        return 2;
    }
    pem_files *files = calloc(1, sizeof(*files));
    if (!files)
        return 1;
    rtaa_receiver_config config = {
        .memory = { NULL, allocate, release },
        .geometry = { 1280, 720, 0, 0, 0, 0, 1280, 720 },
        .name = "Linux Projection",
        .manufacturer = "Luban",
        .model = "Linux video receiver",
        .io_timeout_ms = 100,
        .heartbeat_ms = 2000,
        .session_timeout_ms = 10000,
        .memory_limit = 1024 * 1024,
        .channels = { [RTAA_VIDEO] = { 1, 512 * 1024 } },
        .sink = { .start = start_media, .data = write_media, .stop = stop_media, .video_focus = video_focus },
    };
    aa_session session = { .transport = &config.transport };
#ifdef PROJECTION_AIC_DISPLAY
    _Static_assert(PROJECTION_TOUCH_CONTACTS == RTAA_MAX_TOUCH_CONTACTS, "launcher report capacity");
    demo_launcher_commands_t commands = { .send_touch = send_touch, .context = &session, .touch_width = config.geometry.frame_width, .touch_height = config.geometry.frame_height };
#endif
    config.sink.ctx = &session;
#ifdef CARPLAY_LVGL
    bool launcher_started = false;
#else
    (void)dashboard;
#endif
    if ((trust_policy == RTAA_TLS_CA_HOSTNAME && (!hostname || !*hostname)) ||
        (trust_policy != RTAA_TLS_CA_HOSTNAME && hostname && *hostname) ||
        (trust_policy == RTAA_TLS_CERT_PINNING && parse_sha256(peer_sha256, files->peer_sha256)) ||
        (trust_policy != RTAA_TLS_CERT_PINNING && peer_sha256))
    {
        fprintf(stderr, "Android Auto trust policy has invalid hostname or SHA-256 pin settings\n");
        mbedtls_platform_zeroize(files, sizeof(*files));
        free(files);
        return 2;
    }
    config.tls = (rtaa_tls_config){
        .memory = config.memory,
        .certificate = files->cert,
        .private_key = files->key,
        .ca = files->ca,
        .trust_policy = trust_policy,
        .random = random_bytes,
        .peer_fingerprint = trust_policy == RTAA_TLS_CERT_PINNING ? verify_peer_sha256 : NULL,
        .peer_ctx = files,
        .hostname = hostname};
    rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    rtaa_receiver *receiver = NULL;
    int result = RTAA_ESECURITY;
#ifdef CARPLAY_ALSA
    bool audio_opened = false, mic_opened = false;
#else
    (void)options;
    (void)mic_status_first;
#endif
    if (demo_load_credential(cert, files->cert, sizeof(files->cert) - 1, &config.tls.certificate_size, false) ||
        demo_load_credential(key, files->key, sizeof(files->key) - 1, &config.tls.private_key_size, true) ||
        demo_load_credential(ca, files->ca, sizeof(files->ca) - 1, &config.tls.ca_size, false))
    {
        fprintf(stderr, "Android Auto could not load the PEM identity or trust anchor\n");
        goto done;
    }
    ++config.tls.certificate_size;
    ++config.tls.private_key_size;
    ++config.tls.ca_size;
    result = RTAA_EIO;
#ifdef CARPLAY_ALSA
    if (options->playback)
    {
        demo_options_t audio_options = { .playback = options->playback };
        bool ready = false, capture = false;
        audio_opened = true;
        demo_audio_open(&audio_options, &session.audio, &ready, &capture);
        if (!ready)
            goto done;
        for (unsigned role = RTAA_MEDIA; role <= RTAA_SPEECH; ++role)
            config.channels[role] = (rtaa_channel_config){ (uint8_t)(4 + role), 32768 };
        config.sink.audio_focus = audio_focus;
    }
    if (options->capture)
    {
        mic_opened = demo_pcm_mic_open(options->capture);
        if (!mic_opened)
        {
            fprintf(stderr, "Android Auto could not open capture device %s\n", options->capture);
            goto done;
        }
        config.sink.microphone = mic_request;
        config.microphone_status_first = mic_status_first;
        config.channels[RTAA_MIC] = (rtaa_channel_config){ 8, 1024 };
    }
#endif
#ifdef CARPLAY_LVGL
    if (dashboard)
    {
        launcher_started = true;
        const demo_launcher_controls_t controls = {
#ifdef CARPLAY_ALSA
            .volume = set_local_volume,
            .mute = set_mic_muted,
#endif
            .context = NULL,
        };
        if (demo_launcher_open(options, &controls) != RTCP_OK)
        {
            fprintf(stderr, "Android Auto could not open the framebuffer launcher\n");
            goto done;
        }
        demo_launcher_sync_audio();
#ifdef PROJECTION_AIC_DISPLAY
        if (display)
        {
            rtcp_media_backend_t media = { 0 };
            session.display = true;
            if (demo_video_open(options, &media) != RTCP_OK)
            {
                fprintf(stderr, "Android Auto could not open the ArtInChip video backend\n");
                goto done;
            }
            demo_launcher_attach_media(&media);
            demo_launcher_apply_layout();
            commands.touch_limit = demo_launcher_touch_limit();
            if (commands.touch_limit)
            {
                config.input_touch_only = true;
                config.max_touch_contacts = commands.touch_limit;
                config.channels[RTAA_INPUT] = (rtaa_channel_config){ 4, 1024 };
            }
        }
#endif
        config.sink.media_metadata = media_metadata;
        config.sink.media_status = media_status;
        config.sink.phone_status = phone_status;
        config.sink.phone_reset = phone_reset;
        config.sink.battery_status = phone_battery;
        config.channels[RTAA_PHONE] = (rtaa_channel_config){ 3, 8192 };
        config.sink.media_info_reset = reset_track;
        config.channels[RTAA_MEDIA_INFO] = (rtaa_channel_config){ 2, 8192 };
        config.io_timeout_ms = 20;
    }
#endif
    if (options->capture)
        config.io_timeout_ms = 10;
    if (route)
    {
#ifdef CARPLAY_USB
        result = demo_androidauto_usb_open(route, &config.transport);
#else
        result = RTAA_ENOTSUP;
#endif
    }
    else
    {
        int fd = connect_local(port);
        if (fd >= 0)
        {
            result = rtaa_linux_socket_adopt(&owner, fd, &config.transport);
            if (result)
                close(fd);
        }
    }
    if (result)
    {
        fprintf(stderr, "Android Auto could not open the selected transport\n");
        goto done;
    }
    if (!display && fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK) < 0)
    {
        result = RTAA_EIO;
        goto done;
    }
    result = rtaa_receiver_create(&config, &receiver);
#ifdef PROJECTION_AIC_DISPLAY
    session.receiver = receiver;
#endif
    if (!result)
        result = rtaa_receiver_start(receiver);
    while (result >= 0 && !demo_stop && rtaa_receiver_state(receiver) != RTAA_CLOSED)
    {
        result = rtaa_receiver_poll(receiver);
#ifdef CARPLAY_ALSA
        if (result >= 0 && mic_opened && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
            result = send_mic(receiver);
#endif
#ifdef CARPLAY_LVGL
        if (dashboard)
        {
            rtaa_state state = rtaa_receiver_state(receiver);
            const demo_launcher_snapshot_t snapshot = {
                .passkey = -1,
                .androidauto = true,
                .wired = route != NULL,
                .track = &session.track,
                .phone = &session.phone,
                .session_ready = state == RTAA_CONNECTED,
#ifdef PROJECTION_AIC_DISPLAY
                .projection_visible = session.display && state == RTAA_CONNECTED && demo_video_visible(),
#endif
                .receiver.transport_connected = state != RTAA_CLOSED && state != RTAA_FAILED,
            };
#ifdef PROJECTION_AIC_DISPLAY
            demo_launcher_step(config.input_touch_only ? &commands : NULL, &snapshot);
#else
            demo_launcher_step(NULL, &snapshot);
#endif
        }
#endif
    }
    if (!display)
        fcntl(STDOUT_FILENO, F_SETFL, flags);
done:
    if (receiver)
    {
#ifdef PROJECTION_AIC_DISPLAY
        if (config.input_touch_only)
            rtaa_receiver_touch_cancel(receiver, rtcp_os_linux.now_us());
#endif
        rtaa_receiver_destroy(receiver);
    }
    else if (config.transport.close)
        config.transport.close(config.transport.ctx);
#ifdef CARPLAY_ALSA
    if (mic_opened)
        demo_pcm_mic_close();
    if (audio_opened)
        demo_audio_close();
#endif
#ifdef PROJECTION_AIC_DISPLAY
    if (session.display)
        demo_video_close();
#endif
#ifdef CARPLAY_LVGL
    if (launcher_started)
        demo_launcher_close();
#endif
    mbedtls_platform_zeroize(files, sizeof(*files));
    free(files);
    if (result < 0)
        fprintf(stderr, "Android Auto session error %d\n", result);
    return result < 0 ? 1 : 0;
}

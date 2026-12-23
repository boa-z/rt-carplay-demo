#define _DEFAULT_SOURCE
#include "linux_demo.h"
#ifdef ANDROID_AUTO_WIRELESS
#include "androidauto_wireless.h"
#endif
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
#ifdef ANDROID_AUTO_DAEMON
#include "aa_runtime.h"
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct
{
    uint8_t cert[16385], key[16385], ca[16385];
    uint8_t peer_sha256[32];
} pem_files;

typedef struct
{
    rtaa_transport *transport;
    rtaa_state stage;
    uint32_t pending_sensors;
    bool full_trace;
    bool waiting_for_channel;
    bool video_received;
    projection_track_t track;
    demo_phone_status_t phone;
#ifdef ANDROID_AUTO_DAEMON
    aa_runtime *runtime;
#endif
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

static uint64_t epoch_ms(void)
{
    struct timespec value;
    if (clock_gettime(CLOCK_REALTIME, &value))
        return 0;
    return (uint64_t)value.tv_sec * 1000 + (uint64_t)value.tv_nsec / 1000000;
}

static bool trace_varint(const uint8_t **cursor, const uint8_t *end, uint64_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64 && *cursor < end; shift += 7)
    {
        uint8_t byte = *(*cursor)++;
        if (shift == 63 && byte > 1)
            return false;
        *value |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128))
            return true;
    }
    return false;
}

static void trace_fields(const uint8_t *cursor, const uint8_t *end)
{
    for (unsigned count = 0; cursor < end && count < 48; ++count)
    {
        uint64_t tag, value;
        if (!trace_varint(&cursor, end, &tag) || tag < 8 || tag > UINT32_MAX)
            break;
        unsigned type = tag & 7;
        fprintf(stderr, " f%u=", (unsigned)(tag >> 3));
        if (type == 0 || type == 2)
        {
            if (!trace_varint(&cursor, end, &value))
                break;
            if (!type)
            {
                fprintf(stderr, "%" PRIu64, value);
                continue;
            }
        }
        else if (type == 1 || type == 5)
            value = type == 1 ? 8 : 4;
        else
            break;
        if (value > (uint64_t)(end - cursor))
            break;
        fprintf(stderr, "[%zu]", (size_t)value);
        cursor += (size_t)value;
    }
    if (cursor != end)
        fprintf(stderr, " partial");
}

static const char *control_name(unsigned message)
{
    static const char * const names[] = {
        "Unknown", "VersionRequest", "VersionResponse", "Handshake", "AuthComplete",
        "DiscoveryRequest", "DiscoveryResponse", "ChannelOpenRequest", "ChannelOpenResponse",
        "ChannelClose", "Unknown", "PingRequest", "PingResponse", "NavigationFocusRequest",
        "NavigationFocusResponse", "ShutdownRequest", "ShutdownResponse", "VoiceSession",
        "AudioFocusRequest", "AudioFocusResponse"
    };
    return message < sizeof(names) / sizeof(names[0]) ? names[message] : "Other";
}

static void trace_frame(void *context, bool outbound, const rtaa_frame *wire,
                        const uint8_t *plain, size_t size)
{
    aa_session *session = context;
    fprintf(stderr, "AA AAP %s state=%d channel=%u flags=0x%02x wire=%zu plain=%zu",
            outbound ? "OUT" : "IN", session->stage, wire->channel, wire->flags, wire->size, size);
    bool first = (wire->flags & RTAA_FIRST) && size >= 2;
    unsigned message = first ? (unsigned)plain[0] * 256 + plain[1] : 0;
    if (first)
        fprintf(stderr, " id=0x%04x", message);
    if (first && (!wire->channel || (wire->flags & RTAA_CONTROL)))
        fprintf(stderr, " %s", control_name(message));
    if (wire->flags & RTAA_ENCRYPTED)
    {
        size_t offset = 0;
        while (wire->size - offset >= 5)
        {
            const uint8_t *record = wire->data + offset;
            size_t length = (size_t)record[3] * 256 + record[4];
            fprintf(stderr, " tls=%02x/%02x%02x/%zu", record[0], record[1], record[2], length);
            if (length > wire->size - offset - 5)
                break;
            offset += length + 5;
        }
        if (offset != wire->size)
            fprintf(stderr, " partial-record");
    }
    if (first && (wire->flags & RTAA_LAST) && message > 1 && (wire->channel || message >= 4))
        trace_fields(plain + 2, plain + size);
    fprintf(stderr, " epoch_ms=%" PRIu64 "\n", epoch_ms());
    if (outbound && !wire->channel && message == 6 && (wire->flags & RTAA_LAST))
    {
        fprintf(stderr, "AA SDP hex=");
        for (size_t index = 2; index < size; ++index)
            fprintf(stderr, "%02x", plain[index]);
        fputc('\n', stderr);
    }
}

static void channel_opened(void *context, uint8_t channel, rtaa_role role)
{
    aa_session *session = context;
    session->waiting_for_channel = false;
    if (!session->full_trace && role != RTAA_VIDEO)
        return;
    static const char * const names[] = { "video", "media", "system", "speech", "mic", "input",
                                          "sensor", "media-info", "navigation", "phone" };
    fprintf(stderr, "AA ChannelOpen id=%u role=%s accepted\n", channel, names[role]);
}

static int sensor_start(void *context, uint32_t type, int64_t interval)
{
    (void)interval;
    aa_session *session = context;
    session->pending_sensors |= UINT32_C(1) << type;
    return RTAA_OK;
}

static void sensor_stop(void *context, uint32_t type)
{
    aa_session *session = context;
    session->pending_sensors &= ~(UINT32_C(1) << type);
}

static int send_initial_sensors(aa_session *session, rtaa_receiver *receiver)
{
    enum
    {
        no_video = 1,
        no_keyboard = 2,
        no_config = 8,
        limit_message_length = 16
    };
    uint32_t pending = session->pending_sensors;
    session->pending_sensors = 0;
    if (pending & RTAA_SENSOR_DRIVING)
    {
        int result = rtaa_receiver_driving(receiver, no_video | no_keyboard | no_config | limit_message_length);
        if (result)
            return result;
    }
    return pending & RTAA_SENSOR_NIGHT ? rtaa_receiver_night(receiver, false) : RTAA_OK;
}

static void receiver_state(void *context, rtaa_state state, int error)
{
    static const char * const names[] = { "Idle", "AAP Version", "TLS Handshake", "AuthComplete / Service Discovery",
                                          "Connected", "Closing", "Closed", "Failed" };
    aa_session *session = context;
    fprintf(stderr, "AA %s -> %s rc=%d", names[session->stage], names[state], error);
    if (error == RTAA_ETIMEOUT)
        fprintf(stderr, " timeout");
    else if (error == RTAA_EPROTO)
        fprintf(stderr, "%s", session->stage == RTAA_VERSION ? " invalid frame or expected 1.1-1.7 MATCH" : " protocol error");
    else if (error == RTAA_ESECURITY)
        fprintf(stderr, " TLS security failure");
    else if (error == RTAA_EIO)
        fprintf(stderr, " I/O failure");
    fputc('\n', stderr);
    if (session->waiting_for_channel && session->stage == RTAA_CONNECTED && state == RTAA_FAILED)
        fprintf(stderr, "AA session failed before first successful ChannelOpen epoch_ms=%" PRIu64 "\n", epoch_ms());
    session->stage = state;
}

static void tls_report(void *context, const rtaa_tls_diagnostics *info)
{
    const aa_session *session = context;
    fprintf(stderr, "AA TLS complete=%d mbedtls=%d verify=0x%08x version=%s cipher=%s\n",
            info->handshake_complete, info->error_code, (unsigned)info->verify_flags,
            info->tls_version, info->cipher_suite);
    if (rtaa_tls_expired(info) || rtaa_tls_not_yet_valid(info))
    {
        time_t now = time(NULL);
        struct tm utc;
        char timestamp[32];
        bool have_time = now != (time_t)-1 && gmtime_r(&now, &utc) &&
                         strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
        fprintf(stderr, "AA TLS chain validity:%s%s system_utc=%s; check date -u and hwclock -r\n",
                rtaa_tls_expired(info) ? " expired" : "",
                rtaa_tls_not_yet_valid(info) ? " not yet valid" : "",
                have_time ? timestamp : "unavailable");
    }
    if (!info->peer_subject[0] || (info->handshake_complete && !session->full_trace))
        return;
    fprintf(stderr, "AA TLS subject=%s issuer=%s valid=%s..%s sha256=", info->peer_subject,
            info->peer_issuer, info->peer_not_before, info->peer_not_after);
    for (size_t index = 0; index < sizeof(info->peer_sha256); ++index)
        fprintf(stderr, "%02x", info->peer_sha256[index]);
    fputc('\n', stderr);
}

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
#endif

#if defined(CARPLAY_LVGL) || defined(ANDROID_AUTO_DAEMON)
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
    if (role == RTAA_VIDEO)
    {
        fprintf(stderr, "AA video Start H.264\n");
#ifdef ANDROID_AUTO_DAEMON
        aa_runtime *runtime = ((aa_session *)context)->runtime;
        if (runtime->receiver)
        {
            ++runtime->state.stream_generation;
            runtime->state.streaming_roles |= 1u << RTAA_VIDEO;
            runtime->state.phase = AA_PROJECTING;
            aa_ipc_publish(runtime->ipc, &runtime->state);
        }
#endif
    }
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
    return demo_video_enqueue(configuration, bytes, size, timestamp) != DEMO_VIDEO_FATAL;
}
#endif

static int write_media(void *context, rtaa_role role, const uint8_t *bytes, size_t size, uint64_t timestamp)
{
    aa_session *session = context;
    if (role == RTAA_VIDEO && size && !session->video_received)
    {
        fprintf(stderr, "AA first H.264 payload bytes=%zu\n", size);
        session->video_received = true;
    }
#ifdef CARPLAY_ALSA
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
        return demo_audio_queue_pcm(&((aa_session *)context)->formats[role], bytes, size, &demo_stop) ? RTAA_OK : RTAA_EIO;
#endif
#ifdef PROJECTION_AIC_DISPLAY
    if (session->display)
        return androidauto_h264_submit(&session->stream, bytes, size, timestamp, queue_video, NULL) ? RTAA_OK : RTAA_EIO;
#endif
#ifdef ANDROID_AUTO_DAEMON
    aa_runtime *runtime = session->runtime;
    if (role == RTAA_VIDEO && size && aa_ipc_video(runtime->ipc, runtime->state.generation,
                                                  runtime->state.stream_generation, bytes, size, timestamp))
        ++runtime->state.drops;
    return RTAA_OK;
#else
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
#endif
}

static void stop_media(void *context, rtaa_role role)
{
#ifdef ANDROID_AUTO_DAEMON
    aa_runtime *runtime = ((aa_session *)context)->runtime;
    if (role == RTAA_VIDEO && runtime->receiver)
    {
        runtime->state.streaming_roles &= ~(1u << RTAA_VIDEO);
        runtime->state.phase = AA_NEGOTIATING;
        aa_ipc_publish(runtime->ipc, &runtime->state);
    }
#endif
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
#ifdef ANDROID_AUTO_DAEMON
    aa_runtime *runtime = ((aa_session *)context)->runtime;
    runtime->state.focused = focused;
    if (runtime->receiver)
        aa_ipc_publish(runtime->ipc, &runtime->state);
#endif
#ifdef PROJECTION_AIC_DISPLAY
    aa_session *session = context;
    if (!focused)
    {
        memset(session->contacts, 0, sizeof(session->contacts));
        memset(session->touch_sent, 0, sizeof(session->touch_sent));
    }
    if (session->display)
        carplay_fusion_set_projection_hidden(!focused);
#endif
    (void)context;
    fprintf(stderr, "Android Auto video focus %s\n", focused ? "projected" : "released");
    return RTAA_OK;
}

int aa_connect_local(unsigned port)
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

#if defined(ANDROID_AUTO_WIRELESS) && defined(CARPLAY_LVGL)
static void confirm_wireless(bool accept, void *context)
{
    demo_aa_ap *ap = context;
    aa_pair_confirm(ap->pairing, accept);
}
#endif

#ifdef ANDROID_AUTO_DAEMON
int aa_runtime_session(aa_runtime *runtime)
{
    demo_options_t *options = &runtime->options;
    const char *route = runtime->state.transport == AA_USB ? runtime->route : NULL;
    const char *cert = runtime->cert, *key = runtime->key, *ca = runtime->ca;
    const char *hostname = runtime->hostname, *peer_sha256 = NULL;
    rtaa_tls_trust_policy trust_policy = hostname ? RTAA_TLS_CA_HOSTNAME : RTAA_TLS_ANDROID_AUTO_CA;
    bool mic_status_first = false;
#else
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
#endif
    pem_files *files = calloc(1, sizeof(*files));
    if (!files)
        return RTAA_EBOUNDS;
    rtaa_receiver_config config = {
        .memory = { NULL, allocate, release },
        .geometry = { 800, 480, 0, 0, 0, 0, 800, 480 },
        .name = "Linux Projection",
        .manufacturer = "Luban",
        .model = "Linux video receiver",
        .vehicle_model = options->aa_discovery_info ? "Development board" : NULL,
        .vehicle_year = options->aa_discovery_info ? "2026" : NULL,
        .vehicle_id = options->aa_discovery_info ? "Luban-Lab-01" : NULL,
        .software_build = options->aa_discovery_info ? "dev" : NULL,
        .protocol_minor = 7,
        .video_fps = 30,
        .initial_video_focus = true,
        .idle_ping_after_open = true,
        .version_write_timeout_ms = route ? 2000 : 0,
        .write_timeout_ms = route ? 1000 : 0,
        .io_timeout_ms = 100,
        .heartbeat_ms = 2000,
        .session_timeout_ms = 10000,
        .memory_limit = 1024 * 1024,
        .channels = { [RTAA_VIDEO] = { 1, 512 * 1024 }, [RTAA_SENSOR] = { 9, 1024 } },
        .sensor_mask = RTAA_SENSOR_NIGHT | RTAA_SENSOR_DRIVING,
        .sink = { .start = start_media, .data = write_media, .stop = stop_media, .video_focus = video_focus, .sensor_start = sensor_start, .sensor_stop = sensor_stop, .channel_opened = channel_opened, .state = receiver_state, .tls_diagnostics = tls_report },
    };
    aa_session session = { .transport = &config.transport, .waiting_for_channel = true };
#ifdef ANDROID_AUTO_DAEMON
    session.runtime = runtime;
    aa_state *state = &runtime->state;
    config.geometry = (rtaa_geometry){ state->width, state->height, 0, 0, 0, 0, state->width, state->height };
    config.video_fps = state->fps;
    config.io_timeout_ms = 10;
    if (state->contacts)
    {
        config.max_touch_contacts = state->contacts;
        config.input_touch_only = !runtime->key_count;
        config.input_keycode_count = runtime->key_count;
        memcpy(config.input_keycodes, runtime->keys, sizeof(runtime->keys));
        config.channels[RTAA_INPUT] = (rtaa_channel_config){ 4, 1024 };
    }
#endif
    const char *trace = getenv("AA_TRACE");
    session.full_trace = trace && !strcmp(trace, "1");
    if (session.full_trace)
        config.sink.trace_frame = trace_frame;
#if defined(ANDROID_AUTO_WIRELESS) && !defined(ANDROID_AUTO_DAEMON)
    demo_aa_ap ap = { 0 };
#endif
#ifdef PROJECTION_AIC_DISPLAY
    _Static_assert(PROJECTION_TOUCH_CONTACTS == RTAA_MAX_TOUCH_CONTACTS, "launcher report capacity");
    demo_launcher_commands_t commands = { .send_touch = send_touch, .context = &session, .touch_width = config.geometry.frame_width, .touch_height = config.geometry.frame_height };
#endif
    config.sink.ctx = &session;
#ifdef CARPLAY_LVGL
    bool launcher_started = false;
#elif !defined(ANDROID_AUTO_DAEMON)
    (void)dashboard;
#endif
    if ((trust_policy == RTAA_TLS_CA_HOSTNAME && (!hostname || !*hostname)) ||
        (trust_policy != RTAA_TLS_CA_HOSTNAME && hostname && *hostname) ||
        (trust_policy == RTAA_TLS_CERT_PINNING && parse_sha256(peer_sha256, files->peer_sha256)) ||
        (trust_policy != RTAA_TLS_CERT_PINNING && peer_sha256))
    {
        fprintf(stderr, "Android Auto trust policy has invalid hostname or SHA-256 pin settings\n");
        rtaa_secure_clear(files, sizeof(*files));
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
        .hostname = hostname
    };
#ifndef ANDROID_AUTO_DAEMON
    rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    int recovery = 0;
#endif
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
#ifdef ANDROID_AUTO_DAEMON
    bool display = true;
#endif
    if ((options->playback || display) && (!options->playback || strcmp(options->playback, "off")))
    {
        bool probe = !options->playback || !strcmp(options->playback, "auto");
        demo_options_t audio_options = { .playback = probe ? "default" : options->playback };
        bool ready = false, capture = false;
        audio_opened = true;
        demo_audio_open(&audio_options, &session.audio, &ready, &capture);
        if (!ready && !probe)
            goto done;
        if (ready)
        {
            for (unsigned role = RTAA_MEDIA; role <= RTAA_SPEECH; ++role)
                config.channels[role] = (rtaa_channel_config){ (uint8_t)(4 + role), 32768 };
            config.sink.audio_focus = audio_focus;
        }
    }
    if (options->capture)
    {
        bool probe = !strcmp(options->capture, "auto");
        mic_opened = demo_pcm_mic_open(probe ? "default" : options->capture);
        if (!mic_opened && !probe)
        {
            fprintf(stderr, "Android Auto could not open capture device %s\n", options->capture);
            goto done;
        }
        if (mic_opened)
        {
            config.sink.microphone = mic_request;
            config.microphone_status_first = mic_status_first;
            config.channels[RTAA_MIC] = (rtaa_channel_config){ 8, 1024 };
        }
        else
            fprintf(stderr, "AA capture unavailable, omitting microphone service\n");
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
#ifdef ANDROID_AUTO_WIRELESS
            .confirm = options->aa_pair_display ? confirm_wireless : NULL,
            .context = &ap,
#else
            .context = NULL,
#endif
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
        config.io_timeout_ms = 20;
    }
#endif
#if defined(CARPLAY_LVGL) || defined(ANDROID_AUTO_DAEMON)
#ifdef CARPLAY_LVGL
    if (dashboard)
#endif
    {
        config.sink.media_metadata = media_metadata;
        config.sink.media_status = media_status;
        config.sink.phone_status = phone_status;
        config.sink.phone_reset = phone_reset;
        config.sink.battery_status = phone_battery;
        config.channels[RTAA_PHONE] = (rtaa_channel_config){ 3, 8192 };
        config.sink.media_info_reset = reset_track;
        config.channels[RTAA_MEDIA_INFO] = (rtaa_channel_config){ 2, 8192 };
    }
#endif
    if (config.channels[RTAA_MIC].id)
        config.io_timeout_ms = 10;
#ifdef ANDROID_AUTO_DAEMON
    config.transport = runtime->transport;
    runtime->transport = (rtaa_transport){ 0 };
    result = RTAA_OK;
#else
    if (route)
    {
#ifdef CARPLAY_USB
        result = demo_androidauto_usb_open(route, &config.transport, &recovery);
#else
        result = RTAA_ENOTSUP;
#endif
    }
    else
    {
        int fd;
#ifdef ANDROID_AUTO_WIRELESS
        if (options->aa_channel)
            fd = demo_aa_wireless_open(&ap, options);
        else
#endif
            fd = aa_connect_local(port);
        if (fd >= 0)
        {
            result = rtaa_linux_socket_adopt(&owner, fd, &config.transport);
            if (result)
                close(fd);
        }
        else if (options->aa_channel)
            result = fd;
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
#endif
    fprintf(stderr, "AA transport=%s AAP=1.7 heartbeat=idle-after-open\n", route ? "USB" : options->aa_channel ? "wireless"
                                                                                                               : "TCP");
    bool has_mic = config.channels[RTAA_MIC].id != 0;
    fprintf(stderr, "AA discovery profile=%s\n", options->aa_discovery_info ? (has_mic ? "compat" : "identity") : (has_mic ? "mic" : "baseline"));
    fprintf(stderr, "AA discovery H.264=%ux%u@%u input=%u sensor=%u media=%u mic=%u\n",
            config.geometry.frame_width, config.geometry.frame_height, config.video_fps,
            config.channels[RTAA_INPUT].id, config.channels[RTAA_SENSOR].id,
            config.channels[RTAA_MEDIA].id, config.channels[RTAA_MIC].id);
    result = rtaa_receiver_create(&config, &receiver);
    if (result)
        fprintf(stderr, "AA receiver creation failed rc=%d before AAP Version\n", result);
#ifdef PROJECTION_AIC_DISPLAY
    session.receiver = receiver;
#endif
    if (!result)
        result = rtaa_receiver_start(receiver);
#ifdef ANDROID_AUTO_DAEMON
    runtime->receiver = receiver;
#endif
    while (result >= 0 && !demo_stop && rtaa_receiver_state(receiver) != RTAA_CLOSED)
    {
#ifdef ANDROID_AUTO_DAEMON
        memcpy(state->title, session.track.title, sizeof(state->title));
        memcpy(state->artist, session.track.artist, sizeof(state->artist));
        memcpy(state->album, session.track.album, sizeof(state->album));
        memcpy(state->call_summary, session.phone.call_summary, sizeof(state->call_summary));
        state->playing = session.track.playing;
        state->duration_ms = session.track.duration_ms;
        state->elapsed_ms = session.track.elapsed_ms;
        state->call = session.phone.has_call ? session.phone.call : UINT32_MAX;
        state->signal = session.phone.has_signal ? session.phone.signal : UINT32_MAX;
        state->battery = session.phone.has_battery ? session.phone.battery : UINT32_MAX;
        aa_runtime_step(runtime);
        if (runtime->disconnect)
            break;
#ifdef AA_HAS_MANAGER
        if (runtime->manager && !aa_manager_alive(runtime->manager))
        {
            result = RTAA_EIO;
            break;
        }
#endif
#endif
        result = rtaa_receiver_poll(receiver);
#if defined(ANDROID_AUTO_WIRELESS) && !defined(ANDROID_AUTO_DAEMON)
        if (result >= 0 && options->aa_channel && !demo_aa_ap_alive(&ap))
            result = RTAA_EIO;
#endif
        if (result >= 0 && session.pending_sensors && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
            result = send_initial_sensors(&session, receiver);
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
#ifndef ANDROID_AUTO_DAEMON
    if (!display)
        fcntl(STDOUT_FILENO, F_SETFL, flags);
#endif
done:
#ifdef ANDROID_AUTO_DAEMON
    state->phase = AA_CLOSING;
    runtime->receiver = NULL;
    aa_runtime_step(runtime);
#else
    if (owner.failed_operation)
        fprintf(stderr, "AA TCP failure op=%s errno=%d (%s) revents=0x%x epoch_ms=%" PRIu64 "\n",
                owner.failed_operation, owner.error_number, owner.error_number ? strerror(owner.error_number) : "none",
                (unsigned short)owner.revents, epoch_ms());
#endif
    if (receiver)
    {
#ifdef PROJECTION_AIC_DISPLAY
        if (config.input_touch_only)
            rtaa_receiver_touch_cancel(receiver, rtcp_os_linux.now_us());
#endif
        bool shutdown = demo_stop;
#ifdef ANDROID_AUTO_DAEMON
        shutdown |= runtime->disconnect;
        if (rtaa_receiver_state(receiver) == RTAA_CONNECTED)
            rtaa_receiver_release_input(receiver, aa_now_us());
#endif
        if (shutdown && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
        {
            uint64_t deadline = config.transport.now_ms(config.transport.ctx) + 500;
            result = rtaa_receiver_shutdown(receiver);
            while (result >= 0 && rtaa_receiver_state(receiver) == RTAA_CLOSING &&
                   config.transport.now_ms(config.transport.ctx) < deadline)
                result = rtaa_receiver_poll(receiver);
            fprintf(stderr, "AA local shutdown acknowledged=%d\n", rtaa_receiver_state(receiver) == RTAA_CLOSED);
        }
        else if (rtaa_receiver_state(receiver) == RTAA_CLOSED)
            fprintf(stderr, "AA peer shutdown\n");
        rtaa_receiver_destroy(receiver);
    }
    else if (config.transport.close)
        config.transport.close(config.transport.ctx);
#if defined(ANDROID_AUTO_WIRELESS) && !defined(ANDROID_AUTO_DAEMON)
    if (options->aa_channel)
        demo_aa_wireless_close(&ap);
#endif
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
    rtaa_secure_clear(files, sizeof(*files));
    free(files);
    if (result < 0)
        fprintf(stderr, "Android Auto session error %d\n", result);
#ifdef ANDROID_AUTO_DAEMON
    return result < 0 ? result : RTAA_OK;
#else
    return recovery ? recovery : result < 0 ? 1
                                            : 0;
#endif
}

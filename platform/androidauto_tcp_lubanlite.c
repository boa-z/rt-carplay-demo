#include <rtthread.h>
#include <lwip/sockets.h>
#include <mbedtls/platform_util.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "androidauto_h264.h"
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
#include "androidauto_wireless_lubanlite.h"
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
#include "androidauto_usb_lubanlite.h"
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>
#endif
#ifdef RTCARPLAY_MICROPHONE
#include "audio_input_lubanlite.h"
#endif
#ifdef RTCARPLAY_AUDIO
#include "androidauto_audio.h"
#include "audio_sink_lubanlite.h"
#endif
#if defined(RTCARPLAY_DEMO_LAUNCHER)
#include "androidauto_tcp_lubanlite.h"
#include "androidauto_track.h"
#include "androidauto_phone.h"
#if defined(RTCARPLAY_TOUCH_PANEL) && defined(RTCARPLAY_SINGLE_SCREEN_FUSION)
#define AA_PANEL_INPUT
#include "androidauto_touch_queue.h"
#include "touch_panel_lubanlite.h"
#endif
#endif
#include "connection_manager.h"
#include "rtaa/lwip_socket.h"
#include "rtaa/receiver.h"
#include "rtcp/rtcp.h"
#include "rtcp_rtthread.h"
#include "video_sink_lubanlite.h"

enum
{
    IDLE,
    RUNNING,
    STOPPING
};
static atomic_int worker_state;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
static atomic_int projection_result;
#endif
#if defined(PROJECTION_RTTHREAD_AA_USB) || defined(PROJECTION_RTTHREAD_AA_WIRELESS)
static bool running(void)
{
    return atomic_load(&worker_state) == RUNNING;
}
#endif

#if defined(RTCARPLAY_DEMO_LAUNCHER)
static struct rt_mutex track_mutex;
static projection_track_t current_track;
static demo_phone_status_t current_phone;
static bool connected;
static bool wired_session;

#ifdef AA_PANEL_INPUT
static androidauto_touch_queue_t touches;
static bool route_touch;

static void route_video_touch(bool enabled)
{
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    route_touch = enabled;
    if (!enabled)
    {
        touches.count = 0;
        touches.cancel = true;
    }
    rt_mutex_release(&track_mutex);
}

bool androidauto_tcp_touch(carplay_fusion_touch_t action)
{
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    bool owned = connected;
    if (owned && route_touch)
        androidauto_touch_enqueue(&touches, action);
    rt_mutex_release(&track_mutex);
    return owned;
}

static void send_touches(rtaa_receiver *receiver)
{
    androidauto_touch_queue_t batch;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    batch.count = touches.count;
    batch.cancel = touches.cancel;
    memcpy(batch.events, touches.events, batch.count * sizeof(batch.events[0]));
    touches.count = 0;
    touches.cancel = false;
    rt_mutex_release(&track_mutex);
    if (batch.cancel)
        rtaa_receiver_touch_cancel(receiver, rtcp_os_rtthread.now_us());
    for (size_t index = 0; index < batch.count; ++index)
    {
        const carplay_fusion_touch_t *touch = &batch.events[index];
        uint8_t action = touch->phase == RTCP_TOUCH_DOWN ? 0 : touch->phase == RTCP_TOUCH_UP ? 1
                                                                                             : 2;
        rtaa_receiver_touch(receiver, action, touch->id, touch->x, touch->y, rtcp_os_rtthread.now_us());
    }
}
#endif

static int init_track_mutex(void)
{
    return rt_mutex_init(&track_mutex, "aa-track", RT_IPC_FLAG_PRIO);
}
INIT_PREV_EXPORT(init_track_mutex);

bool androidauto_phone_snapshot(projection_track_t *track, demo_phone_status_t *phone, bool *wired)
{
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    bool active = connected;
    *wired = active && wired_session;
    *phone = current_phone;
    if (active)
        *track = current_track;
    rt_mutex_release(&track_mutex);
    return active;
}

static void receiver_state(void *context, rtaa_state state, int error)
{
    (void)context;
    (void)error;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    connected = state == RTAA_CONNECTED;
    if (!connected)
    {
        memset(&current_track, 0, sizeof(current_track));
        memset(&current_phone, 0, sizeof(current_phone));
#ifdef AA_PANEL_INPUT
        touches.count = 0;
        touches.cancel = false;
        route_touch = false;
#endif
    }
    rt_mutex_release(&track_mutex);
}

static int media_metadata(void *context, const rtaa_media_metadata *value)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    androidauto_track_metadata(&current_track, value);
    rt_mutex_release(&track_mutex);
    return RTAA_OK;
}

static int media_status(void *context, const rtaa_media_status *value)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    androidauto_track_status(&current_track, value);
    rt_mutex_release(&track_mutex);
    return RTAA_OK;
}

static void reset_track(void *context)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    memset(&current_track, 0, sizeof(current_track));
    rt_mutex_release(&track_mutex);
}

static int phone_status(void *context, const rtaa_phone_status *value)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    androidauto_phone_update(&current_phone, value);
    rt_mutex_release(&track_mutex);
    return RTAA_OK;
}

static void phone_reset(void *context)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    androidauto_phone_reset(&current_phone);
    rt_mutex_release(&track_mutex);
}

static void phone_battery(void *context, const rtaa_battery_status *value)
{
    (void)context;
    rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
    androidauto_phone_battery(&current_phone, value);
    rt_mutex_release(&track_mutex);
}
#endif

typedef struct
{
    struct sockaddr_in endpoint;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
    uint8_t wireless_channel;
    bool wireless_versioned, bootstrap_only, automatic_bootstrap;
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
    androidauto_usb_route_t route;
    bool lab_identity;
#endif
    uint8_t cert[8192], key[8192], ca[8192], pin[32];
    char hostname[128];
    rtaa_tls_trust_policy trust_policy;
    androidauto_h264_t stream;
    bool video;
#ifdef RTCARPLAY_MICROPHONE
    bool microphone, mic_status_first;
#endif
#ifdef RTCARPLAY_AUDIO
    bool playback;
    rtcp_audio_format_t formats[RTAA_SPEECH + 1];
#endif
#ifdef AA_PANEL_INPUT
    uint8_t input;
#endif
} aa_session_t;

#ifdef RTCARPLAY_MICROPHONE
static int mic_request(void *context, bool open, uint32_t rate, bool ec, bool anc)
{
    (void)context;
    if (!open)
    {
        carplay_pcm_mic_close();
        return RTAA_OK;
    }
    if (rate != 16000 || ec || anc)
        return RTAA_ENOTSUP;
    return carplay_pcm_mic_open() ? RTAA_OK : RTAA_EIO;
}

static int send_mic(rtaa_receiver *receiver)
{
    const uint8_t *bytes;
    uint64_t timestamp;
    int size = carplay_pcm_mic_next(&bytes, &timestamp);
    if (size <= 0)
        return size ? RTAA_EIO : RTAA_OK;
    int rc = rtaa_receiver_microphone(receiver, bytes, (size_t)size, timestamp);
    if (!rc)
        carplay_pcm_mic_consume();
    return rc;
}
#endif

static int load(const char *path, uint8_t *out, size_t capacity, bool pem, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return RTAA_ESECURITY;
    *size = fread(out, 1, capacity - (pem ? 1U : 0U), file);
    int extra = fgetc(file);
    bool valid = !ferror(file) && extra == EOF && *size && (pem || *size == capacity);
    fclose(file);
    if (valid && pem)
        out[(*size)++] = 0;
    return valid ? RTAA_OK : RTAA_ESECURITY;
}

static int load_text(const char *path, char *out, size_t capacity)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return RTAA_ESECURITY;
    size_t size = fread(out, 1, capacity - 1, file);
    int extra = fgetc(file);
    bool valid = !ferror(file) && extra == EOF && size;
    fclose(file);
    if (!valid)
        return RTAA_ESECURITY;
    while (size && (out[size - 1] == '\n' || out[size - 1] == '\r'))
        --size;
    out[size] = 0;
    return size ? RTAA_OK : RTAA_ESECURITY;
}

static int verify_peer(void *context, const uint8_t hash[32]);

static int load_tls_policy(aa_session_t *session, rtaa_tls_config *tls)
{
    char policy[32];
    if (load_text("/data/androidauto/tls-policy", policy, sizeof(policy)))
        return RTAA_ESECURITY;
    tls->trust_policy = RTAA_TLS_CA_HOSTNAME;
    if (!strcmp(policy, "ca-hostname"))
    {
        if (load("/data/androidauto/ca.pem", session->ca, sizeof(session->ca), true, &tls->ca_size) ||
            load_text("/data/androidauto/peer.name", session->hostname, sizeof(session->hostname)))
            return RTAA_ESECURITY;
        tls->hostname = session->hostname;
        tls->ca = session->ca;
    }
    else if (!strcmp(policy, "android-auto-ca"))
    {
        tls->trust_policy = RTAA_TLS_ANDROID_AUTO_CA;
        if (load("/data/androidauto/gal-root.pem", session->ca, sizeof(session->ca), true, &tls->ca_size))
            return RTAA_ESECURITY;
        tls->ca = session->ca;
    }
    else if (!strcmp(policy, "cert-pinning"))
    {
        size_t pin_size;
        tls->trust_policy = RTAA_TLS_CERT_PINNING;
        if (load("/data/androidauto/peer-ca.pem", session->ca, sizeof(session->ca), true, &tls->ca_size) ||
            load("/data/androidauto/peer.sha256", session->pin, sizeof(session->pin), false, &pin_size))
            return RTAA_ESECURITY;
        tls->ca = session->ca;
        tls->peer_ctx = session;
        tls->peer_fingerprint = verify_peer;
    }
    else
        return RTAA_ESECURITY;
    return RTAA_OK;
}

static int verify_peer(void *context, const uint8_t hash[32])
{
    aa_session_t *session = context;
    unsigned difference = 0;
    for (unsigned index = 0; index < sizeof(session->pin); ++index)
        difference |= session->pin[index] ^ hash[index];
    return difference ? RTAA_ESECURITY : RTAA_OK;
}

static int random_bytes(void *context, uint8_t *out, size_t size)
{
    (void)context;
    return rtcp_lubanlite_random(out, size) ? RTAA_OK : RTAA_EIO;
}

#ifdef PROJECTION_RTTHREAD_AA_USB
static int accept_lab_peer(void *context, const uint8_t hash[32])
{
    (void)context;
    (void)hash;
    return RTAA_OK;
}

static int create_lab_identity(aa_session_t *session, rtaa_tls_config *tls)
{
    mbedtls_pk_context key;
    mbedtls_x509write_cert certificate;
    mbedtls_mpi serial;
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&certificate);
    mbedtls_mpi_init(&serial);
    int rc = mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (!rc)
        rc = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), random_bytes, NULL);
    if (!rc)
        rc = mbedtls_mpi_fill_random(&serial, 16, random_bytes, NULL);
    if (!rc && mbedtls_mpi_cmp_int(&serial, 0) == 0)
        rc = mbedtls_mpi_lset(&serial, 1);
    if (!rc)
        rc = mbedtls_x509write_crt_set_serial(&certificate, &serial);
    mbedtls_x509write_crt_set_subject_key(&certificate, &key);
    mbedtls_x509write_crt_set_issuer_key(&certificate, &key);
    mbedtls_x509write_crt_set_md_alg(&certificate, MBEDTLS_MD_SHA256);
    if (!rc)
        rc = mbedtls_x509write_crt_set_subject_name(&certificate, "CN=D213 Android Auto Lab");
    if (!rc)
        rc = mbedtls_x509write_crt_set_issuer_name(&certificate, "CN=D213 Android Auto Lab");
    if (!rc)
        rc = mbedtls_x509write_crt_set_validity(&certificate, "20200101000000", "20491231235959");
    if (!rc)
    {
        rc = mbedtls_x509write_crt_der(&certificate, session->cert, sizeof(session->cert), random_bytes, NULL);
        if (rc > 0)
        {
            tls->certificate = session->cert + sizeof(session->cert) - rc;
            tls->certificate_size = (size_t)rc;
            rc = mbedtls_pk_write_key_der(&key, session->key, sizeof(session->key));
        }
    }
    if (rc > 0)
    {
        tls->private_key = session->key + sizeof(session->key) - rc;
        tls->private_key_size = (size_t)rc;
        tls->peer_fingerprint = accept_lab_peer;
    }
    mbedtls_mpi_free(&serial);
    mbedtls_x509write_crt_free(&certificate);
    mbedtls_pk_free(&key);
    if (rc <= 0)
        rt_kprintf("aa_video: USB lab identity generation failed (%d)\n", rc);
    return rc > 0 ? RTAA_OK : RTAA_ESECURITY;
}
#endif

static int start_media(void *context, rtaa_role role, uint32_t rate, uint8_t channels, uint8_t bits)
{
    (void)rate;
    (void)channels;
    (void)bits;
    aa_session_t *session = context;
#ifdef RTCARPLAY_AUDIO
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
        return androidauto_audio_format(role, rate, channels, bits, &session->formats[role]) ? RTAA_OK : RTAA_ENOTSUP;
#endif
    if (role != RTAA_VIDEO || carplay_video_sink_start(1024, 600) != RTCP_OK)
        return RTAA_EIO;
    session->video = true;
#ifdef AA_PANEL_INPUT
    carplay_fusion_set_touch_limit(session->input);
    route_video_touch(session->input);
#endif
    return RTAA_OK;
}

static bool queue_video(bool configuration, const uint8_t *bytes, size_t size, uint64_t timestamp, void *context)
{
    (void)context;
    return carplay_video_sink_frame_at(configuration, bytes, size, (uint64_t)(uint32_t)timestamp * 1000, rtcp_os_rtthread.now_us());
}

static int media_data(void *context, rtaa_role role, const uint8_t *bytes, size_t size, uint64_t timestamp)
{
    aa_session_t *session = context;
#ifdef RTCARPLAY_AUDIO
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
    {
        uint64_t deadline = rtcp_os_rtthread.now_ms() + 500;
        do
        {
            int result = carplay_audio_sink_queue_pcm(&session->formats[role], bytes, size);
            if (result == RTCP_OK)
                return RTAA_OK;
            if (result != RTCP_ENOMEM && result != RTCP_ETIMEDOUT)
                return RTAA_EIO;
            rt_thread_mdelay(4);
        } while (atomic_load(&worker_state) == RUNNING && rtcp_os_rtthread.now_ms() < deadline);
        return RTAA_ETIMEOUT;
    }
#endif
    return role == RTAA_VIDEO && session->video && androidauto_h264_submit(&session->stream, bytes, size, timestamp, queue_video, NULL) ? RTAA_OK : RTAA_EIO;
}

static void stop_media(void *context, rtaa_role role)
{
    (void)role;
    aa_session_t *session = context;
#ifdef RTCARPLAY_AUDIO
    if (role >= RTAA_MEDIA && role <= RTAA_SPEECH)
        carplay_audio_sink_slot_stop(session->formats[role].stream_slot);
#endif
    if (role == RTAA_VIDEO && session->video)
    {
#ifdef AA_PANEL_INPUT
        route_video_touch(false);
        carplay_fusion_set_touch_limit(0);
#endif
        while (carplay_video_sink_stop() != RTCP_OK)
            rt_thread_mdelay(100);
        session->video = false;
        memset(&session->stream, 0, sizeof(session->stream));
    }
}

#ifdef RTCARPLAY_SINGLE_SCREEN_FUSION
static int video_focus(void *context, bool focused)
{
#ifdef AA_PANEL_INPUT
    aa_session_t *session = context;
    route_video_touch(focused && session->video && session->input);
#else
    (void)context;
#endif
    carplay_fusion_set_projection_hidden(!focused);
    return RTAA_OK;
}
#endif

#ifdef RTCARPLAY_AUDIO
static int audio_focus(void *context, unsigned request)
{
    (void)context;
    carplay_audio_sink_set_volume_db(request == 4 ? -144.0f : 0.0f);
    return androidauto_audio_focus(request);
}
#endif

static int open_endpoint(struct sockaddr_in *endpoint, rtaa_lwip_socket *owner, rtaa_transport *transport)
{
    int fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return RTAA_EIO;
    int result = RTAA_EIO;
    unsigned long on = 1;
    if (lwip_ioctl(fd, FIONBIO, &on) == 0)
    {
        int connected = lwip_connect(fd, (struct sockaddr *)endpoint, sizeof(*endpoint));
        if (connected < 0 && errno == EINPROGRESS)
        {
            struct pollfd pending = { .fd = fd, .events = POLLOUT };
            int error = 0;
            socklen_t length = sizeof(error);
            int ready = lwip_poll(&pending, 1, 3000);
            if (ready > 0 && !lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) && !error)
                connected = 0;
            if (!ready)
                result = RTAA_ETIMEOUT;
        }
        if (!connected)
            result = rtaa_lwip_socket_adopt(owner, fd, transport);
    }
    if (result)
        lwip_close(fd);
    return result;
}

#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
static bool wireless_identity_available(void)
{
    static const char * const paths[] = {
        "/data/androidauto/client.pem", "/data/androidauto/client.key", "/data/androidauto/peer.sha256"
    };
    for (size_t index = 0; index < sizeof(paths) / sizeof(paths[0]); ++index)
    {
        FILE *file = fopen(paths[index], "rb");
        if (!file)
            return false;
        fclose(file);
    }
    return true;
}
#endif

static void run_session(void *context)
{
    aa_session_t *session = context;
    rtaa_lwip_socket owner = RTAA_LWIP_SOCKET_INIT;
    rtaa_receiver_config config = {
        .geometry = { 1280, 720, 0, 0, 0, 0, 1024, 600 },
        .name = "Luban-Lite Projection",
        .manufacturer = "Luban-Lite",
        .model = "D213",
        .protocol_minor = 7,
        .video_fps = 30,
        .idle_ping_after_open = true,
        .version_write_timeout_ms = 2000,
        .write_timeout_ms = 1000,
        .channels = { [RTAA_VIDEO] = { 1, 512 * 1024 } },
        .memory_limit = 1024 * 1024,
        .io_timeout_ms = 20,
        .heartbeat_ms = 2000,
        .session_timeout_ms = 10000,
        .sink = { .ctx = session, .start = start_media, .data = media_data, .stop = stop_media },
    };
    config.memory = rtaa_rtthread_allocator();
#if defined(RTCARPLAY_DEMO_LAUNCHER)
    config.sink.state = receiver_state;
    config.sink.media_metadata = media_metadata;
    config.sink.media_status = media_status;
    config.sink.media_info_reset = reset_track;
    config.sink.phone_status = phone_status;
    config.sink.phone_reset = phone_reset;
    config.sink.battery_status = phone_battery;
    config.channels[RTAA_PHONE] = (rtaa_channel_config){ 9, 8192 };
    config.channels[RTAA_MEDIA_INFO] = (rtaa_channel_config){ 2, 8192 };
#endif
#ifdef RTCARPLAY_SINGLE_SCREEN_FUSION
    config.sink.video_focus = video_focus;
    config.initial_video_focus = true;
#endif
    config.tls = (rtaa_tls_config){ .memory = config.memory, .certificate = session->cert, .private_key = session->key, .random = random_bytes };
    int result;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
    if (session->automatic_bootstrap && !wireless_identity_available())
        session->bootstrap_only = true;
    if (session->bootstrap_only)
        result = RTAA_OK;
    else
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
        if (session->lab_identity)
    {
        rt_kprintf("aa_video: USB lab mode, phone certificate identity is unverified\n");
        result = create_lab_identity(session, &config.tls);
    }
    else
#endif
    {
        result = load("/data/androidauto/client.pem", session->cert, sizeof(session->cert), true, &config.tls.certificate_size);
        if (!result)
            result = load("/data/androidauto/client.key", session->key, sizeof(session->key), true, &config.tls.private_key_size);
        if (!result)
            result = load_tls_policy(session, &config.tls);
        if (result)
            rt_kprintf("aa_video: check client.pem, client.key and tls-policy trust files in /data/androidauto\n");
    }
    bool owned = false;
    rtaa_receiver *receiver = NULL;
    if (!result && atomic_load(&worker_state) == RUNNING)
    {
        owned = carplay_connection_maintenance_acquire();
        result = owned ? RTAA_OK : RTAA_ESTATE;
    }
    if (!result && atomic_load(&worker_state) == RUNNING)
    {
#ifdef RTCARPLAY_DEMO_LAUNCHER
        rt_mutex_take(&track_mutex, RT_WAITING_FOREVER);
#ifdef PROJECTION_RTTHREAD_AA_USB
        wired_session = session->route.port != 0;
#else
        wired_session = false;
#endif
        rt_mutex_release(&track_mutex);
#endif
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
        if (session->wireless_channel)
        {
            result = androidauto_wireless_open(&owner, &config.transport, running, session->wireless_channel, session->wireless_versioned);
            if (!result && session->bootstrap_only)
            {
                rt_kprintf("aa_video: wireless bootstrap passed through TCP; projection needs configured TLS identity\n");
                config.transport.close(config.transport.ctx);
                config.transport = (rtaa_transport){ 0 };
                result = RTAA_AGAIN;
                goto cleanup;
            }
        }
        else
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
            if (session->route.port)
            result = androidauto_usb_open(session->route, &config.transport, running);
        else
#endif
            result = open_endpoint(&session->endpoint, &owner, &config.transport);
    }
#ifdef RTCARPLAY_AUDIO
    bool audio_owned = false;
    if (!result && session->playback && atomic_load(&worker_state) == RUNNING)
    {
        audio_owned = carplay_audio_sink_start() == RTCP_OK;
        if (!audio_owned)
            result = RTAA_EIO;
        else
        {
            config.sink.audio_focus = audio_focus;
            for (unsigned role = RTAA_MEDIA; role <= RTAA_SPEECH; ++role)
                config.channels[role] = (rtaa_channel_config){ (uint8_t)(4 + role), 32768 };
        }
    }
#endif
#ifdef AA_PANEL_INPUT
    if (!result && carplay_touch_panel_is_running())
    {
        _Static_assert(PROJECTION_TOUCH_CONTACTS <= RTAA_MAX_TOUCH_CONTACTS, "projection contact limit");
        unsigned points = carplay_touch_panel_points();
        config.input_touch_only = true;
        if (points > PROJECTION_TOUCH_CONTACTS)
            points = PROJECTION_TOUCH_CONTACTS;
        session->input = config.max_touch_contacts = points ? points : 1;
        config.channels[RTAA_INPUT] = (rtaa_channel_config){ 3, 1024 };
    }
#endif
#ifdef RTCARPLAY_MICROPHONE
    if (!result && session->microphone)
    {
        if (!carplay_audio_input_available())
            result = RTAA_EIO;
        config.microphone_status_first = session->mic_status_first;
        config.channels[RTAA_MIC] = (rtaa_channel_config){ 8, 1024 };
        config.sink.microphone = mic_request;
        config.io_timeout_ms = 5;
    }
#endif
    if (!result && atomic_load(&worker_state) == RUNNING)
        result = rtaa_receiver_create(&config, &receiver);
    if (receiver)
    {
        if (atomic_load(&worker_state) == RUNNING)
            result = rtaa_receiver_start(receiver);
        while (result >= 0 && atomic_load(&worker_state) == RUNNING && rtaa_receiver_state(receiver) != RTAA_CLOSED)
        {
            rtaa_state state = rtaa_receiver_state(receiver);
            result = rtaa_receiver_poll(receiver);
            if (result < 0)
            {
                const char *phase = state == RTAA_VERSION     ? "version"
                                    : state == RTAA_TLS       ? "TLS"
                                    : state == RTAA_DISCOVERY ? "discovery"
                                                              : "session";
                rt_kprintf("aa_video: %s failed (%d)\n", phase, result);
            }
#ifdef RTCARPLAY_MICROPHONE
            if (result >= 0 && session->microphone && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
                result = send_mic(receiver);
#endif
#ifdef AA_PANEL_INPUT
            if (config.input_touch_only && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
                send_touches(receiver);
#endif
        }
#ifdef AA_PANEL_INPUT
        if (config.input_touch_only && rtaa_receiver_state(receiver) == RTAA_CONNECTED)
            rtaa_receiver_touch_cancel(receiver, rtcp_os_rtthread.now_us());
#endif
        rtaa_statistics stats;
        rtaa_receiver_statistics(receiver, &stats);
        rt_kprintf("aa_video: video bytes=%llu audio bytes=%llu mic bytes=%llu ACKs=%llu\n", (unsigned long long)stats.video_bytes, (unsigned long long)stats.audio_bytes, (unsigned long long)stats.microphone_bytes, (unsigned long long)stats.acks);
        rtaa_receiver_destroy(receiver);
#if defined(RTCARPLAY_DEMO_LAUNCHER)
        receiver_state(NULL, RTAA_CLOSED, 0);
#endif
    }
    else if (config.transport.close)
        config.transport.close(config.transport.ctx);
#ifdef RTCARPLAY_AUDIO
    if (audio_owned)
        while (carplay_audio_sink_stop() != RTCP_OK)
            rt_thread_mdelay(100);
#endif
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
cleanup:
    if (session->wireless_channel)
        androidauto_wireless_close();
#endif
    if (owned)
    {
#ifdef RTCARPLAY_SINGLE_SCREEN_FUSION
        carplay_fusion_set_projection_hidden(false);
#endif
        carplay_connection_maintenance_release();
    }
    mbedtls_platform_zeroize(session, sizeof(*session));
    rt_free(session);
    rt_kprintf("aa_video: session ended (%d)\n", result);
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
    atomic_store(&projection_result, atomic_load(&worker_state) == STOPPING ? RTAA_OK : result);
#endif
    atomic_store(&worker_state, IDLE);
}

static bool number(const char *text, unsigned max, unsigned *value)
{
    char *end;
    unsigned long parsed = strtoul(text, &end, 10);
    if (*text < '0' || *text > '9' || *end || parsed > max)
        return false;
    *value = (unsigned)parsed;
    return true;
}

static int start_command(int argc, char **argv, bool automatic_bootstrap)
{
#ifndef PROJECTION_RTTHREAD_AA_WIRELESS
    (void)automatic_bootstrap;
#endif
    if (argc == 2 && !strcmp(argv[1], "stop"))
    {
        int expected = RUNNING;
        atomic_compare_exchange_strong(&worker_state, &expected, STOPPING);
        return 0;
    }
    struct sockaddr_in endpoint = { .sin_family = AF_INET };
    int first_option = 4;
    unsigned port;
#ifdef PROJECTION_RTTHREAD_AA_USB
    androidauto_usb_route_t route = { 0 };
#endif
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
    unsigned wireless_channel = 0;
    if (argc >= 3 && !strcmp(argv[1], "wireless"))
    {
        if (!number(argv[2], 48, &wireless_channel) ||
            !(wireless_channel == 36 || wireless_channel == 40 || wireless_channel == 44 || wireless_channel == 48))
            return RTAA_EINVAL;
        first_option = 3;
    }
    else
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
        if (argc >= 5 && !strcmp(argv[1], "usb"))
    {
        unsigned bus, hub;
        if (!number(argv[2], UINT8_MAX, &bus) || !number(argv[3], UINT8_MAX, &hub) || !number(argv[4], UINT8_MAX, &port) || !port)
            return RTAA_EINVAL;
        route = (androidauto_usb_route_t){ bus, hub, port };
        first_option = 5;
    }
    else
#endif
        if (argc >= 4 && !strcmp(argv[1], "start") && lwip_inet_pton(AF_INET, argv[2], &endpoint.sin_addr) == 1 && number(argv[3], UINT16_MAX, &port) && port)
        endpoint.sin_port = lwip_htons((uint16_t)port);
    else
    {
        rt_kprintf("aa_video start IPV4 PORT [audio] [mic|mic-status-first] | aa_video stop\n");
#ifdef PROJECTION_RTTHREAD_AA_USB
        rt_kprintf("aa_video usb BUS HUB PORT [lab] [audio] [mic|mic-status-first]\n");
#endif
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
        rt_kprintf("aa_video wireless CHANNEL [wpp6] [bootstrap] [audio] [mic|mic-status-first]\n");
#endif
        return RTAA_EINVAL;
    }
    unsigned options = 0;
    enum
    {
        PLAYBACK = 1,
        MIC = 2,
        STATUS_FIRST = 4,
        LAB_IDENTITY = 8,
        WPP_VERSIONED = 16,
        BOOTSTRAP_ONLY = 32
    };
    for (int index = first_option; index < argc; ++index)
    {
        unsigned option = 0;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
        if (wireless_channel && !strcmp(argv[index], "wpp6"))
            option = WPP_VERSIONED;
        if (wireless_channel && !strcmp(argv[index], "bootstrap"))
            option = BOOTSTRAP_ONLY;
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
        if (route.port && !strcmp(argv[index], "lab"))
            option = LAB_IDENTITY;
#endif
#ifdef RTCARPLAY_AUDIO
        if (!strcmp(argv[index], "audio"))
            option = PLAYBACK;
#endif
#ifdef RTCARPLAY_MICROPHONE
        if (!strcmp(argv[index], "mic"))
            option = MIC;
        if (!strcmp(argv[index], "mic-status-first"))
            option = MIC | STATUS_FIRST;
#endif
        if (!option || (options & option))
            return RTAA_EINVAL;
        options |= option;
    }
    int expected = IDLE;
    if (!atomic_compare_exchange_strong(&worker_state, &expected, RUNNING))
        return RTAA_ESTATE;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
    atomic_store(&projection_result, RTAA_OK);
#endif
    aa_session_t *session = rt_calloc(1, sizeof(*session));
    if (session)
    {
        session->endpoint = endpoint;
#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
        session->wireless_channel = (uint8_t)wireless_channel;
        session->wireless_versioned = (options & WPP_VERSIONED) != 0;
        session->bootstrap_only = (options & BOOTSTRAP_ONLY) != 0;
        session->automatic_bootstrap = automatic_bootstrap;
#endif
#ifdef PROJECTION_RTTHREAD_AA_USB
        session->route = route;
        session->lab_identity = (options & LAB_IDENTITY) != 0;
#endif
#ifdef RTCARPLAY_AUDIO
        session->playback = (options & PLAYBACK) != 0;
#endif
#ifdef RTCARPLAY_MICROPHONE
        session->microphone = (options & MIC) != 0;
        session->mic_status_first = (options & STATUS_FIRST) != 0;
#endif
        rt_thread_t worker = rt_thread_create("aa-video", run_session, session, 32768, 16, 10);
        if (worker && rt_thread_startup(worker) == RT_EOK)
            return 0;
        if (worker)
            rt_thread_delete(worker);
        rt_free(session);
    }
    atomic_store(&worker_state, IDLE);
    return RTAA_EBOUNDS;
}

static int aa_video(int argc, char **argv)
{
    return start_command(argc, argv, false);
}
MSH_CMD_EXPORT(aa_video, Android Auto TCP video receiver);

#if defined(PROJECTION_RTTHREAD_AA_WIRELESS) && defined(RTCARPLAY_DEMO_LAUNCHER)
bool androidauto_projection_running(void)
{
    return atomic_load(&worker_state) != IDLE;
}

bool androidauto_projection_stopping(void)
{
    return atomic_load(&worker_state) == STOPPING;
}

int androidauto_projection_result(void)
{
    return atomic_load(&projection_result);
}

int androidauto_projection_select(bool wireless)
{
    if (wireless)
    {
        char *command[] = { "aa_video", "wireless", "36" };
        return start_command(3, command, true);
    }
#if defined(PROJECTION_RTTHREAD_AA_USB) && defined(AIC_USING_USB1_HOST) && !defined(AIC_USING_USB0_HOST) && !defined(AIC_USING_USB0_OTG)
    char *command[] = { "aa_video", "usb", "0", "1", "1", "lab" };
    return aa_video(6, command);
#else
    return RTAA_ENOTSUP;
#endif
}

void androidauto_projection_stop(void)
{
    char *command[] = { "aa_video", "stop" };
    (void)aa_video(2, command);
}
#endif

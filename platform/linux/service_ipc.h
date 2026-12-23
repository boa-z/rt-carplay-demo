#ifndef CARPLAY_SERVICE_IPC_H
#define CARPLAY_SERVICE_IPC_H

#include "carplay_client.h"
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/un.h>
#include <time.h>

enum
{
    DEMO_CONTROL_MAX = 2048,
    DEMO_VIDEO_MAX = CP_VIDEO_MAX,
    DEMO_VIDEO_HEADER = 40,
    DEMO_SERVICE_CLIENTS = 8,
    DEMO_VIDEO_QUEUE = 3,
};

#define DEMO_CONTROL_SOCKET "control.sock"
#define DEMO_VIDEO_SOCKET   "video.sock"
#define DEMO_VERSION_REPLY  "VERSION 2 STATE 1 CPV1"
#define DEMO_CAPS_PREFIX    "CAPS 2 "

typedef cp_state demo_service_status_t;
typedef cp_video_header demo_video_header_t;

static inline uint64_t demo_video_now_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static inline void demo_video_diagnostic(uint64_t *deadline, const char *source, const char *reason,
                                         uint64_t session, uint32_t stream)
{
    uint64_t now = demo_video_now_ms();
    if (now < *deadline)
        return;
    *deadline = now + 5000;
    fprintf(stderr, "carplay: video %s reason=%s session=%" PRIu64 " stream=%" PRIu32 "\n",
            source, reason, session, stream);
}

bool demo_socket_address(struct sockaddr_un *address, const char *directory, const char *name);
int demo_socket_connect(const char *directory, const char *name, int type);
bool demo_status_decode(char *message, demo_service_status_t *status);
void demo_video_encode_header(uint8_t *bytes, const demo_video_header_t *header);
bool demo_video_decode_header(const uint8_t *bytes, demo_video_header_t *header);
bool demo_parse_number(const char *token, uint64_t *value);
bool demo_video_contains_idr(const uint8_t *bytes, size_t size);

#ifndef CARPLAY_WIRE_ONLY
#include "linux_demo.h"

enum
{
    DEMO_RUNNING = CP_RUNNING,
    DEMO_TRANSPORT = CP_TRANSPORT,
    DEMO_AUTHENTICATED = CP_AUTHENTICATED,
    DEMO_SESSION = CP_SESSION,
    DEMO_VIDEO = CP_VIDEO,
    DEMO_AUDIO = CP_AUDIO,
    DEMO_INPUT = CP_INPUT,
    DEMO_WIRED = CP_WIRED,
    DEMO_WIRELESS = CP_WIRELESS,
    DEMO_PLAYING = CP_PLAYING,
    DEMO_BATTERY = CP_BATTERY,
    DEMO_CHARGING = CP_CHARGING,
    DEMO_SIGNAL = CP_SIGNAL,
    DEMO_CALL = CP_CALL,
    DEMO_AIRPLANE = CP_AIRPLANE,
};

typedef struct
{
    int fd;
    bool watching, status_pending;
} demo_control_client_t;

typedef struct
{
    uint8_t *data;
    size_t size, offset, capacity;
} demo_video_packet_t;

typedef struct
{
    int control, video, viewer, ui, touch;
    uint64_t published_session;
    uint32_t published_stream;
    demo_control_client_t clients[DEMO_SERVICE_CLIENTS];
    demo_service_status_t status;
    char snapshot[DEMO_CONTROL_MAX];
    uint8_t configuration[16384];
    size_t configuration_size;
    demo_video_header_t configuration_header;
    demo_video_packet_t packets[DEMO_VIDEO_QUEUE];
    unsigned first, count;
    bool awaiting_idr, need_keyframe;
    uint64_t keyframe_at, diagnostic_at, disconnect_at;
    bool control_bound, video_bound;
    rtcp_receiver_t *receiver;
} demo_service_ipc_t;

int demo_ipc_open(demo_service_ipc_t *ipc, const char *directory);
void demo_ipc_close(demo_service_ipc_t *ipc, const char *directory);
void demo_ipc_step(demo_service_ipc_t *ipc, demo_options_t *options, rtcp_receiver_t *receiver);
void demo_ipc_publish(demo_service_ipc_t *ipc, const demo_service_status_t *status);
void demo_ipc_reset_video(demo_service_ipc_t *ipc);
bool demo_ipc_host_ui(void *context);
int demo_ipc_video(rtcp_video_message_type_t type, uint8_t *bytes, size_t size, size_t prefix,
                   uint64_t sender_ns, uint64_t arrival_us, void *context);

#endif
#endif

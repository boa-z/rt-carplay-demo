#ifndef CARPLAY_SERVICE_IPC_H
#define CARPLAY_SERVICE_IPC_H

#include "linux_demo.h"
#include <sys/un.h>

enum
{
    DEMO_CONTROL_MAX = 2048,
    DEMO_VIDEO_MAX = 1024 * 1024,
    DEMO_VIDEO_HEADER = 40,
    DEMO_SERVICE_CLIENTS = 8,
    DEMO_VIDEO_QUEUE = 3,
};

#define DEMO_CONTROL_SOCKET "control.sock"
#define DEMO_VIDEO_SOCKET   "video.sock"

enum
{
    DEMO_RUNNING = 1 << 0,
    DEMO_TRANSPORT = 1 << 1,
    DEMO_AUTHENTICATED = 1 << 2,
    DEMO_SESSION = 1 << 3,
    DEMO_VIDEO = 1 << 4,
    DEMO_AUDIO = 1 << 5,
    DEMO_INPUT = 1 << 6,
    DEMO_WIRED = 1 << 7,
    DEMO_WIRELESS = 1 << 8,
    DEMO_PLAYING = 1 << 9,
    DEMO_BATTERY = 1 << 10,
    DEMO_CHARGING = 1 << 11,
    DEMO_SIGNAL = 1 << 12,
    DEMO_CALL = 1 << 13,
    DEMO_AIRPLANE = 1 << 14,
};

typedef struct
{
    unsigned flags, owner, stream, width, height, fps;
    uint64_t session, host_ui, pairing;
    int passkey;
    unsigned battery, charging, signal, call;
    char title[129], artist[129], carrier[65], road[129], destination[129], distance[65];
} demo_service_status_t;

typedef struct
{
    uint64_t session, sender_ns, arrival_us;
    uint32_t stream, size;
    bool configuration;
} demo_video_header_t;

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
    demo_control_client_t clients[DEMO_SERVICE_CLIENTS];
    demo_service_status_t status;
    char snapshot[DEMO_CONTROL_MAX];
    uint8_t configuration[16384];
    size_t configuration_size;
    demo_video_header_t configuration_header;
    demo_video_packet_t packets[DEMO_VIDEO_QUEUE];
    unsigned first, count;
    bool awaiting_idr, need_keyframe;
    bool control_bound, video_bound;
    rtcp_receiver_t *receiver;
} demo_service_ipc_t;

bool demo_socket_address(struct sockaddr_un *address, const char *directory, const char *name);
int demo_socket_connect(const char *directory, const char *name, int type);
bool demo_status_decode(char *message, demo_service_status_t *status);
void demo_video_encode_header(uint8_t *bytes, const demo_video_header_t *header);
bool demo_video_decode_header(const uint8_t *bytes, demo_video_header_t *header);

int demo_ipc_open(demo_service_ipc_t *ipc, const char *directory);
void demo_ipc_close(demo_service_ipc_t *ipc, const char *directory);
void demo_ipc_step(demo_service_ipc_t *ipc, demo_options_t *options, rtcp_receiver_t *receiver);
void demo_ipc_publish(demo_service_ipc_t *ipc, const demo_service_status_t *status);
void demo_ipc_reset_video(demo_service_ipc_t *ipc);
bool demo_ipc_host_ui(void *context);
int demo_ipc_video(rtcp_video_message_type_t type, uint8_t *bytes, size_t size, size_t prefix,
                   uint64_t sender_ns, uint64_t arrival_us, void *context);

#endif

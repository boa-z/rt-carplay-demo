#define _GNU_SOURCE
#include "service_ipc.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void verify_packet(int viewer, bool configuration, const uint8_t *payload, size_t size)
{
    uint8_t packet[DEMO_VIDEO_HEADER + 8];
    assert(size <= 8);
    assert(recv(viewer, packet, DEMO_VIDEO_HEADER + size, MSG_WAITALL) == (ssize_t)(DEMO_VIDEO_HEADER + size));
    demo_video_header_t header;
    assert(demo_video_decode_header(packet, &header));
    assert(header.configuration == configuration && header.session == 5 && header.stream == 0 && header.size == size);
    assert(header.sender_ns == 100 && header.arrival_us == 200);
    assert(memcmp(packet + DEMO_VIDEO_HEADER, payload, size) == 0);
}

static void claim_ui(int client, demo_service_ipc_t *ipc, demo_options_t *options, const char *expected)
{
    char reply[32];
    assert(send(client, "UI 1", 4, 0) == 4);
    demo_ipc_step(ipc, options, NULL);
    size_t size = strlen(expected);
    assert(recv(client, reply, sizeof(reply), 0) == (ssize_t)size);
    assert(memcmp(reply, expected, size) == 0);
}

static void verify_control_handoff(const char *directory, demo_service_ipc_t *ipc, demo_options_t *options)
{
    int replacement = demo_socket_connect(directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET);
    int owner = demo_socket_connect(directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET);
    assert(replacement >= 0 && owner >= 0);
    claim_ui(owner, ipc, options, "OK 0");
    claim_ui(replacement, ipc, options, "ERR -7");
    close(owner);
    claim_ui(replacement, ipc, options, "OK 0");
    close(replacement);
    demo_ipc_step(ipc, options, NULL);
}

int main(void)
{
    char directory[] = "/tmp/carplay-video-XXXXXX";
    assert(mkdtemp(directory));
    demo_service_ipc_t ipc;
    assert(demo_ipc_open(&ipc, directory) == RTCP_OK);
    demo_ipc_publish(&ipc, &(demo_service_status_t){ .session = 5, .passkey = -1 });
    demo_options_t options = { 0 };
    verify_control_handoff(directory, &ipc, &options);
    uint8_t config[] = { 0, 0, 0, 1, 0x67 }, idr[] = { 0, 0, 1, 0x65 }, delta[] = { 0, 0, 1, 0x61 };
    assert(demo_ipc_video(RTCP_VIDEO_CONFIG_H264, config, sizeof(config), 0, 100, 200, &ipc) == RTCP_OK);

    for (unsigned connection = 0; connection < 2; ++connection)
    {
        int viewer = demo_socket_connect(directory, DEMO_VIDEO_SOCKET, SOCK_STREAM);
        assert(viewer >= 0);
        demo_ipc_step(&ipc, &options, NULL);
        assert(demo_ipc_video(RTCP_VIDEO_FRAME_H264, delta, sizeof(delta), 0, 100, 200, &ipc) == RTCP_OK);
        demo_ipc_step(&ipc, &options, NULL);
        char unexpected;
        assert(recv(viewer, &unexpected, 1, 0) == -1 && errno == EAGAIN);
        assert(demo_ipc_video(RTCP_VIDEO_FRAME_H264, idr, sizeof(idr), 0, 100, 200, &ipc) == RTCP_OK);
        demo_ipc_step(&ipc, &options, NULL);
        verify_packet(viewer, true, config, sizeof(config));
        verify_packet(viewer, false, idr, sizeof(idr));
        close(viewer);
    }

    int slow_viewer = demo_socket_connect(directory, DEMO_VIDEO_SOCKET, SOCK_STREAM);
    assert(slow_viewer >= 0);
    demo_ipc_step(&ipc, &options, NULL);
    assert(demo_ipc_video(RTCP_VIDEO_FRAME_H264, idr, sizeof(idr), 0, 100, 200, &ipc) == RTCP_OK);
    for (unsigned index = 0; index < DEMO_VIDEO_QUEUE; ++index)
        assert(demo_ipc_video(RTCP_VIDEO_FRAME_H264, delta, sizeof(delta), 0, 100, 200, &ipc) == RTCP_OK);
    char unexpected;
    assert(recv(slow_viewer, &unexpected, 1, 0) == 0);
    close(slow_viewer);
    demo_ipc_close(&ipc, directory);
    assert(rmdir(directory) == 0);
    return 0;
}

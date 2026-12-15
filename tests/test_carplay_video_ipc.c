#define _GNU_SOURCE
#include "service_ipc.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

static int next_video(cp_client *client, cp_video_header *header, const uint8_t **payload)
{
    for (unsigned attempt = 0; attempt < 1000; ++attempt)
    {
        int result = cp_client_video(client, header, payload);
        if (result)
            return result;
        usleep(1000);
    }
    return CP_ETIMEDOUT;
}

static void run_client(const char *directory)
{
    cp_client *client = cp_client_open(directory);
    cp_client *observer = cp_client_open(directory);
    assert(client && observer);
    unsigned required = CP_CAP_VIDEO | CP_CAP_INPUT | CP_CAP_STREAM_GUARD | CP_CAP_HMI | CP_CAP_RELEASE;
    assert((cp_client_capabilities(client) & required) == required);
    assert(cp_client_watch(observer) == CP_OK);
    cp_state state;
    assert(cp_client_next(observer, &state, 1000) == 1 && state.session == 5);
    assert(cp_client_next(observer, &state, 0) == 0);
    assert(cp_client_status(observer, &state) == CP_ESTATE);
    assert(cp_client_claim(observer, true) == CP_ESTATE);
    assert(cp_client_claim(client, true) == CP_OK);
    assert(cp_client_status(client, &state) == CP_OK);
    assert(state.session == 5 && state.stream == 3 && !strcmp(state.title, "Track name"));
    assert(cp_client_watch(client) == CP_ESTATE);
    cp_request request = { .command = CP_RELEASE, .session = 5, .stream = 2 };
    assert(cp_client_send(client, &request) == CP_ESTATE);
    request.stream = 3;
    assert(cp_client_send(client, &request) == CP_OK);
    cp_video_header header;
    const uint8_t *payload;
    assert(next_video(client, &header, &payload) == CP_ESTATE);
    assert(next_video(client, &header, &payload) == CP_ESTATE);
    assert(next_video(client, &header, &payload) == CP_EIO);
    assert(next_video(client, &header, &payload) == CP_EIO);
    assert(next_video(client, &header, &payload) == 1);
    assert(header.configuration && header.size == 4 && payload[3] == 0x67);
    assert(next_video(client, &header, &payload) == 1);
    assert(!header.configuration && header.size == 4 && payload[3] == 0x65);
    assert(cp_client_claim(client, false) == CP_OK);
    assert(cp_client_send(client, &request) == CP_ESTATE);
    assert(cp_client_video(client, &header, &payload) == CP_ESTATE);
    cp_client_close(observer);
    cp_client_close(client);
}

static void verify_client(const char *directory, demo_service_ipc_t *ipc, demo_options_t *options)
{
    demo_ipc_publish(ipc, &(cp_state){ .session = 5, .stream = 3, .flags = CP_VIDEO, .title = "Track\nname" });
    pid_t child = fork();
    assert(child >= 0);
    if (!child)
    {
        close(ipc->control);
        close(ipc->video);
        run_client(directory);
        _exit(0);
    }
    unsigned connection = 0;
    bool attached = false;
    int status;
    while (waitpid(child, &status, WNOHANG) == 0)
    {
        demo_ipc_step(ipc, options, NULL);
        if (ipc->viewer < 0)
            attached = false;
        else if (!attached)
        {
            attached = true;
            ++connection;
            cp_video_header header = { .session = connection == 1 ? 4 : 5, .stream = connection == 2 ? 2 : 3,
                                       .configuration = connection != 4, .size = connection == 3 ? CP_VIDEO_MAX + 1 : 4 };
            uint8_t packet[DEMO_VIDEO_HEADER + 4] = { 0 };
            demo_video_encode_header(packet, &header);
            packet[DEMO_VIDEO_HEADER + 2] = 1;
            packet[DEMO_VIDEO_HEADER + 3] = 0x67;
            assert(send(ipc->viewer, packet, 7, MSG_NOSIGNAL) == 7);
            usleep(3000);
            assert(send(ipc->viewer, packet + 7, sizeof(packet) - 7, MSG_NOSIGNAL) == (ssize_t)sizeof(packet) - 7);
            if (connection == 5)
            {
                header.configuration = false;
                demo_video_encode_header(packet, &header);
                packet[DEMO_VIDEO_HEADER + 3] = 0x65;
                assert(send(ipc->viewer, packet, sizeof(packet), MSG_NOSIGNAL) == (ssize_t)sizeof(packet));
            }
            else
            {
                close(ipc->viewer);
                ipc->viewer = -1;
                attached = false;
            }
        }
        usleep(1000);
    }
    assert(WIFEXITED(status) && !WEXITSTATUS(status) && connection == 5);
    demo_ipc_step(ipc, options, NULL);
    assert(ipc->ui == -1 && ipc->viewer == -1);
}

static void verify_wire(void)
{
    char overflow[] = "STATE 1 4294967296 0 0 1 0 0 -1 800 480 30 0 0 0 0\n\n\n\n\n\n";
    char invalid[] = "STATE 1 1 0 0 1 0 0 -1 800 480 30 0 0 0 0\n\n\n\n\n\nextra\n";
    char truncated[] = "STATE 1 1 0 0";
    cp_state state;
    assert(!demo_status_decode(overflow, &state));
    assert(!demo_status_decode(invalid, &state));
    assert(!demo_status_decode(truncated, &state));
    uint8_t packet[DEMO_VIDEO_HEADER];
    cp_video_header header = { .size = CP_VIDEO_MAX, .session = UINT64_MAX, .stream = UINT32_MAX };
    demo_video_encode_header(packet, &header);
    assert(!memcmp(packet, "CPV1", 4) && demo_video_decode_header(packet, &header));
    assert(header.session == UINT64_MAX && header.stream == UINT32_MAX && header.size == CP_VIDEO_MAX);
    packet[3] = '2';
    assert(!demo_video_decode_header(packet, &header));
}

int main(void)
{
    verify_wire();
    char directory[] = "/tmp/carplay-video-XXXXXX";
    assert(mkdtemp(directory));
    demo_service_ipc_t ipc;
    assert(chmod(directory, 0755) == 0);
    assert(demo_ipc_open(&ipc, directory) == RTCP_EIO);
    assert(!cp_client_open(directory) && errno == EACCES);
    assert(chmod(directory, 0700) == 0);
    assert(demo_ipc_open(&ipc, directory) == RTCP_OK);
    demo_service_ipc_t other;
    assert(demo_ipc_open(&other, directory) == RTCP_EIO);
    demo_ipc_publish(&ipc, &(demo_service_status_t){ .session = 5, .passkey = -1, .flags = CP_VIDEO });
    demo_options_t options = { 0 };
    verify_control_handoff(directory, &ipc, &options);
    int owner = demo_socket_connect(directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET);
    assert(owner >= 0);
    claim_ui(owner, &ipc, &options, "OK 0");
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
    close(owner);
    demo_ipc_step(&ipc, &options, NULL);
    verify_client(directory, &ipc, &options);
    demo_ipc_close(&ipc, directory);
    assert(rmdir(directory) == 0);
    return 0;
}

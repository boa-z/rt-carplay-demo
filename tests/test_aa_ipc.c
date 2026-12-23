#define _GNU_SOURCE
#include "aa_ipc.h"
#include "aa_wire.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned char source[AA_VIDEO_MAX], output[AA_VIDEO_MAX];
static const uint64_t timestamp = UINT64_C(12345678901);

static void check_wire(void)
{
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sockets));
    assert(!aa_write(sockets[0], AA_ACK, -2, NULL, 0, NULL, 0));
    const uint8_t ack[] = { 'A', 'A', 'I', 'P', 3, 0, 5, 0, 0, 0, 0, 0, 254, 255, 255, 255 };
    uint8_t bytes[AA_STATE_SIZE];
    assert(recv(sockets[1], bytes, sizeof(bytes), 0) == sizeof(ack));
    assert(!memcmp(bytes, ack, sizeof(ack)));
    close(sockets[0]);
    close(sockets[1]);
    aa_request request = { .generation = UINT64_C(0x0807060504030201), .stream_generation = 9,
                           .hmi = 17, .pairing = 25, .command = AA_ROTARY, .args = { -2, INT32_MIN } };
    const uint8_t command[52] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, [16] = 17, [24] = 25, [32] = 8,
                                  [36] = 254, 255, 255, 255, [43] = 128 };
    aa_encode_request(bytes, &request);
    assert(!memcmp(bytes, command, sizeof(command)));
    aa_request decoded;
    aa_decode_request(&decoded, command);
    assert(decoded.args[0] == -2 && decoded.args[1] == INT32_MIN && decoded.generation == request.generation);
    aa_fragment frame = { request.generation, 9, 17, 25, 0x123456, 0x010203 };
    const uint8_t fragment[40] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, [16] = 17, [24] = 25,
                                   [32] = 0x56, 0x34, 0x12, 0, 3, 2, 1, 0 };
    aa_encode_fragment(bytes, &frame);
    assert(!memcmp(bytes, fragment, sizeof(fragment)));
    aa_state state = { .generation = request.generation, .capabilities = 0x12345678, .error = -2,
                       .usb_error = -5, .wireless_error = -6, .call_summary = "call" };
    state.device[1] = 'x';
    aa_encode_state(bytes, &state);
    assert(!memcmp(bytes, command, 8) && !memcmp(bytes + 84, "\x78\x56\x34\x12", 4));
    assert(bytes[108] == 254 && bytes[111] == 255 && !bytes[173] && !memcmp(bytes + 815, "call", 5));
    assert(!aa_decode_state(&state, bytes) && state.version == 3 && state.error == -2);
    assert(state.usb_error == -5 && state.wireless_error == -6);
    bytes[sizeof(bytes) - 1] = 1;
    assert(aa_decode_state(&state, bytes) < 0);
}

typedef struct
{
    aa_ipc *ipc;
    aa_state state;
    int keyframes, releases, done;
} fixture;

static int dispatch(void *ctx, const aa_request *request)
{
    fixture *server = ctx;
    uint64_t generation = server->state.generation;
    uint64_t stream = server->state.stream_generation;
    assert(request->generation == generation);
    switch (request->command)
    {
    case AA_KEYFRAME:
        ++server->keyframes;
        return 0;
    case AA_RELEASE:
        ++server->releases;
        return 0;
    case AA_CONFIRM:
        assert(request->pairing == 99);
        return -EPERM;
    case AA_VOLUME:
        server->state.volume = request->args[0];
        return 0;
    case AA_DISPLAY:
        assert(!aa_ipc_video(server->ipc, generation, stream, source, AA_VIDEO_MAX, timestamp));
        ++server->state.stream_generation;
        return 0;
    case AA_TOUCH:
        assert(!aa_ipc_video(server->ipc, generation, stream, source, request->args[0], timestamp));
        return 0;
    case AA_KEY:
        for (int index = 0; index < 64; ++index)
            if (aa_ipc_video(server->ipc, generation, stream, source, AA_VIDEO_MAX, timestamp))
                return -errno;
        abort();
    case AA_DISCOVER:
        assert(server->keyframes == request->args[0] && server->releases == request->args[1]);
        return 0;
    case AA_DISCONNECT:
        server->done = 1;
        return 0;
    default:
        abort();
    }
}

static void serve(const char *path, int ready)
{
    fixture server = { .ipc = aa_ipc_open(path), .state = { .generation = 7, .pairing = 99, .device = "phone",
                        .stream_generation = 1, .phase = AA_PROJECTING, .focused = 1, .capabilities = AA_CAP_HMI } };
    assert(server.ipc);
    assert(!aa_ipc_open(path) && errno == EADDRINUSE);
    aa_ipc_step(server.ipc, &server.state, dispatch, &server);
    assert(aa_ipc_video(server.ipc, 6, 1, source, 1, 0) == -1 && errno == ESTALE);
    assert(aa_ipc_video(server.ipc, 7, 2, source, 1, 0) == -1 && errno == ESTALE);
    assert(aa_ipc_video(server.ipc, 7, 1, source, AA_VIDEO_MAX + 1, 0) == -1 && errno == EMSGSIZE);
    assert(write(ready, "x", 1) == 1);
    close(ready);
    while (!server.done)
    {
        aa_ipc_step(server.ipc, &server.state, dispatch, &server);
        usleep(500);
    }
    aa_ipc_close(server.ipc);
}

static void check_paths(char *directory, const char *path)
{
    struct stat node;
    assert(!chmod(directory, 0755));
    assert(!aa_ipc_open(path) && errno == EACCES);
    assert(!chmod(directory, 0700));
    assert(!symlink("missing", path));
    assert(!aa_ipc_open(path) && !aa_client_open(path));
    assert(!lstat(path, &node) && S_ISLNK(node.st_mode));
    assert(!unlink(path));
    aa_ipc *ipc = aa_ipc_open(path);
    assert(ipc && !lstat(path, &node) && (node.st_mode & 0777) == 0600);
    assert(!unlink(path));
    FILE *file = fopen(path, "wx");
    assert(file && !fclose(file));
    aa_ipc_close(ipc);
    assert(!aa_ipc_open(path) && !lstat(path, &node) && S_ISREG(node.st_mode));
    assert(!unlink(path));
}

static int raw_peer(const char *path)
{
    struct sockaddr_un address = { 0 };
    assert(!aa_address(&address, path));
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK, 0);
    assert(fd >= 0 && !connect(fd, (struct sockaddr *)&address, sizeof(address)));
    return fd;
}

static void check_peers(const char *path)
{
    aa_ipc *ipc = aa_ipc_open(path);
    assert(ipc);
    aa_state state = { 0 };
    aa_header header;
    unsigned char packet[AA_HEADER_SIZE + 1] = { 'A', 'A', 'I', 'P', 2, 0, AA_SUBSCRIBE, 0, 1 };
    unsigned char byte;
    for (int index = 0; index < 2; ++index)
    {
        int fd = raw_peer(path);
        assert(send(fd, packet, sizeof(packet), 0) == sizeof(packet));
        aa_ipc_step(ipc, &state, NULL, NULL);
        if (!index)
            assert(!aa_read(fd, &header, NULL, 0) && header.type == AA_ACK && header.result == -EPROTONOSUPPORT);
        assert(recv(fd, &byte, 1, 0) == 0);
        close(fd);
        packet[4] = AA_CLIENT_VERSION;
        packet[8] = 2;
    }
    int peers[8];
    for (int index = 0; index < 8; ++index)
        peers[index] = raw_peer(path);
    aa_ipc_step(ipc, &state, NULL, NULL);
    int extra = raw_peer(path);
    aa_ipc_step(ipc, &state, NULL, NULL);
    assert(recv(extra, &byte, 1, 0) == 0);
    close(extra);
    for (int index = 0; index < 8; ++index)
        close(peers[index]);
    aa_ipc_step(ipc, &state, NULL, NULL);
    int replacement = raw_peer(path);
    unsigned char video = 0;
    assert(!aa_write(replacement, AA_SUBSCRIBE, 0, &video, 1, NULL, 0));
    aa_ipc_step(ipc, &state, NULL, NULL);
    assert(!aa_read(replacement, &header, NULL, 0) && header.type == AA_ACK && !header.result);
    uint8_t snapshot[AA_STATE_SIZE];
    assert(!aa_read(replacement, &header, snapshot, sizeof(snapshot)) && header.type == AA_STATUS);
    assert(header.size == sizeof(snapshot) && !aa_decode_state(&state, snapshot));
    close(replacement);
    aa_ipc_close(ipc);
}

static void clients(const char *path)
{
    aa_client *control = aa_client_open(path), *viewer = aa_client_open(path), *other = aa_client_open(path);
    aa_client *observer = aa_client_open(path);
    assert(control && viewer && other && observer);
    assert(!aa_client_subscribe(observer, 0));
    assert(!aa_client_subscribe(viewer, 1));
    assert(aa_client_subscribe(other, 1) == -1 && errno == EBUSY);
    aa_state state;
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS);
    assert(state.version == 3 && state.generation == 7 && state.stream_generation == 1 && !state.hmi);
    assert(state.capabilities == AA_CAP_HMI && !strcmp(state.device, "phone"));
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 15) == 0);
    assert(aa_client_next(viewer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS);
    uint64_t hmi = state.hmi;
    assert(hmi);
    aa_request request = { .generation = 6, .command = AA_CONFIRM, .pairing = 99 };
    assert(aa_client_send(control, &request) == -1 && errno == ESTALE);
    request.generation = 7;
    request.pairing = 98;
    assert(aa_client_send(control, &request) == -1 && errno == ESTALE);
    request.pairing = 99;
    assert(aa_client_send(control, &request) == -1 && errno == EPERM);
    request = (aa_request){ .generation = 7, .command = AA_VOLUME, .args = { 42 } };
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS && state.volume == 42 && !state.hmi);
    assert(aa_client_next(viewer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS && state.volume == 42);
    request.command = AA_TOUCH;
    request.args[0] = AA_VIDEO_MAX;
    assert(aa_client_send(control, &request) < 0 && errno == ESTALE);
    request.stream_generation = 1;
    assert(aa_client_send(control, &request) < 0 && errno == EBUSY);
    request.hmi = hmi ^ 2;
    assert(aa_client_send(control, &request) < 0 && errno == ESTALE);
    request.hmi = hmi;
    assert(!aa_client_send(control, &request));
    assert(aa_client_send(other, &request) < 0 && errno == EBUSY);
    size_t length;
    uint64_t pts;
    state.generation = 0;
    assert(aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000) == AA_VIDEO);
    assert(length == AA_VIDEO_MAX && !memcmp(output, source, length) && pts == timestamp && state.generation == 7);
    assert(state.stream_generation == 1 && state.hmi == hmi);
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 0) == 0);
    request.command = AA_DISPLAY;
    assert(!aa_client_send(control, &request));
    int event = aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000);
    if (event == AA_VIDEO)
    {
        assert(state.generation == 7 && length == AA_VIDEO_MAX);
        event = aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000);
    }
    assert(event == AA_STATUS && state.generation == 7 && state.stream_generation == 2);
    request.command = AA_TOUCH;
    request.args[0] = 20001;
    assert(aa_client_send(control, &request) < 0 && errno == ESTALE);
    request.stream_generation = 2;
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(viewer, &state, output, 10, &length, &pts, 1000) == -1 && errno == EMSGSIZE);
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 1000) == AA_VIDEO);
    assert(length == 20001 && !memcmp(output, source, length) && state.stream_generation == 2);
    aa_client_close(control);
    control = aa_client_open(path);
    assert(control);
    assert(!aa_client_send(control, &(aa_request){ .generation = 7, .command = AA_DISCOVER, .args = { 1, 2 } }));
    request.command = AA_KEY;
    assert(aa_client_send(control, &request) == -1 && errno == EAGAIN);
    assert(!aa_client_subscribe(other, 1));
    assert(aa_client_next(other, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS && state.hmi && state.hmi != hmi);
    assert(aa_client_send(control, &request) < 0 && errno == ESTALE);
    aa_client_close(viewer);
    aa_client_close(other);
    aa_client_close(observer);
    request.command = AA_VOLUME;
    request.args[0] = 42;
    assert(!aa_client_send(control, &request));
    request = (aa_request){ .generation = 7, .command = AA_DISCOVER, .args = { 2, 4 } };
    assert(!aa_client_send(control, &request));
    request.command = AA_DISCONNECT;
    assert(!aa_client_send(control, &request));
    aa_client_close(control);
}

int main(void)
{
    check_wire();
    char directory[] = "/tmp/aa-ipc-XXXXXX", path[108];
    assert(mkdtemp(directory));
    snprintf(path, sizeof(path), "%s/control.sock", directory);
    check_paths(directory, path);
    check_peers(path);
    for (size_t index = 0; index < sizeof(source); ++index)
        source[index] = (unsigned char)(index * 17 + index / 16384);
    int ready[2];
    assert(!pipe(ready));
    pid_t child = fork();
    assert(child >= 0);
    alarm(10);
    if (!child)
    {
        close(ready[0]);
        serve(path, ready[1]);
        return 0;
    }
    close(ready[1]);
    char token;
    assert(read(ready[0], &token, 1) == 1);
    close(ready[0]);
    clients(path);
    int result;
    assert(waitpid(child, &result, 0) == child && !result);
    assert(!rmdir(directory));
    puts("AA IPC passed");
    return 0;
}

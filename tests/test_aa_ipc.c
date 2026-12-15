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
        assert(!aa_ipc_video(server->ipc, generation, source, AA_VIDEO_MAX, timestamp));
        ++server->state.generation;
        return 0;
    case AA_TOUCH:
        assert(!aa_ipc_video(server->ipc, generation, source, request->args[0], timestamp));
        return 0;
    case AA_KEY:
        for (int index = 0; index < 64; ++index)
            if (aa_ipc_video(server->ipc, generation, source, AA_VIDEO_MAX, timestamp))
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
    fixture server = { .ipc = aa_ipc_open(path), .state = { .generation = 7, .pairing = 99, .device = "phone" } };
    assert(server.ipc);
    assert(!aa_ipc_open(path) && errno == EADDRINUSE);
    aa_ipc_step(server.ipc, &server.state, dispatch, &server);
    assert(aa_ipc_video(server.ipc, 6, source, 1, 0) == -1 && errno == ESTALE);
    assert(aa_ipc_video(server.ipc, 7, source, AA_VIDEO_MAX + 1, 0) == -1 && errno == EMSGSIZE);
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
    aa_header header = { "AAIP", AA_CLIENT_VERSION + 1, AA_SUBSCRIBE, 1, 0 };
    unsigned char packet[sizeof(header) + 1] = { 0 };
    unsigned char byte;
    for (int index = 0; index < 2; ++index)
    {
        int fd = raw_peer(path);
        memcpy(packet, &header, sizeof(header));
        assert(send(fd, packet, sizeof(packet), 0) == sizeof(packet));
        aa_ipc_step(ipc, &state, NULL, NULL);
        assert(recv(fd, &byte, 1, 0) == 0);
        close(fd);
        header.version = AA_CLIENT_VERSION;
        header.size = 2;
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
    assert(!aa_read(replacement, &header, &state, sizeof(state)) && header.type == AA_STATUS);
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
    assert(state.generation == 7 && !strcmp(state.device, "phone"));
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 15) == 0);
    assert(aa_client_next(viewer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS);
    aa_request request = { .generation = 6, .command = AA_CONFIRM, .pairing = 99 };
    assert(aa_client_send(control, &request) == -1 && errno == ESTALE);
    request.generation = 7;
    request.pairing = 98;
    assert(aa_client_send(control, &request) == -1 && errno == ESTALE);
    request.pairing = 99;
    assert(aa_client_send(control, &request) == -1 && errno == EPERM);
    request = (aa_request){ .generation = 7, .command = AA_VOLUME, .args = { 42 } };
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS && state.volume == 42);
    assert(aa_client_next(viewer, &state, NULL, 0, NULL, NULL, 1000) == AA_STATUS && state.volume == 42);
    request.command = AA_TOUCH;
    request.args[0] = AA_VIDEO_MAX;
    assert(!aa_client_send(control, &request));
    size_t length;
    uint64_t pts;
    state.generation = 0;
    assert(aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000) == AA_VIDEO);
    assert(length == AA_VIDEO_MAX && !memcmp(output, source, length) && pts == timestamp && state.generation == 7);
    assert(aa_client_next(observer, &state, NULL, 0, NULL, NULL, 0) == 0);
    request.command = AA_DISPLAY;
    assert(!aa_client_send(control, &request));
    int event = aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000);
    if (event == AA_VIDEO)
    {
        assert(state.generation == 7 && length == AA_VIDEO_MAX);
        event = aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 2000);
    }
    assert(event == AA_STATUS && state.generation == 8);
    request.generation = 8;
    request.command = AA_TOUCH;
    request.args[0] = 20001;
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(viewer, &state, output, 10, &length, &pts, 1000) == -1 && errno == EMSGSIZE);
    assert(!aa_client_send(control, &request));
    assert(aa_client_next(viewer, &state, output, sizeof(output), &length, &pts, 1000) == AA_VIDEO);
    assert(length == 20001 && !memcmp(output, source, length) && state.generation == 8);
    request.command = AA_KEY;
    assert(aa_client_send(control, &request) == -1 && errno == EAGAIN);
    assert(!aa_client_subscribe(other, 1));
    aa_client_close(viewer);
    aa_client_close(other);
    aa_client_close(observer);
    request.command = AA_VOLUME;
    request.args[0] = 42;
    assert(!aa_client_send(control, &request));
    request = (aa_request){ .generation = 8, .command = AA_DISCOVER, .args = { 2, 2 } };
    assert(!aa_client_send(control, &request));
    request.command = AA_DISCONNECT;
    assert(!aa_client_send(control, &request));
    aa_client_close(control);
}

int main(void)
{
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

#define _GNU_SOURCE
#include "aa_ipc.h"
#include "aa_wire.h"
#include <stdbool.h>
#include <stdlib.h>
#include <sys/random.h>
#include <time.h>

enum
{
    AA_PEERS = 8
};

typedef struct
{
    int fd, subscribed, pending_status;
    uint64_t hmi;
} aa_peer;

struct aa_ipc
{
    int listener;
    bool release, need_keyframe;
    uint64_t retry_ms;
    struct sockaddr_un address;
    struct stat bound;
    aa_peer peers[AA_PEERS], *primary, *input;
    aa_state state;
    uint8_t snapshot[AA_STATE_SIZE];
    aa_fragment frame;
    unsigned char pending[AA_VIDEO_MAX];
};

static void drop(aa_ipc *ipc, aa_peer *peer)
{
    if (peer == ipc->input || peer == ipc->primary)
    {
        ipc->input = NULL;
        ipc->release = true;
    }
    if (peer == ipc->primary)
    {
        ipc->primary = NULL;
        ipc->frame.total = 0;
        ipc->need_keyframe = false;
    }
    close(peer->fd);
    *peer = (aa_peer){ .fd = -1 };
}

void aa_ipc_close(aa_ipc *ipc)
{
    if (!ipc)
        return;
    for (int index = 0; index < AA_PEERS; ++index)
        if (ipc->peers[index].fd >= 0)
            drop(ipc, &ipc->peers[index]);
    struct stat current;
    const char *path = ipc->address.sun_path;
    if (S_ISSOCK(ipc->bound.st_mode) && !lstat(path, &current) && S_ISSOCK(current.st_mode) &&
        current.st_dev == ipc->bound.st_dev && current.st_ino == ipc->bound.st_ino)
        unlink(path);
    if (ipc->listener >= 0)
        close(ipc->listener);
    free(ipc);
}

aa_ipc *aa_ipc_open(const char *path)
{
    aa_ipc *ipc = calloc(1, sizeof(*ipc));
    if (!ipc)
        return NULL;
    for (int index = 0; index < AA_PEERS; ++index)
        ipc->peers[index].fd = -1;
    ipc->listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    const char *name = ipc->address.sun_path;
    if (ipc->listener < 0 || aa_address(&ipc->address, path) ||
        bind(ipc->listener, (struct sockaddr *)&ipc->address, sizeof(ipc->address)) ||
        lstat(name, &ipc->bound) || chmod(name, 0600) || listen(ipc->listener, AA_PEERS))
    {
        int saved = errno;
        aa_ipc_close(ipc);
        errno = saved;
        return NULL;
    }
    return ipc;
}

static void accept_peers(aa_ipc *ipc)
{
    for (int attempt = 0; attempt < AA_PEERS; ++attempt)
    {
        int fd = accept4(ipc->listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            break;
        int slot = 0;
        while (slot < AA_PEERS && ipc->peers[slot].fd >= 0)
            ++slot;
        if (slot == AA_PEERS || aa_check_peer(fd))
            close(fd);
        else
            ipc->peers[slot].fd = fd;
    }
}

static int flush_video(aa_ipc *ipc, const unsigned char *data)
{
    aa_fragment *frame = &ipc->frame;
    while (frame->offset < frame->total)
    {
        size_t length = frame->total - frame->offset;
        if (length > AA_CHUNK)
            length = AA_CHUNK;
        uint8_t bytes[AA_FRAGMENT_SIZE];
        aa_encode_fragment(bytes, frame);
        if (aa_write(ipc->primary->fd, AA_VIDEO, 0, bytes, sizeof(bytes), data + frame->offset, length))
        {
            if (errno != EAGAIN && errno != EINTR)
            {
                int saved = errno;
                drop(ipc, ipc->primary);
                return aa_fail(saved);
            }
            if (data != ipc->pending)
                memcpy(ipc->pending + frame->offset, data + frame->offset, frame->total - frame->offset);
            return 0;
        }
        frame->offset += length;
    }
    frame->total = 0;
    return 0;
}

int aa_ipc_video(aa_ipc *ipc, uint64_t generation, uint64_t stream_generation,
                 const void *bytes, size_t length, uint64_t timestamp_us)
{
    if (!ipc || !generation || !bytes || !length)
        return aa_fail(EINVAL);
    if (length > AA_VIDEO_MAX)
        return aa_fail(EMSGSIZE);
    if (generation != ipc->state.generation || !stream_generation ||
        stream_generation != ipc->state.stream_generation || ipc->state.phase != AA_PROJECTING)
        return aa_fail(ESTALE);
    if (!ipc->primary)
        return 0;
    if (ipc->frame.total && flush_video(ipc, ipc->pending))
        return -1;
    if (ipc->frame.total)
    {
        drop(ipc, ipc->primary);
        return aa_fail(EAGAIN);
    }
    ipc->frame = (aa_fragment){ generation, stream_generation, timestamp_us, ipc->frame.sequence + 1, length, 0 };
    return flush_video(ipc, bytes);
}

static int command(aa_ipc *ipc, aa_peer *peer, const aa_request *request, aa_dispatch dispatch, void *ctx)
{
    const aa_state *state = &ipc->state;
    if (request->command < AA_CONNECT || request->command > AA_RELEASE)
        return -EINVAL;
    if (request->generation != state->generation ||
        (request->command == AA_CONFIRM && (!request->pairing || request->pairing != state->pairing)))
        return -ESTALE;
    bool input = request->command == AA_TOUCH || request->command == AA_KEY ||
                 request->command == AA_ROTARY || request->command == AA_RELEASE;
    bool stream = input || request->command == AA_KEYFRAME;
    if (stream && request->stream_generation != state->stream_generation)
        return -ESTALE;
    if (stream || request->command == AA_DISPLAY)
    {
        if (request->hmi && (!ipc->primary || request->hmi != ipc->primary->hmi))
            return -ESTALE;
        if (ipc->primary && !request->hmi)
            return -EBUSY;
    }
    if (input && (ipc->release || (ipc->input && ipc->input != peer)))
        return -EBUSY;
    int result = dispatch ? dispatch(ctx, request) : -ENOSYS;
    if (!result && input)
        ipc->input = request->command == AA_RELEASE ? NULL : peer;
    return result;
}

static int status(aa_peer *peer, const aa_ipc *ipc)
{
    if (!peer->hmi)
        return aa_write(peer->fd, AA_STATUS, 0, ipc->snapshot, AA_STATE_SIZE, NULL, 0);
    aa_state state = ipc->state;
    state.hmi = peer->hmi;
    uint8_t bytes[AA_STATE_SIZE];
    aa_encode_state(bytes, &state);
    return aa_write(peer->fd, AA_STATUS, 0, bytes, sizeof(bytes), NULL, 0);
}

static int service(aa_ipc *ipc, aa_peer *peer, aa_dispatch dispatch, void *ctx)
{
    aa_header header;
    uint8_t payload[AA_REQUEST_SIZE];
    if (aa_read(peer->fd, &header, payload, sizeof(payload)))
    {
        if (errno == EPROTONOSUPPORT)
        {
            aa_write(peer->fd, AA_ACK, -EPROTONOSUPPORT, NULL, 0, NULL, 0);
            return -1;
        }
        return errno == EAGAIN || errno == EINTR ? 0 : -1;
    }
    if (peer->subscribed || header.result)
        return -1;
    if (header.type == AA_COMMAND && header.size == AA_REQUEST_SIZE)
    {
        aa_request request;
        aa_decode_request(&request, payload);
        int result = command(ipc, peer, &request, dispatch, ctx);
        return aa_write(peer->fd, AA_ACK, result, NULL, 0, NULL, 0);
    }
    if (header.type != AA_SUBSCRIBE || header.size != 1 || payload[0] > 1 || ipc->input == peer)
        return -1;
    if (payload[0])
    {
        if (ipc->primary || ipc->input || ipc->release)
            return aa_write(peer->fd, AA_ACK, -EBUSY, NULL, 0, NULL, 0);
        if (getrandom(&peer->hmi, sizeof(peer->hmi), GRND_NONBLOCK) != sizeof(peer->hmi) || !peer->hmi)
            return -1;
    }
    if (aa_write(peer->fd, AA_ACK, 0, NULL, 0, NULL, 0) || status(peer, ipc))
        return -1;
    peer->subscribed = 1;
    if (payload[0])
    {
        ipc->primary = peer;
        ipc->need_keyframe = ipc->state.phase == AA_PROJECTING;
        ipc->retry_ms = 0;
    }
    return 0;
}

void aa_ipc_publish(aa_ipc *ipc, const aa_state *state)
{
    if (!ipc || !state)
        return;
    bool session = ipc->state.generation != state->generation;
    bool boundary = session || ipc->state.stream_generation != state->stream_generation ||
                    (ipc->state.phase == AA_PROJECTING) != (state->phase == AA_PROJECTING);
    bool focus = ipc->state.focused != state->focused;
    if (boundary)
    {
        ipc->frame = (aa_fragment){ 0 };
        ipc->need_keyframe = false;
    }
    if (session)
        ipc->release = false;
    if (boundary || (focus && !state->focused))
    {
        if (ipc->input && !session)
            ipc->release = true;
        ipc->input = NULL;
    }
    if (focus && state->focused && ipc->primary && state->phase == AA_PROJECTING)
    {
        ipc->need_keyframe = true;
        ipc->retry_ms = 0;
    }
    ipc->state = *state;
    ipc->state.hmi = 0;
    uint8_t snapshot[AA_STATE_SIZE];
    aa_encode_state(snapshot, &ipc->state);
    bool changed = memcmp(ipc->snapshot, snapshot, sizeof(snapshot)) != 0;
    if (changed)
        memcpy(ipc->snapshot, snapshot, sizeof(snapshot));
    if (ipc->frame.total)
        flush_video(ipc, ipc->pending);
    for (int index = 0; index < AA_PEERS; ++index)
    {
        aa_peer *peer = &ipc->peers[index];
        if (!peer->subscribed)
            continue;
        if (changed || peer->pending_status)
        {
            peer->pending_status = status(peer, ipc) != 0;
            if (peer->pending_status && (boundary || focus || (errno != EAGAIN && errno != EINTR)))
                drop(ipc, peer);
        }
    }
}

static void recover(aa_ipc *ipc, aa_dispatch dispatch, void *ctx)
{
    aa_request request = { .generation = ipc->state.generation, .stream_generation = ipc->state.stream_generation };
    if (ipc->release)
    {
        request.command = AA_RELEASE;
        ipc->release = dispatch && dispatch(ctx, &request) == -EAGAIN;
    }
    if (!ipc->need_keyframe || !dispatch || !ipc->state.focused)
        return;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t ms = (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    if (ms < ipc->retry_ms)
        return;
    request.command = AA_KEYFRAME;
    ipc->need_keyframe = dispatch(ctx, &request) == -EAGAIN;
    ipc->retry_ms = ms + 250;
}

void aa_ipc_step(aa_ipc *ipc, const aa_state *state, aa_dispatch dispatch, void *ctx)
{
    if (!ipc || !state)
        return;
    for (int index = 0; index < AA_PEERS; ++index)
    {
        aa_peer *peer = &ipc->peers[index];
        if (peer->subscribed && service(ipc, peer, dispatch, ctx))
            drop(ipc, peer);
    }
    aa_ipc_publish(ipc, state);
    aa_peer *input = ipc->input;
    if (input && service(ipc, input, dispatch, ctx))
        drop(ipc, input);
    recover(ipc, dispatch, ctx);
    accept_peers(ipc);
    for (int index = 0; index < AA_PEERS; ++index)
    {
        aa_peer *peer = &ipc->peers[index];
        if (peer != input && peer->fd >= 0 && !peer->subscribed && service(ipc, peer, dispatch, ctx))
            drop(ipc, peer);
    }
    recover(ipc, dispatch, ctx);
}

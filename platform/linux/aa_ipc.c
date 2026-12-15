#define _GNU_SOURCE
#include "aa_ipc.h"
#include "aa_wire.h"
#include <stdlib.h>

enum
{
    AA_PEERS = 8
};

typedef struct
{
    int fd, subscribed, pending_status;
} aa_peer;

struct aa_ipc
{
    int listener, release;
    struct sockaddr_un address;
    struct stat bound;
    aa_peer peers[AA_PEERS], *primary;
    aa_state state;
    aa_fragment frame;
    unsigned char pending[AA_VIDEO_MAX];
};

static void drop(aa_ipc *ipc, aa_peer *peer)
{
    if (peer == ipc->primary)
    {
        ipc->primary = NULL;
        ipc->frame.total = 0;
        ipc->release = 1;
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
        if (aa_write(ipc->primary->fd, AA_VIDEO, 0, frame, sizeof(*frame), data + frame->offset, length))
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

int aa_ipc_video(aa_ipc *ipc, uint64_t generation, const void *bytes, size_t length, uint64_t timestamp_us)
{
    if (!ipc || !generation || !bytes || !length)
        return aa_fail(EINVAL);
    if (length > AA_VIDEO_MAX)
        return aa_fail(EMSGSIZE);
    if (generation != ipc->state.generation)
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
    ipc->frame = (aa_fragment){ generation, timestamp_us, ipc->frame.sequence + 1, length, 0 };
    return flush_video(ipc, bytes);
}

static int command(const aa_state *state, const aa_request *request, aa_dispatch dispatch, void *ctx)
{
    if (request->command < AA_CONNECT || request->command > AA_RELEASE)
        return -EINVAL;
    if (request->generation != state->generation ||
        (request->command == AA_CONFIRM && (!request->pairing || request->pairing != state->pairing)))
        return -ESTALE;
    return dispatch ? dispatch(ctx, request) : -ENOSYS;
}

static int status(aa_peer *peer, const aa_state *state)
{
    return aa_write(peer->fd, AA_STATUS, 0, state, AA_STATE_SIZE, NULL, 0);
}

static int service(aa_ipc *ipc, aa_peer *peer, aa_dispatch dispatch, void *ctx)
{
    aa_header header;
    union
    {
        aa_request request;
        unsigned char video;
    } payload = { 0 };
    if (aa_read(peer->fd, &header, &payload, AA_REQUEST_SIZE))
        return errno == EAGAIN || errno == EINTR ? 0 : -1;
    if (peer->subscribed || header.result)
        return -1;
    if (header.type == AA_COMMAND && header.size == AA_REQUEST_SIZE)
    {
        int result = command(&ipc->state, &payload.request, dispatch, ctx);
        return aa_write(peer->fd, AA_ACK, result, NULL, 0, NULL, 0);
    }
    if (header.type != AA_SUBSCRIBE || header.size != 1 || payload.video > 1)
        return -1;
    if (payload.video && ipc->primary)
        return aa_write(peer->fd, AA_ACK, -EBUSY, NULL, 0, NULL, 0);
    if (aa_write(peer->fd, AA_ACK, 0, NULL, 0, NULL, 0) || status(peer, &ipc->state))
        return -1;
    peer->subscribed = 1;
    if (payload.video)
    {
        ipc->primary = peer;
        if (dispatch && ipc->state.generation)
            dispatch(ctx, &(aa_request){ .generation = ipc->state.generation, .command = AA_KEYFRAME });
    }
    return 0;
}

void aa_ipc_step(aa_ipc *ipc, const aa_state *state, aa_dispatch dispatch, void *ctx)
{
    if (!ipc || !state)
        return;
    int changed = memcmp(&ipc->state, state, AA_STATE_SIZE);
    if (ipc->state.generation != state->generation)
        ipc->frame.total = 0;
    if (ipc->frame.total)
        flush_video(ipc, ipc->pending);
    for (int index = 0; index < AA_PEERS; ++index)
    {
        aa_peer *peer = &ipc->peers[index];
        if (!peer->subscribed)
            continue;
        if (service(ipc, peer, dispatch, ctx))
        {
            drop(ipc, peer);
            continue;
        }
        if (changed || peer->pending_status)
        {
            peer->pending_status = status(peer, state) != 0;
            if (peer->pending_status && (state->generation != ipc->state.generation ||
                                         (errno != EAGAIN && errno != EINTR)))
                drop(ipc, peer);
        }
    }
    if (ipc->release && dispatch)
        dispatch(ctx, &(aa_request){ .generation = ipc->state.generation, .command = AA_RELEASE });
    ipc->release = 0;
    ipc->state = *state;
    accept_peers(ipc);
    for (int index = 0; index < AA_PEERS; ++index)
    {
        aa_peer *peer = &ipc->peers[index];
        if (peer->fd >= 0 && !peer->subscribed && service(ipc, peer, dispatch, ctx))
            drop(ipc, peer);
    }
}

#define _GNU_SOURCE
#include "aa_wire.h"
#include <poll.h>
#include <stdlib.h>
#include <time.h>

struct aa_client
{
    int fd, subscribed;
    uint64_t generation, stream_generation;
    aa_fragment frame;
    unsigned char *buffer;
};

aa_client *aa_client_open(const char *path)
{
    struct sockaddr_un address = { 0 };
    struct stat node;
    if (aa_address(&address, path) || lstat(address.sun_path, &node))
        return NULL;
    if (!S_ISSOCK(node.st_mode) || node.st_uid != geteuid() || (node.st_mode & 077))
    {
        errno = EACCES;
        return NULL;
    }
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return NULL;
    if (!connect(fd, (struct sockaddr *)&address, sizeof(address)) && !aa_check_peer(fd))
    {
        aa_client *client = calloc(1, sizeof(*client));
        if (client)
        {
            client->fd = fd;
            return client;
        }
    }
    int saved = errno;
    close(fd);
    errno = saved;
    return NULL;
}

void aa_client_close(aa_client *client)
{
    if (client)
    {
        close(client->fd);
        free(client->buffer);
        free(client);
    }
}

static int64_t milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int receive(int fd, aa_header *header, void *payload, size_t size, int64_t deadline)
{
    struct pollfd wait = { .fd = fd, .events = POLLIN };
    for (;;)
    {
        int64_t remaining = deadline - milliseconds();
        int ready = poll(&wait, 1, deadline < 0 ? -1 : remaining > 0 ? (int)remaining
                                                                     : 0);
        if (!ready)
            return 0;
        if (ready > 0 && !aa_read(fd, header, payload, size))
            return 1;
        if (errno != EINTR && errno != EAGAIN)
            return -1;
        if (deadline >= 0 && milliseconds() >= deadline)
            return 0;
    }
}

static int transact(aa_client *client, uint16_t type, const void *data, size_t length)
{
    if (!client || !data)
        return aa_fail(EINVAL);
    if (client->subscribed)
        return aa_fail(EALREADY);
    if (aa_write(client->fd, type, 0, data, length, NULL, 0))
        return -1;
    aa_header reply;
    int ready = receive(client->fd, &reply, NULL, 0, milliseconds() + 2000);
    if (ready != 1 || reply.type != AA_ACK || reply.result > 0 || reply.result < -4095)
    {
        int error = ready < 0 ? errno : ready ? EPROTO
                                              : ETIMEDOUT;
        shutdown(client->fd, SHUT_RDWR);
        return aa_fail(error);
    }
    return reply.result ? aa_fail(-reply.result) : 0;
}

int aa_client_send(aa_client *client, const aa_request *request)
{
    if (!request)
        return aa_fail(EINVAL);
    uint8_t bytes[AA_REQUEST_SIZE];
    aa_encode_request(bytes, request);
    return transact(client, AA_COMMAND, bytes, sizeof(bytes));
}

int aa_client_subscribe(aa_client *client, int video)
{
    unsigned char enabled = !!video;
    unsigned char *buffer = enabled ? malloc(AA_VIDEO_MAX) : NULL;
    if (enabled && !buffer)
        return -1;
    if (transact(client, AA_SUBSCRIBE, &enabled, sizeof(enabled)))
    {
        free(buffer);
        return -1;
    }
    client->buffer = buffer;
    client->subscribed = 1;
    return 0;
}

static int assemble(aa_client *client, const aa_fragment *part, const void *data, size_t size)
{
    aa_fragment *frame = &client->frame;
    if (!client->buffer || !part->generation || part->generation != client->generation || !part->sequence ||
        !part->stream_generation || part->stream_generation != client->stream_generation ||
        part->total > AA_VIDEO_MAX || part->offset >= part->total || !size || size > part->total - part->offset)
        return aa_fail(EPROTO);
    if (!part->offset)
    {
        if (frame->offset != frame->total || (frame->sequence && frame->sequence + 1 != part->sequence))
            return aa_fail(EPROTO);
        *frame = *part;
    }
    if (frame->sequence != part->sequence || frame->generation != part->generation ||
        frame->stream_generation != part->stream_generation || frame->timestamp != part->timestamp ||
        frame->total != part->total || frame->offset != part->offset)
        return aa_fail(EPROTO);
    memcpy(client->buffer + part->offset, data, size);
    frame->offset += size;
    return frame->offset == frame->total;
}

int aa_client_next(aa_client *client, aa_state *state, void *bytes, size_t capacity, size_t *length,
                   uint64_t *timestamp_us, int timeout_ms)
{
    if (!client || !client->subscribed || !state)
        return aa_fail(EINVAL);
    if (length)
        *length = 0;
    if (timestamp_us)
        *timestamp_us = 0;
    int64_t deadline = timeout_ms < 0 ? -1 : milliseconds() + timeout_ms;
    for (;;)
    {
        aa_header header;
        uint8_t payload[AA_FRAGMENT_SIZE + AA_CHUNK];
        int ready = receive(client->fd, &header, payload, sizeof(payload), deadline);
        if (ready <= 0)
            return ready;
        if (header.result)
            return aa_fail(EPROTO);
        if (header.type == AA_STATUS && header.size == AA_STATE_SIZE)
        {
            if (aa_decode_state(state, payload))
                return aa_fail(EPROTO);
            if (client->generation != state->generation || client->stream_generation != state->stream_generation ||
                state->phase != AA_PROJECTING)
                client->frame = (aa_fragment){ 0 };
            client->generation = state->generation;
            client->stream_generation = state->phase == AA_PROJECTING ? state->stream_generation : 0;
            return AA_STATUS;
        }
        if (header.type != AA_VIDEO || header.size <= AA_FRAGMENT_SIZE)
            return aa_fail(EPROTO);
        aa_fragment part = aa_decode_fragment(payload);
        int complete = assemble(client, &part, payload + AA_FRAGMENT_SIZE, header.size - AA_FRAGMENT_SIZE);
        if (complete < 0)
            return -1;
        if (!complete)
            continue;
        if (length)
            *length = client->frame.total;
        if (!bytes || capacity < client->frame.total)
            return aa_fail(EMSGSIZE);
        memcpy(bytes, client->buffer, client->frame.total);
        state->generation = client->frame.generation;
        state->stream_generation = client->frame.stream_generation;
        if (timestamp_us)
            *timestamp_us = client->frame.timestamp;
        return AA_VIDEO;
    }
}

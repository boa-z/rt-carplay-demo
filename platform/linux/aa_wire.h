#pragma once

#include "androidauto_client.h"
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum
{
    AA_SUBSCRIBE = 3,
    AA_COMMAND,
    AA_ACK,
    AA_HEADER_SIZE = 16,
    AA_FRAGMENT_SIZE = 40,
    AA_STATE_SIZE = 911,
    AA_REQUEST_SIZE = 52,
    AA_CHUNK = 16384
};

typedef struct
{
    uint16_t version, type;
    uint32_t size;
    int32_t result;
} aa_header;

typedef struct
{
    uint64_t generation, stream_generation, timestamp, sequence;
    uint32_t total, offset;
} aa_fragment;

static inline void aa_put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static inline uint16_t aa_get16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

static inline void aa_put32(uint8_t *bytes, uint32_t value)
{
    aa_put16(bytes, (uint16_t)value);
    aa_put16(bytes + 2, (uint16_t)(value >> 16));
}

static inline uint32_t aa_get32(const uint8_t *bytes)
{
    return aa_get16(bytes) | (uint32_t)aa_get16(bytes + 2) << 16;
}

static inline void aa_put64(uint8_t *bytes, uint64_t value)
{
    aa_put32(bytes, (uint32_t)value);
    aa_put32(bytes + 4, (uint32_t)(value >> 32));
}

static inline uint64_t aa_get64(const uint8_t *bytes)
{
    return aa_get32(bytes) | (uint64_t)aa_get32(bytes + 4) << 32;
}

static inline void aa_encode_request(uint8_t bytes[AA_REQUEST_SIZE], const aa_request *request)
{
    aa_put64(bytes, request->generation);
    aa_put64(bytes + 8, request->stream_generation);
    aa_put64(bytes + 16, request->hmi);
    aa_put64(bytes + 24, request->pairing);
    aa_put32(bytes + 32, request->command);
    for (unsigned index = 0; index < 4; ++index)
        aa_put32(bytes + 36 + index * 4, request->args[index]);
}

static inline void aa_decode_request(aa_request *request, const uint8_t bytes[AA_REQUEST_SIZE])
{
    request->generation = aa_get64(bytes);
    request->stream_generation = aa_get64(bytes + 8);
    request->hmi = aa_get64(bytes + 16);
    request->pairing = aa_get64(bytes + 24);
    request->command = aa_get32(bytes + 32);
    for (unsigned index = 0; index < 4; ++index)
        request->args[index] = (int32_t)aa_get32(bytes + 36 + index * 4);
}

static inline void aa_encode_fragment(uint8_t bytes[AA_FRAGMENT_SIZE], const aa_fragment *frame)
{
    aa_put64(bytes, frame->generation);
    aa_put64(bytes + 8, frame->stream_generation);
    aa_put64(bytes + 16, frame->timestamp);
    aa_put64(bytes + 24, frame->sequence);
    aa_put32(bytes + 32, frame->total);
    aa_put32(bytes + 36, frame->offset);
}

static inline aa_fragment aa_decode_fragment(const uint8_t bytes[AA_FRAGMENT_SIZE])
{
    return (aa_fragment){ aa_get64(bytes), aa_get64(bytes + 8), aa_get64(bytes + 16),
                          aa_get64(bytes + 24), aa_get32(bytes + 32), aa_get32(bytes + 36) };
}

#define AA_STATE_FIELDS(U64, U32, TEXT) \
    U64(0, generation)                  \
    U64(8, stream_generation)           \
    U64(16, hmi)                        \
    U64(24, pairing)                    \
    U64(32, messages)                   \
    U64(40, video_bytes)                \
    U64(48, audio_bytes)                \
    U64(56, microphone_bytes)           \
    U64(64, drops)                      \
    U32(72, phase)                      \
    U32(76, policy)                     \
    U32(80, transport)                  \
    U32(84, capabilities)               \
    U32(88, state)                      \
    U32(92, protocol_minor)             \
    U32(96, configured_roles)           \
    U32(100, open_roles)                \
    U32(104, streaming_roles)           \
    U32(108, error)                     \
    U32(112, width)                     \
    U32(116, height)                    \
    U32(120, fps)                       \
    U32(124, contacts)                  \
    U32(128, focused)                   \
    U32(132, volume)                    \
    U32(136, muted)                     \
    U32(140, playing)                   \
    U32(144, duration_ms)               \
    U32(148, elapsed_ms)                \
    U32(152, call)                      \
    U32(156, battery)                   \
    U32(160, signal)                    \
    U32(164, usb_error)                 \
    U32(168, wireless_error)            \
    TEXT(172, device, 96)               \
    TEXT(268, prompt, 160)              \
    TEXT(428, title, 129)               \
    TEXT(557, artist, 129)              \
    TEXT(686, album, 129)               \
    TEXT(815, call_summary, 96)

static inline void aa_encode_state(uint8_t bytes[AA_STATE_SIZE], const aa_state *state)
{
#define PUT64(offset, field) aa_put64(bytes + offset, state->field);
#define PUT32(offset, field) aa_put32(bytes + offset, state->field);
#define PUT_TEXT(offset, field, size)                             \
    _Static_assert(sizeof(state->field) == size, "AA text size"); \
    memset(bytes + offset, 0, size);                              \
    memcpy(bytes + offset, state->field, strnlen(state->field, size - 1));
    AA_STATE_FIELDS(PUT64, PUT32, PUT_TEXT)
#undef PUT64
#undef PUT32
#undef PUT_TEXT
}

static inline int aa_decode_state(aa_state *state, const uint8_t bytes[AA_STATE_SIZE])
{
    aa_state decoded = { .version = AA_CLIENT_VERSION };
#define GET64(offset, field) decoded.field = aa_get64(bytes + offset);
#define GET32(offset, field) decoded.field = aa_get32(bytes + offset);
#define GET_TEXT(offset, field, size) \
    if (bytes[offset + size - 1])     \
        return -1;                    \
    memcpy(decoded.field, bytes + offset, size);
    AA_STATE_FIELDS(GET64, GET32, GET_TEXT)
#undef GET64
#undef GET32
#undef GET_TEXT
    *state = decoded;
    return 0;
}
#undef AA_STATE_FIELDS

static inline int aa_fail(int error)
{
    errno = error;
    return -1;
}

static inline int aa_address(struct sockaddr_un *address, const char *path)
{
    if (!path)
        path = AA_SOCKET_DEFAULT;
    if (*path != '/' || !strrchr(path, '/')[1])
        return aa_fail(EINVAL);
    if (strlen(path) >= sizeof(address->sun_path))
        return aa_fail(ENAMETOOLONG);
    address->sun_family = AF_UNIX;
    strcpy(address->sun_path, path);
    char *slash = strrchr(address->sun_path, '/');
    *slash = 0;
    struct stat parent;
    if (lstat(slash == address->sun_path ? "/" : address->sun_path, &parent))
        return -1;
    *slash = '/';
    if (!S_ISDIR(parent.st_mode) || parent.st_uid != geteuid() || (parent.st_mode & 077))
        return aa_fail(EACCES);
    return 0;
}

static inline int aa_check_peer(int fd)
{
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size))
        return -1;
    return size == sizeof(peer) && peer.uid == geteuid() ? 0 : aa_fail(EACCES);
}

static inline int aa_write(int fd, uint16_t type, int result, const void *payload, size_t size,
                           const void *data, size_t length)
{
    uint8_t header[AA_HEADER_SIZE] = "AAIP";
    aa_put16(header + 4, AA_CLIENT_VERSION);
    aa_put16(header + 6, type);
    aa_put32(header + 8, size + length);
    aa_put32(header + 12, result);
    struct iovec parts[] = { { header, sizeof(header) }, { (void *)payload, size }, { (void *)data, length } };
    struct msghdr message = { .msg_iov = parts, .msg_iovlen = 3 };
    ssize_t sent = sendmsg(fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (sent < 0)
        return -1;
    return (size_t)sent == sizeof(header) + size + length ? 0 : aa_fail(EIO);
}

static inline int aa_read(int fd, aa_header *header, void *payload, size_t capacity)
{
    uint8_t bytes[AA_HEADER_SIZE];
    struct iovec parts[] = { { bytes, sizeof(bytes) }, { payload, capacity } };
    struct msghdr message = { .msg_iov = parts, .msg_iovlen = 2 };
    ssize_t count = recvmsg(fd, &message, MSG_DONTWAIT);
    if (count < 0)
        return -1;
    if (!count)
        return aa_fail(ECONNRESET);
    if ((message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || (size_t)count < sizeof(bytes) || memcmp(bytes, "AAIP", 4))
        return aa_fail(EPROTO);
    header->version = aa_get16(bytes + 4);
    header->type = aa_get16(bytes + 6);
    header->size = aa_get32(bytes + 8);
    header->result = (int32_t)aa_get32(bytes + 12);
    if (header->version != AA_CLIENT_VERSION)
        return aa_fail(EPROTONOSUPPORT);
    if (header->size != (size_t)count - sizeof(bytes))
        return aa_fail(EPROTO);
    return 0;
}

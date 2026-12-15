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
    AA_CHUNK = 16384
};

typedef struct
{
    char magic[4];
    uint16_t version, type;
    uint32_t size;
    int32_t result;
} aa_header;

typedef struct
{
    uint64_t generation, timestamp, sequence;
    uint32_t total, offset;
} aa_fragment;

#define AA_STATE_SIZE   (offsetof(aa_state, call_summary) + sizeof(((aa_state *)0)->call_summary))
#define AA_REQUEST_SIZE (offsetof(aa_request, args) + sizeof(((aa_request *)0)->args))
_Static_assert(sizeof(aa_header) == 16 && sizeof(aa_fragment) == 32, "AA wire header layout");
_Static_assert(AA_STATE_SIZE == 887 && AA_REQUEST_SIZE == 36, "AA wire payload layout");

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
    aa_header header = { "AAIP", AA_CLIENT_VERSION, type, size + length, result };
    struct iovec parts[] = { { &header, sizeof(header) }, { (void *)payload, size }, { (void *)data, length } };
    struct msghdr message = { .msg_iov = parts, .msg_iovlen = 3 };
    ssize_t sent = sendmsg(fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (sent < 0)
        return -1;
    return (size_t)sent == sizeof(header) + size + length ? 0 : aa_fail(EIO);
}

static inline int aa_read(int fd, aa_header *header, void *payload, size_t capacity)
{
    struct iovec parts[] = { { header, sizeof(*header) }, { payload, capacity } };
    struct msghdr message = { .msg_iov = parts, .msg_iovlen = 2 };
    ssize_t count = recvmsg(fd, &message, MSG_DONTWAIT);
    if (count < 0)
        return -1;
    if (!count)
        return aa_fail(ECONNRESET);
    if ((message.msg_flags & MSG_TRUNC) || (size_t)count < sizeof(*header) ||
        memcmp(header->magic, "AAIP", 4) || header->version != AA_CLIENT_VERSION ||
        header->size != (size_t)count - sizeof(*header))
        return aa_fail(EPROTO);
    return 0;
}

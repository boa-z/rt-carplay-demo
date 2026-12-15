#ifndef AA_STATUS_WIRE_H
#define AA_STATUS_WIRE_H

#include "aa_status.h"
#include <endian.h>
#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct
{
    char magic[4];
    uint16_t version, size;
    uint32_t state, error, minor, configured, open, streaming;
    uint64_t messages, video, audio, microphone, acks, errors;
} aa_status_packet;

_Static_assert(sizeof(aa_status_packet) == 80, "AA status v1 layout");

static inline int aa_address(struct sockaddr_un *address, const char *path)
{
    if (!path || path[0] != '/')
    {
        errno = EINVAL;
        return -1;
    }
    if (strlen(path) >= sizeof(address->sun_path))
    {
        errno = ENAMETOOLONG;
        return -1;
    }
    address->sun_family = AF_UNIX;
    strcpy(address->sun_path, path);
    return 0;
}

static inline int aa_check_peer(int fd)
{
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0)
        return -1;
    if (size != sizeof(peer) || peer.uid != geteuid())
    {
        errno = EACCES;
        return -1;
    }
    return 0;
}
#endif

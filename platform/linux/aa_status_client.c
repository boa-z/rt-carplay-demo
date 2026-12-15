#define _GNU_SOURCE
#include "aa_status_wire.h"
#include <poll.h>

static int receive_status(int fd, aa_status_v1 *out)
{
    struct pollfd wait = { .fd = fd, .events = POLLIN };
    int ready = poll(&wait, 1, 1000);
    if (ready <= 0)
    {
        if (!ready)
            errno = ETIMEDOUT;
        return -1;
    }
    aa_status_packet packet;
    ssize_t length = recv(fd, &packet, sizeof(packet), MSG_TRUNC);
    if (length < 0)
        return -1;
    if (length != sizeof(packet) || memcmp(packet.magic, "AAST", 4) ||
        be16toh(packet.version) != AA_STATUS_VERSION || be16toh(packet.size) != sizeof(packet))
    {
        errno = EPROTO;
        return -1;
    }
    *out = (aa_status_v1){
        .state = be32toh(packet.state),
        .error = (int32_t)be32toh(packet.error),
        .protocol_minor = be32toh(packet.minor),
        .configured_roles = be32toh(packet.configured),
        .open_roles = be32toh(packet.open),
        .streaming_roles = be32toh(packet.streaming),
        .messages = be64toh(packet.messages),
        .video_bytes = be64toh(packet.video),
        .audio_bytes = be64toh(packet.audio),
        .microphone_bytes = be64toh(packet.microphone),
        .acks = be64toh(packet.acks),
        .errors = be64toh(packet.errors)
    };
    return 0;
}

int aa_status_read_v1(const char *socket_path, aa_status_v1 *out)
{
    struct sockaddr_un address = { 0 };
    if (!out)
    {
        errno = EINVAL;
        return -1;
    }
    if (aa_address(&address, socket_path))
        return -1;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int result = connect(fd, (struct sockaddr *)&address, sizeof(address));
    if (!result)
        result = aa_check_peer(fd);
    if (!result)
        result = receive_status(fd, out);
    int saved = errno;
    close(fd);
    errno = saved;
    return result;
}

#define _GNU_SOURCE
#include "aa_status_server.h"
#include "aa_status_wire.h"

void aa_status_close(aa_status_server *server)
{
    if (server->fd < 0)
        return;
    struct stat current;
    const char *path = server->address.sun_path;
    if (!lstat(path, &current) && S_ISSOCK(current.st_mode) &&
        current.st_ino == server->bound.st_ino && current.st_dev == server->bound.st_dev)
        unlink(path);
    close(server->fd);
    server->fd = -1;
}

int aa_status_open(aa_status_server *server, const char *path)
{
    if (aa_address(&server->address, path))
        return -1;
    char parent[sizeof(server->address.sun_path)];
    strcpy(parent, path);
    *strrchr(parent, '/') = 0;
    struct stat directory;
    if (lstat(parent, &directory))
        return -1;
    if (!S_ISDIR(directory.st_mode) || directory.st_uid != geteuid() || (directory.st_mode & 077))
    {
        errno = EACCES;
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    if (bind(fd, (struct sockaddr *)&server->address, sizeof(server->address)) ||
        lstat(path, &server->bound))
    {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    server->fd = fd;
    if (chmod(path, 0600) || listen(fd, 4))
    {
        int saved = errno;
        aa_status_close(server);
        errno = saved;
        return -1;
    }
    return 0;
}

void aa_status_step(const aa_status_server *server, const rtaa_receiver *receiver)
{
    int client = accept4(server->fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (client < 0)
        return;
    rtaa_snapshot snapshot;
    if (!aa_check_peer(client) && rtaa_receiver_snapshot(receiver, &snapshot) == RTAA_OK)
    {
        const rtaa_statistics *stats = &snapshot.statistics;
        aa_status_packet packet = {
            .magic = "AAST",
            .version = htobe16(AA_STATUS_VERSION),
            .size = htobe16(sizeof(packet)),
            .state = htobe32(snapshot.state),
            .error = htobe32((uint32_t)snapshot.error),
            .minor = htobe32(snapshot.protocol_minor),
            .configured = htobe32(snapshot.configured_roles),
            .open = htobe32(snapshot.open_roles),
            .streaming = htobe32(snapshot.streaming_roles),
            .messages = htobe64(stats->messages),
            .video = htobe64(stats->video_bytes),
            .audio = htobe64(stats->audio_bytes),
            .microphone = htobe64(stats->microphone_bytes),
            .acks = htobe64(stats->acks),
            .errors = htobe64(stats->errors)
        };
        send(client, &packet, sizeof(packet), MSG_NOSIGNAL);
    }
    close(client);
}

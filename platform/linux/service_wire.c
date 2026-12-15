#define _GNU_SOURCE
#define CARPLAY_WIRE_ONLY
#include "service_ipc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

bool demo_socket_address(struct sockaddr_un *address, const char *directory, const char *name)
{
    *address = (struct sockaddr_un){ .sun_family = AF_UNIX };
    int size = snprintf(address->sun_path, sizeof(address->sun_path), "%s/%s", directory, name);
    if (directory[0] == '/' && size > 0 && (size_t)size < sizeof(address->sun_path))
        return true;
    errno = directory[0] == '/' ? ENAMETOOLONG : EINVAL;
    return false;
}

int demo_socket_connect(const char *directory, const char *name, int type)
{
    struct sockaddr_un address;
    if (!demo_socket_address(&address, directory, name))
        return -1;
    struct stat properties;
    if (lstat(directory, &properties) < 0)
        return -1;
    if (!S_ISDIR(properties.st_mode) || properties.st_uid != geteuid() || (properties.st_mode & 077))
    {
        errno = EACCES;
        return -1;
    }
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return fd;
    struct ucred peer;
    socklen_t length = sizeof(peer);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0 &&
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0)
    {
        if (peer.uid == geteuid())
            return fd;
        errno = EACCES;
    }
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

bool demo_parse_number(const char *token, uint64_t *value)
{
    if (!token || !*token || strspn(token, "0123456789") != strlen(token))
        return false;
    errno = 0;
    *value = strtoull(token, NULL, 10);
    return errno == 0;
}

bool demo_status_decode(char *message, demo_service_status_t *status)
{
    char *fields = message;
    char *line = strsep(&fields, "\n");
    if (strncmp(line, "STATE 1 ", 8))
        return false;
    line += 8;
    uint64_t values[14];
    for (unsigned index = 0; index < 14; ++index)
    {
        char *token = strsep(&line, " ");
        if (index == 6 && token && !strcmp(token, "-1"))
            values[index] = UINT64_MAX;
        else if (!demo_parse_number(token, &values[index]) ||
                 ((index < 3 || index > 5) && values[index] > UINT32_MAX) ||
                 (index == 6 && values[index] > 999999))
            return false;
    }
    if (line || values[7] > UINT16_MAX || values[8] > UINT16_MAX)
        return false;
    demo_service_status_t decoded = {
        .flags = values[0], .owner = values[1], .stream = values[2], .session = values[3],
        .host_ui = values[4], .pairing = values[5], .passkey = values[6] == UINT64_MAX ? -1 : (int)values[6],
        .width = values[7], .height = values[8], .fps = values[9], .battery = values[10],
        .charging = values[11], .signal = values[12], .call = values[13],
    };
    char *destinations[] = { decoded.title, decoded.artist, decoded.carrier, decoded.road,
                             decoded.destination, decoded.distance };
    size_t capacities[] = { sizeof(decoded.title), sizeof(decoded.artist), sizeof(decoded.carrier),
                            sizeof(decoded.road), sizeof(decoded.destination), sizeof(decoded.distance) };
    for (size_t index = 0; index < sizeof(destinations) / sizeof(destinations[0]); ++index)
    {
        char *field = strsep(&fields, "\n");
        if (!field || strlen(field) >= capacities[index])
            return false;
        for (const unsigned char *byte = (unsigned char *)field; *byte; ++byte)
            if (*byte < 32 || *byte == 127)
                return false;
        strcpy(destinations[index], field);
    }
    if (fields)
        return false;
    *status = decoded;
    return true;
}

bool demo_video_contains_idr(const uint8_t *bytes, size_t size)
{
    size_t zeros = 0;
    for (size_t index = 0; index + 1 < size; ++index)
    {
        if (bytes[index] == 1 && zeros >= 2 && (bytes[index + 1] & 31) == 5)
            return true;
        zeros = bytes[index] == 0 ? zeros + 1 : 0;
    }
    return false;
}

static uint64_t read_number(const uint8_t *bytes, size_t width)
{
    uint64_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value = (value << 8) | bytes[index];
    return value;
}

static void write_number(uint8_t *bytes, size_t width, uint64_t value)
{
    while (width)
    {
        bytes[--width] = (uint8_t)value;
        value >>= 8;
    }
}

void demo_video_encode_header(uint8_t *bytes, const demo_video_header_t *header)
{
    memcpy(bytes, "CPV1", 4);
    write_number(bytes + 4, 4, header->configuration ? 1 : 2);
    write_number(bytes + 8, 4, header->size);
    write_number(bytes + 12, 4, header->stream);
    write_number(bytes + 16, 8, header->session);
    write_number(bytes + 24, 8, header->sender_ns);
    write_number(bytes + 32, 8, header->arrival_us);
}

bool demo_video_decode_header(const uint8_t *bytes, demo_video_header_t *header)
{
    uint64_t type = read_number(bytes + 4, 4);
    uint64_t size = read_number(bytes + 8, 4);
    if (memcmp(bytes, "CPV1", 4) || (type != 1 && type != 2) || !size || size > DEMO_VIDEO_MAX)
        return false;
    *header = (demo_video_header_t){ .configuration = type == 1, .size = (uint32_t)size, .stream = (uint32_t)read_number(bytes + 12, 4), .session = read_number(bytes + 16, 8), .sender_ns = read_number(bytes + 24, 8), .arrival_us = read_number(bytes + 32, 8) };
    return true;
}

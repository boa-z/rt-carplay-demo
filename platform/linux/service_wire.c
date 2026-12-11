#define _GNU_SOURCE
#include "service_ipc.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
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
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0)
        return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

bool demo_status_decode(char *message, demo_service_status_t *status)
{
    int end = 0;
    unsigned version;
    demo_service_status_t decoded = { 0 };
    if (sscanf(message, "STATE %u %u %u %u %" SCNu64 " %" SCNu64 " %" SCNu64
               " %d %u %u %u %u %u %u %u%n", &version, &decoded.flags, &decoded.owner,
               &decoded.stream, &decoded.session, &decoded.host_ui, &decoded.pairing,
               &decoded.passkey, &decoded.width, &decoded.height, &decoded.fps,
               &decoded.battery, &decoded.charging, &decoded.signal, &decoded.call, &end) != 15 ||
        version != 1 || message[end] != '\n')
        return false;
    char *fields = message + end + 1;
    char *destinations[] = { decoded.title, decoded.artist, decoded.carrier, decoded.road,
                             decoded.destination, decoded.distance };
    size_t capacities[] = { sizeof(decoded.title), sizeof(decoded.artist), sizeof(decoded.carrier),
                            sizeof(decoded.road), sizeof(decoded.destination), sizeof(decoded.distance) };
    for (size_t index = 0; index < sizeof(destinations) / sizeof(destinations[0]); ++index)
    {
        char *field = strsep(&fields, "\n");
        if (!field || strlen(field) >= capacities[index])
            return false;
        strcpy(destinations[index], field);
    }
    if (fields)
        return false;
    *status = decoded;
    return true;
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
    *header = (demo_video_header_t){ .configuration = type == 1, .size = (uint32_t)size,
        .stream = (uint32_t)read_number(bytes + 12, 4), .session = read_number(bytes + 16, 8),
        .sender_ns = read_number(bytes + 24, 8), .arrival_us = read_number(bytes + 32, 8) };
    return true;
}

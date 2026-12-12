#define _GNU_SOURCE
#include "service_ipc.h"

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int listen_socket(const char *directory, const char *name, int type, bool *bound)
{
    struct sockaddr_un address;
    struct stat properties;
    if (!demo_socket_address(&address, directory, name))
        return -1;
    if (lstat(address.sun_path, &properties) == 0)
    {
        if (!S_ISSOCK(properties.st_mode) || properties.st_uid != geteuid())
        {
            errno = EEXIST;
            return -1;
        }
        if (unlink(address.sun_path) < 0)
            return -1;
    }
    else if (errno != ENOENT)
        return -1;
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    *bound = bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0;
    if (*bound && listen(fd, DEMO_SERVICE_CLIENTS) == 0)
        return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

int demo_ipc_open(demo_service_ipc_t *ipc, const char *directory)
{
    *ipc = (demo_service_ipc_t){ .control = -1, .video = -1, .viewer = -1, .ui = -1, .touch = -1 };
    for (size_t index = 0; index < DEMO_SERVICE_CLIENTS; ++index)
        ipc->clients[index].fd = -1;
    ipc->control = listen_socket(directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET, &ipc->control_bound);
    if (ipc->control >= 0)
        ipc->video = listen_socket(directory, DEMO_VIDEO_SOCKET, SOCK_STREAM, &ipc->video_bound);
    if (ipc->video >= 0)
        return RTCP_OK;
    int error = errno;
    demo_ipc_close(ipc, directory);
    fprintf(stderr, "carplay: bind IPC sockets: %s\n", strerror(error));
    return RTCP_EIO;
}

static void drop_viewer(demo_service_ipc_t *ipc)
{
    if (ipc->viewer >= 0)
        close(ipc->viewer);
    ipc->viewer = -1;
    ipc->first = ipc->count = 0;
    ipc->need_keyframe = false;
    ipc->awaiting_idr = true;
}

void demo_ipc_reset_video(demo_service_ipc_t *ipc)
{
    ipc->configuration_size = 0;
    ipc->awaiting_idr = true;
}

static void release_touch(demo_service_ipc_t *ipc)
{
    if (ipc->touch >= 0 && ipc->receiver)
        rtcp_receiver_send_touch(ipc->receiver, (const rtcp_touch_contact_t[RTCP_TOUCH_CONTACTS]){ 0 });
    ipc->touch = -1;
}

static void drop_client(demo_service_ipc_t *ipc, demo_control_client_t *client)
{
    if (ipc->touch == client->fd)
        release_touch(ipc);
    if (ipc->ui == client->fd)
    {
        ipc->ui = -1;
#ifdef CARPLAY_BLUEZ
        demo_wireless_set_pairing_client(false);
#endif
    }
    close(client->fd);
    *client = (demo_control_client_t){ .fd = -1 };
}

static void release_disconnected_ui(demo_service_ipc_t *ipc)
{
    struct pollfd owner = { .fd = ipc->ui };
    if (poll(&owner, 1, 0) <= 0 || !(owner.revents & (POLLHUP | POLLERR)))
        return;
    for (size_t index = 0; index < DEMO_SERVICE_CLIENTS; ++index)
    {
        if (ipc->clients[index].fd == owner.fd)
        {
            drop_client(ipc, &ipc->clients[index]);
            return;
        }
    }
}

void demo_ipc_close(demo_service_ipc_t *ipc, const char *directory)
{
    for (size_t index = 0; index < DEMO_SERVICE_CLIENTS; ++index)
        if (ipc->clients[index].fd >= 0)
            drop_client(ipc, &ipc->clients[index]);
    drop_viewer(ipc);
    for (size_t index = 0; index < DEMO_VIDEO_QUEUE; ++index)
        free(ipc->packets[index].data);
    if (ipc->control >= 0)
        close(ipc->control);
    if (ipc->video >= 0)
        close(ipc->video);
    struct sockaddr_un address;
    if (ipc->control_bound && demo_socket_address(&address, directory, DEMO_CONTROL_SOCKET))
        unlink(address.sun_path);
    if (ipc->video_bound && demo_socket_address(&address, directory, DEMO_VIDEO_SOCKET))
        unlink(address.sun_path);
}

static void append_field(char **output, const char *field)
{
    *(*output)++ = '\n';
    while (*field)
    {
        unsigned char value = (unsigned char)*field++;
        *(*output)++ = value < 32 || value == 127 ? ' ' : (char)value;
    }
}

void demo_ipc_publish(demo_service_ipc_t *ipc, const demo_service_status_t *status)
{
    char message[DEMO_CONTROL_MAX];
    int size = snprintf(message, sizeof(message), "STATE 1 %u %u %u %" PRIu64 " %" PRIu64 " %" PRIu64 " %d %u %u %u %u %u %u %u", status->flags, status->owner, status->stream,
                        status->session, status->host_ui, status->pairing, status->passkey,
                        status->width, status->height, status->fps, status->battery, status->charging,
                        status->signal, status->call);
    char *output = message + size;
    append_field(&output, status->title);
    append_field(&output, status->artist);
    append_field(&output, status->carrier);
    append_field(&output, status->road);
    append_field(&output, status->destination);
    append_field(&output, status->distance);
    *output = '\0';
    ipc->status = *status;
    if (!strcmp(ipc->snapshot, message))
        return;
    strcpy(ipc->snapshot, message);
    for (size_t index = 0; index < DEMO_SERVICE_CLIENTS; ++index)
        ipc->clients[index].status_pending |= ipc->clients[index].watching;
}

bool demo_ipc_host_ui(void *context)
{
    demo_service_ipc_t *ipc = context;
    if (ipc->ui < 0)
        return false;
    ++ipc->status.host_ui;
    return true;
}

static bool parse_value(const char *token, uint64_t *value)
{
    if (!*token || strspn(token, "0123456789") != strlen(token))
        return false;
    errno = 0;
    *value = strtoull(token, NULL, 10);
    return errno == 0;
}

static int touch(demo_service_ipc_t *ipc, int fd, unsigned limit, const uint64_t *args)
{
    if (!ipc->receiver || args[0] != ipc->status.session || !(ipc->status.flags & DEMO_INPUT))
        return RTCP_ESTATE;
    if ((ipc->ui >= 0 && ipc->ui != fd) || (ipc->touch >= 0 && ipc->touch != fd))
        return RTCP_ESTATE;
    rtcp_touch_contact_t contacts[RTCP_TOUCH_CONTACTS];
    bool active = false;
    for (size_t index = 0; index < RTCP_TOUCH_CONTACTS; ++index)
    {
        const uint64_t *values = args + 1 + 3 * index;
        if (values[0] >= ipc->status.width || values[1] >= ipc->status.height || values[2] > 1 ||
            (values[2] && index >= limit))
            return RTCP_EINVAL;
        contacts[index] = (rtcp_touch_contact_t){ .x = (uint16_t)values[0], .y = (uint16_t)values[1], .down = values[2] != 0 };
        active |= contacts[index].down;
    }
    if (!rtcp_receiver_send_touch(ipc->receiver, contacts))
        return RTCP_EIO;
    ipc->touch = active ? fd : -1;
    return RTCP_OK;
}

static int execute(demo_service_ipc_t *ipc, demo_options_t *options, int fd, char *message)
{
    char *verb = strsep(&message, " ");
    uint64_t args[7];
    size_t count = 0;
    while (message)
    {
        if (count == sizeof(args) / sizeof(args[0]) || !parse_value(strsep(&message, " "), &args[count]))
            return RTCP_EINVAL;
        ++count;
    }
    if (!strcmp(verb, "UI") && count == 1 && args[0] <= 1)
    {
        if (ipc->ui >= 0 && ipc->ui != fd)
        {
            release_disconnected_ui(ipc);
            if (ipc->ui >= 0)
                return RTCP_ESTATE;
        }
        if (ipc->touch != fd)
            release_touch(ipc);
        ipc->ui = args[0] ? fd : -1;
        if (ipc->ui < 0)
            release_touch(ipc);
#ifdef CARPLAY_BLUEZ
        demo_wireless_set_pairing_client(ipc->ui >= 0);
#endif
        return RTCP_OK;
    }
    if (!strcmp(verb, "DISPLAY") && count == 4 && args[0] && args[1] && args[0] <= UINT16_MAX &&
        args[1] <= UINT16_MAX && (args[2] == 30 || args[2] == 60) && args[3] <= RTCP_TOUCH_CONTACTS)
    {
        if (ipc->ui >= 0 && ipc->ui != fd)
            return RTCP_ESTATE;
        if (options->width != args[0] || options->height != args[1] || options->fps != args[2] ||
            options->touch_limit != args[3])
            release_touch(ipc);
        options->width = (uint16_t)args[0];
        options->height = (uint16_t)args[1];
        options->fps = (uint8_t)args[2];
        options->touch_limit = (uint8_t)args[3];
        return RTCP_OK;
    }
    if (!strcmp(verb, "TOUCH") && count == 1 + 3 * RTCP_TOUCH_CONTACTS)
        return touch(ipc, fd, options->touch_limit, args);
    if (!strcmp(verb, "PROJECTION") && count == 2 && args[1] <= 1)
        return ipc->receiver && args[0] == ipc->status.session ? rtcp_receiver_set_projection_enabled(ipc->receiver, args[1] != 0) : RTCP_ESTATE;
    if (!strcmp(verb, "APPEARANCE") && count == 4 && args[1] <= RTCP_APPEARANCE_DARK && args[2] <= 1 && args[3] <= 1)
        return ipc->receiver && args[0] == ipc->status.session ? rtcp_receiver_set_appearance(ipc->receiver, (rtcp_appearance_setting_t)args[1], args[2] != 0, args[3] != 0) : RTCP_ESTATE;
    if (!strcmp(verb, "KEYFRAME") && count == 1)
        return ipc->receiver && args[0] == ipc->status.session && rtcp_receiver_request_screen_keyframe(ipc->receiver) ? RTCP_OK : RTCP_ESTATE;
    if (!strcmp(verb, "PAIR") && count == 0)
    {
#ifdef CARPLAY_BLUEZ
        if (options->wireless && ipc->ui == fd)
        {
            demo_wireless_discoverable();
            return RTCP_OK;
        }
#endif
        return RTCP_ESTATE;
    }
    if (!strcmp(verb, "CONFIRM") && count == 2 && args[1] <= 1)
    {
#ifdef CARPLAY_BLUEZ
        if (options->wireless && ipc->ui == fd && args[0] && args[0] == demo_wireless_pairing_id())
        {
            demo_wireless_confirm(args[1] != 0);
            return RTCP_OK;
        }
#endif
        return RTCP_ESTATE;
    }
    if (!strcmp(verb, "VOLUME") && count == 1 && args[0] <= 100)
    {
#ifdef CARPLAY_ALSA
        if (options->playback && !options->headless)
        {
            demo_audio_set_local_volume((unsigned)args[0]);
            return RTCP_OK;
        }
#endif
        return RTCP_ENOTSUP;
    }
    if (!strcmp(verb, "MUTE") && count == 1 && args[0] <= 1)
    {
#ifdef CARPLAY_ALSA
        if (options->capture && !options->headless)
        {
            demo_audio_set_mic_muted(args[0] != 0);
            return RTCP_OK;
        }
#endif
        return RTCP_ENOTSUP;
    }
    return RTCP_EINVAL;
}

static bool send_control(int fd, const char *reply)
{
    size_t length = strlen(reply);
    return send(fd, reply, length, MSG_NOSIGNAL) == (ssize_t)length;
}

static void control_step(demo_service_ipc_t *ipc, demo_options_t *options, demo_control_client_t *client)
{
    if (client->fd < 0)
        return;
    char message[256];
    ssize_t size = recv(client->fd, message, sizeof(message) - 1, MSG_TRUNC);
    if (size > 0 && size < (ssize_t)sizeof(message) && !memchr(message, '\0', (size_t)size))
    {
        message[size] = '\0';
        if (!strcmp(message, "STATUS"))
        {
            if (!send_control(client->fd, ipc->snapshot))
                drop_client(ipc, client);
            return;
        }
        char reply[32];
        int result;
        if (!strcmp(message, "WATCH") || !strcmp(message, "UNWATCH"))
        {
            client->watching = message[0] == 'W';
            client->status_pending = client->watching;
            result = RTCP_OK;
        }
        else
            result = execute(ipc, options, client->fd, message);
        snprintf(reply, sizeof(reply), "%s %d", result == RTCP_OK ? "OK" : "ERR", result);
        if (!send_control(client->fd, reply))
            drop_client(ipc, client);
        return;
    }
    if (size >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
    {
        drop_client(ipc, client);
        return;
    }
    if (client->status_pending)
    {
        if (send_control(client->fd, ipc->snapshot))
            client->status_pending = false;
        else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            drop_client(ipc, client);
    }
}

static int accept_client(int socket)
{
    int fd = accept4(socket, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0)
        return -1;
    struct ucred credentials;
    socklen_t size = sizeof(credentials);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) == 0 && credentials.uid == geteuid())
        return fd;
    close(fd);
    return -1;
}

static void video_step(demo_service_ipc_t *ipc)
{
    if (ipc->viewer >= 0)
    {
        char unexpected;
        if (recv(ipc->viewer, &unexpected, 1, MSG_PEEK) >= 0 || (errno != EAGAIN && errno != EINTR))
            drop_viewer(ipc);
    }
    if (ipc->viewer < 0)
    {
        ipc->viewer = accept_client(ipc->video);
        ipc->need_keyframe = ipc->viewer >= 0;
    }
    while (ipc->count)
    {
        demo_video_packet_t *packet = &ipc->packets[ipc->first];
        ssize_t size = send(ipc->viewer, packet->data + packet->offset, packet->size - packet->offset, MSG_NOSIGNAL);
        if (size < 0)
        {
            if (errno != EAGAIN && errno != EINTR)
                drop_viewer(ipc);
            break;
        }
        packet->offset += (size_t)size;
        if (packet->offset < packet->size)
            break;
        ipc->first = (ipc->first + 1) % DEMO_VIDEO_QUEUE;
        --ipc->count;
    }
    if (ipc->need_keyframe && ipc->receiver && rtcp_receiver_request_screen_keyframe(ipc->receiver))
        ipc->need_keyframe = false;
}

void demo_ipc_step(demo_service_ipc_t *ipc, demo_options_t *options, rtcp_receiver_t *receiver)
{
    if (ipc->receiver != receiver)
        ipc->touch = -1;
    ipc->receiver = receiver;
    for (size_t index = 0; index < DEMO_SERVICE_CLIENTS; ++index)
    {
        demo_control_client_t *client = &ipc->clients[index];
        if (client->fd < 0)
            client->fd = accept_client(ipc->control);
        control_step(ipc, options, client);
    }
    video_step(ipc);
}

static bool queue_video(demo_service_ipc_t *ipc, const demo_video_header_t *header, const uint8_t *bytes)
{
    if (ipc->count == DEMO_VIDEO_QUEUE)
        return false;
    unsigned index = (ipc->first + ipc->count) % DEMO_VIDEO_QUEUE;
    demo_video_packet_t *packet = &ipc->packets[index];
    size_t size = DEMO_VIDEO_HEADER + header->size;
    if (size > packet->capacity)
    {
        uint8_t *data = realloc(packet->data, size);
        if (!data)
            return false;
        packet->data = data;
        packet->capacity = size;
    }
    packet->size = size;
    packet->offset = 0;
    demo_video_encode_header(packet->data, header);
    memcpy(packet->data + DEMO_VIDEO_HEADER, bytes, header->size);
    ++ipc->count;
    return true;
}

static bool contains_idr(const uint8_t *bytes, size_t size)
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

int demo_ipc_video(rtcp_video_message_type_t type, uint8_t *bytes, size_t size, size_t prefix,
                   uint64_t sender_ns, uint64_t arrival_us, void *context)
{
    (void)prefix;
    demo_service_ipc_t *ipc = context;
    if (!size || size > DEMO_VIDEO_MAX)
    {
        if (ipc->viewer >= 0)
            drop_viewer(ipc);
        return RTCP_OK;
    }
    demo_video_header_t header = { .configuration = type == RTCP_VIDEO_CONFIG_H264,
                                   .size = (uint32_t)size,
                                   .session = ipc->status.session,
                                   .stream = rtcp_receiver_get_projection_stream_generation(ipc->receiver),
                                   .sender_ns = sender_ns,
                                   .arrival_us = arrival_us };
    if (header.configuration)
    {
        demo_ipc_reset_video(ipc);
        if (size <= sizeof(ipc->configuration))
        {
            memcpy(ipc->configuration, bytes, size);
            ipc->configuration_size = size;
            ipc->configuration_header = header;
        }
        return RTCP_OK;
    }
    if (ipc->viewer < 0 || !ipc->configuration_size || header.session != ipc->configuration_header.session ||
        header.stream != ipc->configuration_header.stream)
        return RTCP_OK;
    if (ipc->awaiting_idr)
    {
        if (!contains_idr(bytes, size))
            return RTCP_OK;
        if (!queue_video(ipc, &ipc->configuration_header, ipc->configuration))
        {
            drop_viewer(ipc);
            return RTCP_OK;
        }
        ipc->awaiting_idr = false;
    }
    if (!queue_video(ipc, &header, bytes))
        drop_viewer(ipc);
    return RTCP_OK;
}

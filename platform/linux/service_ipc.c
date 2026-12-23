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

_Static_assert(RTCP_TOUCH_CONTACTS == CP_TOUCH_CONTACTS, "CarPlay contact count");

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
        int existing = demo_socket_connect(directory, name, type);
        if (existing >= 0)
        {
            close(existing);
            errno = EADDRINUSE;
            return -1;
        }
        if (errno != ECONNREFUSED || unlink(address.sun_path) < 0)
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
    struct stat properties;
    if (lstat(directory, &properties) || !S_ISDIR(properties.st_mode) || properties.st_uid != geteuid() ||
        (properties.st_mode & 077))
        return RTCP_EIO;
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

static void drop_viewer(demo_service_ipc_t *ipc, const char *reason)
{
    if (ipc->viewer >= 0)
    {
        demo_video_diagnostic(&ipc->disconnect_at, "disconnect", reason, ipc->published_session, ipc->published_stream);
        close(ipc->viewer);
    }
    ipc->viewer = -1;
    ipc->first = ipc->count = 0;
    ipc->need_keyframe = false;
    ipc->keyframe_at = 0;
    ipc->awaiting_idr = true;
}

static void recover_video(demo_service_ipc_t *ipc, const char *reason)
{
    ipc->count = ipc->count && ipc->packets[ipc->first].offset ? 1 : 0;
    ipc->awaiting_idr = true;
    ipc->need_keyframe = ipc->viewer >= 0;
    if (reason)
        demo_video_diagnostic(&ipc->diagnostic_at, "daemon", reason, ipc->status.session, ipc->status.stream);
}

static void release_touch(demo_service_ipc_t *ipc)
{
    if (ipc->touch >= 0 && ipc->receiver)
        rtcp_receiver_send_touch(ipc->receiver, (const rtcp_touch_contact_t[RTCP_TOUCH_CONTACTS]){ 0 });
    ipc->touch = -1;
}

void demo_ipc_reset_video(demo_service_ipc_t *ipc)
{
    release_touch(ipc);
    drop_viewer(ipc, "stream-ended");
    ipc->configuration_size = 0;
}

static void release_ui(demo_service_ipc_t *ipc)
{
    release_touch(ipc);
    drop_viewer(ipc, "hmi-released");
    ipc->ui = -1;
#ifdef CARPLAY_BLUEZ
    demo_wireless_set_pairing_client(false);
#endif
}

static void drop_client(demo_service_ipc_t *ipc, demo_control_client_t *client)
{
    if (ipc->ui == client->fd)
        release_ui(ipc);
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
    drop_viewer(ipc, "shutdown");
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
    if (ipc->published_session != status->session || ipc->published_stream != status->stream ||
        ((ipc->status.flags & DEMO_VIDEO) && !(status->flags & DEMO_VIDEO)))
    {
        release_touch(ipc);
        drop_viewer(ipc, "generation-or-readiness");
        if (ipc->configuration_header.session != status->session || ipc->configuration_header.stream != status->stream ||
            !(status->flags & DEMO_VIDEO))
            ipc->configuration_size = 0;
    }
    if (!(status->flags & DEMO_INPUT))
        release_touch(ipc);
    ipc->published_session = status->session;
    ipc->published_stream = status->stream;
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

static unsigned capabilities(const demo_options_t *options)
{
    unsigned mask = CP_CAP_WATCH | CP_CAP_HMI | CP_CAP_VIDEO | CP_CAP_INPUT | CP_CAP_STREAM_GUARD | CP_CAP_RELEASE;
    (void)options;
#ifdef CARPLAY_BLUEZ
    if (options->wireless)
        mask |= CP_CAP_PAIR;
#endif
#ifdef CARPLAY_ALSA
    if (options->playback && !options->headless)
        mask |= CP_CAP_VOLUME;
    if (options->capture && !options->headless)
        mask |= CP_CAP_MUTE;
#endif
    return mask;
}

static int touch(demo_service_ipc_t *ipc, int fd, unsigned limit, const uint64_t *args)
{
    if (!ipc->receiver || !(ipc->status.flags & DEMO_INPUT))
        return RTCP_ESTATE;
    rtcp_touch_contact_t contacts[RTCP_TOUCH_CONTACTS];
    bool active = false;
    for (size_t index = 0; index < RTCP_TOUCH_CONTACTS; ++index)
    {
        const uint64_t *values = args + 3 * index;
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
    uint64_t args[2 + 3 * RTCP_TOUCH_CONTACTS];
    size_t count = 0;
    while (message)
    {
        if (count == sizeof(args) / sizeof(args[0]) || !demo_parse_number(strsep(&message, " "), &args[count]))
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
        if (!args[0])
        {
            if (ipc->ui != fd)
                return RTCP_ESTATE;
            release_ui(ipc);
            return RTCP_OK;
        }
        ipc->ui = fd;
#ifdef CARPLAY_BLUEZ
        demo_wireless_set_pairing_client(true);
#endif
        return RTCP_OK;
    }
    if (ipc->ui != fd)
        return RTCP_ESTATE;
    if (!strcmp(verb, "DISPLAY") && count == 4 && args[0] && args[1] && args[0] <= UINT16_MAX &&
        args[1] <= UINT16_MAX && (args[2] == 30 || args[2] == 60) && args[3] <= RTCP_TOUCH_CONTACTS)
    {
        if (options->width != args[0] || options->height != args[1] || options->fps != args[2] ||
            options->touch_limit != args[3])
            release_touch(ipc);
        options->width = (uint16_t)args[0];
        options->height = (uint16_t)args[1];
        options->fps = (uint8_t)args[2];
        options->touch_limit = (uint8_t)args[3];
        return RTCP_OK;
    }
    if (!strcmp(verb, "TOUCH") || !strcmp(verb, "PROJECTION") || !strcmp(verb, "APPEARANCE") ||
        !strcmp(verb, "KEYFRAME") || !strcmp(verb, "RELEASE"))
    {
        size_t expected = 2;
        if (!strcmp(verb, "TOUCH"))
            expected += 3 * RTCP_TOUCH_CONTACTS;
        else if (!strcmp(verb, "PROJECTION"))
            expected += 1;
        else if (!strcmp(verb, "APPEARANCE"))
            expected += 3;
        if (count != expected)
            return RTCP_EINVAL;
        if (args[0] != ipc->status.session || args[1] != ipc->status.stream)
            return RTCP_ESTATE;
        if (!strcmp(verb, "RELEASE"))
        {
            release_touch(ipc);
            return RTCP_OK;
        }
        if (!ipc->receiver)
            return RTCP_ESTATE;
        if (!strcmp(verb, "TOUCH"))
            return touch(ipc, fd, options->touch_limit, args + 2);
        if (!strcmp(verb, "PROJECTION") && args[2] <= 1)
            return rtcp_receiver_set_projection_enabled(ipc->receiver, args[2] != 0);
        if (!strcmp(verb, "APPEARANCE") && args[2] <= RTCP_APPEARANCE_DARK && args[3] <= 1 && args[4] <= 1)
            return rtcp_receiver_set_appearance(ipc->receiver, (rtcp_appearance_setting_t)args[2], args[3] != 0, args[4] != 0);
        if (!strcmp(verb, "KEYFRAME"))
            return rtcp_receiver_request_screen_keyframe(ipc->receiver) ? RTCP_OK : RTCP_ESTATE;
        return RTCP_EINVAL;
    }
    if (!strcmp(verb, "PAIR") && count == 0)
    {
#ifdef CARPLAY_BLUEZ
        if (options->wireless)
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
        if (options->wireless && args[0] && args[0] == demo_wireless_pairing_id())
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
        char reply[32];
        if (!strcmp(message, "STATUS") || !strcmp(message, "VERSION") || !strcmp(message, "CAPS"))
        {
            const char *response = ipc->snapshot;
            if (!strcmp(message, "VERSION"))
                response = DEMO_VERSION_REPLY;
            if (!strcmp(message, "CAPS"))
            {
                snprintf(reply, sizeof(reply), DEMO_CAPS_PREFIX "%u", capabilities(options));
                response = reply;
            }
            if (!send_control(client->fd, response))
                drop_client(ipc, client);
            return;
        }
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

static bool same_process(int control, int video)
{
    struct ucred owner, viewer;
    socklen_t size = sizeof(owner);
    return control >= 0 && getsockopt(control, SOL_SOCKET, SO_PEERCRED, &owner, &size) == 0 &&
           getsockopt(video, SOL_SOCKET, SO_PEERCRED, &viewer, &size) == 0 && viewer.pid == owner.pid;
}

static void video_step(demo_service_ipc_t *ipc)
{
    if (ipc->viewer >= 0)
    {
        char unexpected;
        ssize_t received = recv(ipc->viewer, &unexpected, 1, MSG_PEEK);
        if (received >= 0)
            drop_viewer(ipc, received ? "unexpected-data" : "eof");
        else if (errno != EAGAIN && errno != EINTR)
            drop_viewer(ipc, "receive");
    }
    int viewer = accept_client(ipc->video);
    if (viewer >= 0)
    {
        if (ipc->viewer >= 0 || !same_process(ipc->ui, viewer))
            close(viewer);
        else
        {
            ipc->viewer = viewer;
            ipc->need_keyframe = true;
            ipc->awaiting_idr = true;
        }
    }
    while (ipc->count)
    {
        demo_video_packet_t *packet = &ipc->packets[ipc->first];
        ssize_t size = send(ipc->viewer, packet->data + packet->offset, packet->size - packet->offset, MSG_NOSIGNAL);
        if (size < 0)
        {
            if (errno != EAGAIN && errno != EINTR)
                drop_viewer(ipc, "send");
            break;
        }
        packet->offset += (size_t)size;
        if (packet->offset < packet->size)
            break;
        ipc->first = (ipc->first + 1) % DEMO_VIDEO_QUEUE;
        --ipc->count;
    }
    if (ipc->need_keyframe && ipc->receiver)
    {
        uint64_t now = demo_video_now_ms();
        if (now >= ipc->keyframe_at)
        {
            ipc->keyframe_at = now + 1000;
            rtcp_receiver_request_screen_keyframe(ipc->receiver);
        }
    }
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

int demo_ipc_video(rtcp_video_message_type_t type, uint8_t *bytes, size_t size, size_t prefix,
                   uint64_t sender_ns, uint64_t arrival_us, void *context)
{
    (void)prefix;
    demo_service_ipc_t *ipc = context;
    if (!bytes || !size || size > DEMO_VIDEO_MAX ||
        (type == RTCP_VIDEO_CONFIG_H264 && size > sizeof(ipc->configuration)))
    {
        if (type == RTCP_VIDEO_CONFIG_H264)
            ipc->configuration_size = 0;
        recover_video(ipc, type == RTCP_VIDEO_CONFIG_H264 ? "invalid-config" : "invalid-frame");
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
        if (ipc->configuration_size == size && ipc->configuration_header.session == header.session &&
            ipc->configuration_header.stream == header.stream && !memcmp(ipc->configuration, bytes, size))
            return RTCP_OK;
        recover_video(ipc, ipc->configuration_size ? "config-change" : NULL);
        memcpy(ipc->configuration, bytes, size);
        ipc->configuration_size = size;
        ipc->configuration_header = header;
        return RTCP_OK;
    }
    if (ipc->viewer < 0)
        return RTCP_OK;
    if (!ipc->configuration_size || header.session != ipc->configuration_header.session ||
        header.stream != ipc->configuration_header.stream)
    {
        recover_video(ipc, "waiting-config");
        return RTCP_OK;
    }
    if (ipc->count == DEMO_VIDEO_QUEUE)
        recover_video(ipc, "queue-full");
    if (ipc->awaiting_idr)
    {
        if (!demo_video_contains_idr(bytes, size))
            return RTCP_OK;
        if (!queue_video(ipc, &ipc->configuration_header, ipc->configuration))
        {
            recover_video(ipc, "config-allocation");
            return RTCP_OK;
        }
    }
    if (!queue_video(ipc, &header, bytes))
        recover_video(ipc, "frame-allocation");
    else
    {
        ipc->awaiting_idr = false;
        ipc->need_keyframe = false;
    }
    return RTCP_OK;
}

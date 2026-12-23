#define _GNU_SOURCE
#define CARPLAY_WIRE_ONLY
#include "service_ipc.h"

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct cp_client
{
    int control, video;
    char directory[sizeof(((struct sockaddr_un *)0)->sun_path)];
    uint32_t capabilities;
    bool watching, owner, configured, awaiting_idr;
    uint64_t diagnostic_at;
    cp_state state;
    uint8_t header[DEMO_VIDEO_HEADER];
    cp_video_header packet;
    uint8_t *payload;
    size_t received, capacity;
};

void cp_client_reset_video(cp_client *client)
{
    if (!client)
        return;
    if (client->video >= 0)
        close(client->video);
    client->video = -1;
    client->received = client->packet.size = 0;
    client->configured = false;
    client->awaiting_idr = true;
}

static int disconnect_client(cp_client *client, int result)
{
    cp_client_reset_video(client);
    if (client->control >= 0)
        close(client->control);
    client->control = -1;
    client->owner = false;
    return result;
}

void cp_client_close(cp_client *client)
{
    if (client)
    {
        disconnect_client(client, CP_OK);
        free(client->payload);
        free(client);
    }
}

static int receive(cp_client *client, char *reply, int timeout_ms)
{
    struct pollfd descriptor = { .fd = client->control, .events = POLLIN };
    int ready = poll(&descriptor, 1, timeout_ms);
    if (!ready)
        return 0;
    if (ready < 0)
        return disconnect_client(client, CP_EIO);
    ssize_t size = recv(client->control, reply, DEMO_CONTROL_MAX, MSG_TRUNC);
    if (size <= 0 || size >= DEMO_CONTROL_MAX || memchr(reply, '\0', (size_t)size))
        return disconnect_client(client, CP_EIO);
    reply[size] = '\0';
    return 1;
}

static int exchange(cp_client *client, const char *request, char *reply)
{
    if (!client)
        return CP_EINVAL;
    if (client->watching)
        return CP_ESTATE;
    size_t size = strlen(request);
    if (client->control < 0 || send(client->control, request, size, MSG_NOSIGNAL) != (ssize_t)size)
        return disconnect_client(client, CP_EIO);
    int result = receive(client, reply, 250);
    if (!result)
        return disconnect_client(client, CP_ETIMEDOUT);
    return result == 1 ? CP_OK : result;
}

static int command(cp_client *client, const char *request)
{
    char reply[DEMO_CONTROL_MAX];
    int result = exchange(client, request, reply);
    if (result != CP_OK)
        return result;
    if (!strcmp(reply, "OK 0"))
        return CP_OK;
    if (!strncmp(reply, "ERR -", 5) && reply[5] >= '1' && reply[5] <= '7' && !reply[6])
        return '0' - reply[5];
    return disconnect_client(client, CP_EIO);
}

cp_client *cp_client_open(const char *directory)
{
    if (!directory)
        directory = CP_STATE_DIRECTORY;
    cp_client *client = calloc(1, sizeof(*client));
    if (!client)
        return NULL;
    client->video = -1;
    client->control = demo_socket_connect(directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET);
    if (client->control < 0)
    {
        free(client);
        return NULL;
    }
    strcpy(client->directory, directory);
    char reply[DEMO_CONTROL_MAX];
    uint64_t mask;
    int result = exchange(client, "VERSION", reply);
    if (result == CP_OK && !strcmp(reply, DEMO_VERSION_REPLY))
    {
        result = exchange(client, "CAPS", reply);
        if (result == CP_OK && !strncmp(reply, DEMO_CAPS_PREFIX, sizeof(DEMO_CAPS_PREFIX) - 1) &&
            demo_parse_number(reply + sizeof(DEMO_CAPS_PREFIX) - 1, &mask) && mask <= UINT32_MAX)
        {
            client->capabilities = (uint32_t)mask;
            return client;
        }
    }
    cp_client_close(client);
    errno = result == CP_ETIMEDOUT ? ETIMEDOUT : result == CP_OK ? EPROTONOSUPPORT
                                                                 : EIO;
    return NULL;
}

uint32_t cp_client_capabilities(const cp_client *client)
{
    return client ? client->capabilities : 0;
}

static int snapshot(cp_client *client, cp_state *state, char *reply)
{
    if (!demo_status_decode(reply, state))
        return disconnect_client(client, CP_EIO);
    if (client->state.session != state->session || client->state.stream != state->stream || !(state->flags & CP_VIDEO))
        cp_client_reset_video(client);
    client->state = *state;
    return CP_OK;
}

int cp_client_status(cp_client *client, cp_state *state)
{
    if (!state)
        return CP_EINVAL;
    char reply[DEMO_CONTROL_MAX];
    int result = exchange(client, "STATUS", reply);
    return result == CP_OK ? snapshot(client, state, reply) : result;
}

int cp_client_watch(cp_client *client)
{
    if (!client || client->owner)
        return client ? CP_ESTATE : CP_EINVAL;
    int result = command(client, "WATCH");
    if (result == CP_OK)
        client->watching = true;
    return result;
}

int cp_client_next(cp_client *client, cp_state *state, int timeout_ms)
{
    if (!client || !state || timeout_ms < -1)
        return CP_EINVAL;
    if (!client->watching || client->control < 0)
        return CP_ESTATE;
    char reply[DEMO_CONTROL_MAX];
    int result = receive(client, reply, timeout_ms);
    if (result != 1)
        return result;
    return snapshot(client, state, reply) == CP_OK ? 1 : CP_EIO;
}

int cp_client_claim(cp_client *client, bool claim)
{
    int result = command(client, claim ? "UI 1" : "UI 0");
    if (result == CP_OK)
    {
        client->owner = claim;
        if (!claim)
        {
            cp_client_reset_video(client);
            client->state = (cp_state){ 0 };
        }
    }
    return result;
}

int cp_client_send(cp_client *client, const cp_request *request)
{
    if (!client || !request)
        return CP_EINVAL;
    if (!client->owner)
        return CP_ESTATE;
    static const struct
    {
        const char *verb;
        unsigned count;
    } commands[] = {
        [CP_DISPLAY] = { "DISPLAY", 4 },
        [CP_PROJECTION] = { "PROJECTION", 1 },
        [CP_APPEARANCE] = { "APPEARANCE", 3 },
        [CP_TOUCH] = { "TOUCH", 6 },
        [CP_RELEASE] = { "RELEASE", 0 },
        [CP_KEYFRAME] = { "KEYFRAME", 0 },
        [CP_PAIR] = { "PAIR", 0 },
        [CP_CONFIRM] = { "CONFIRM", 1 },
        [CP_VOLUME] = { "VOLUME", 1 },
        [CP_MUTE] = { "MUTE", 1 },
    };
    cp_command code = request->command;
    if (code < CP_DISPLAY || code > CP_MUTE)
        return CP_EINVAL;
    char message[160];
    int used = snprintf(message, sizeof(message), "%s", commands[code].verb);
    if (code >= CP_PROJECTION && code <= CP_KEYFRAME)
    {
        if (request->session != client->state.session || request->stream != client->state.stream)
            return CP_ESTATE;
        used += snprintf(message + used, sizeof(message) - used, " %" PRIu64 " %" PRIu32, request->session, request->stream);
    }
    if (code == CP_CONFIRM)
    {
        if (!request->pairing || request->pairing != client->state.pairing)
            return CP_ESTATE;
        used += snprintf(message + used, sizeof(message) - used, " %" PRIu64, request->pairing);
    }
    for (unsigned index = 0; index < commands[code].count; ++index)
        used += snprintf(message + used, sizeof(message) - used, " %" PRIu32, request->args[index]);
    return command(client, message);
}

static int video_error(cp_client *client, int result, const char *reason)
{
    demo_video_diagnostic(&client->diagnostic_at, "client", reason, client->state.session, client->state.stream);
    cp_client_reset_video(client);
    return result;
}

int cp_client_video(cp_client *client, cp_video_header *header, const uint8_t **payload)
{
    if (!client || !header || !payload)
        return CP_EINVAL;
    if (!client->owner || !(client->state.flags & CP_VIDEO))
        return CP_ESTATE;
    if (client->video < 0)
    {
        client->video = demo_socket_connect(client->directory, DEMO_VIDEO_SOCKET, SOCK_STREAM);
        if (client->video < 0)
            return video_error(client, CP_EIO, "connect");
    }
    for (;;)
    {
        bool reading_header = !client->packet.size;
        size_t expected = reading_header ? sizeof(client->header) : client->packet.size;
        uint8_t *destination = reading_header ? client->header : client->payload;
        ssize_t amount = recv(client->video, destination + client->received, expected - client->received, 0);
        if (amount < 0 && (errno == EAGAIN || errno == EINTR))
            return 0;
        if (amount <= 0)
            return video_error(client, CP_EIO, amount ? "receive" : "eof");
        client->received += (size_t)amount;
        if (client->received < expected)
            return 0;
        client->received = 0;
        if (!reading_header)
            break;
        if (!demo_video_decode_header(client->header, &client->packet))
            return video_error(client, CP_EIO, "invalid-header");
        if (client->packet.session != client->state.session || client->packet.stream != client->state.stream)
            return video_error(client, CP_ESTATE, "stale-generation");
        if (client->packet.size > client->capacity)
        {
            uint8_t *data = realloc(client->payload, client->packet.size);
            if (!data)
                return video_error(client, CP_ENOMEM, "allocation");
            client->payload = data;
            client->capacity = client->packet.size;
        }
    }
    if (client->packet.configuration)
    {
        client->configured = true;
        client->awaiting_idr = true;
    }
    else
    {
        if (!client->configured || (client->awaiting_idr && !demo_video_contains_idr(client->payload, client->packet.size)))
        {
            demo_video_diagnostic(&client->diagnostic_at, "client", client->configured ? "waiting-idr" : "waiting-config",
                                  client->state.session, client->state.stream);
            client->packet.size = 0;
            return 0;
        }
        client->awaiting_idr = false;
    }
    *header = client->packet;
    *payload = client->payload;
    client->packet.size = 0;
    return 1;
}

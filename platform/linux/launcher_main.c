#define _GNU_SOURCE
#include "service_ipc.h"

#include <errno.h>
#include <getopt.h>
#include <inttypes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "rtcp_linux.h"

typedef struct
{
    int control;
    demo_service_status_t status;
    unsigned width, height, fps, touches;
#ifdef CARPLAY_AIC_MPP
    int video;
    bool decoder;
    uint8_t header[DEMO_VIDEO_HEADER];
    uint8_t *payload;
    size_t received;
    demo_video_header_t packet;
#endif
} launcher_client_t;

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static int exchange(launcher_client_t *client, const char *request, char reply[DEMO_CONTROL_MAX])
{
    if (client->control < 0)
        return RTCP_ESTATE;
    size_t size = strlen(request);
    struct pollfd descriptor = { .fd = client->control, .events = POLLIN };
    if (send(client->control, request, size, MSG_NOSIGNAL) == (ssize_t)size && poll(&descriptor, 1, 150) > 0)
    {
        ssize_t received = recv(client->control, reply, DEMO_CONTROL_MAX - 1, MSG_TRUNC);
        if (received > 0 && received < DEMO_CONTROL_MAX)
        {
            reply[received] = '\0';
            return RTCP_OK;
        }
    }
    close(client->control);
    client->control = -1;
    return RTCP_EIO;
}

static int command(launcher_client_t *client, const char *format, ...)
{
    char request[128], reply[DEMO_CONTROL_MAX];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(request, sizeof(request), format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= sizeof(request))
        return RTCP_EINVAL;
    int result = exchange(client, request, reply);
    if (result != RTCP_OK)
        return result;
    if (!strcmp(reply, "OK 0"))
        return RTCP_OK;
    return sscanf(reply, "ERR %d", &result) == 1 ? result : RTCP_EIO;
}

static int projection(bool enabled, void *context)
{
    launcher_client_t *client = context;
    return command(client, "PROJECTION %" PRIu64 " %u", client->status.session, (unsigned)enabled);
}

static int appearance(rtcp_appearance_setting_t value, void *context)
{
    launcher_client_t *client = context;
    return command(client, "APPEARANCE %" PRIu64 " %u 0 0", client->status.session, (unsigned)value);
}

static void keyframe(void *context)
{
    launcher_client_t *client = context;
    command(client, "KEYFRAME %" PRIu64, client->status.session);
}

static void touch(const rtcp_touch_contact_t *contacts, void *context)
{
    launcher_client_t *client = context;
    command(client, "TOUCH %" PRIu64 " %u %u %u %u %u %u", client->status.session,
            (unsigned)contacts[0].x, (unsigned)contacts[0].y, (unsigned)contacts[0].down,
            (unsigned)contacts[1].x, (unsigned)contacts[1].y, (unsigned)contacts[1].down);
}

static void pair(void *context)
{
    command(context, "PAIR");
}

static void confirm(bool accept, void *context)
{
    launcher_client_t *client = context;
    command(client, "CONFIRM %" PRIu64 " %u", client->status.pairing, (unsigned)accept);
}

static void volume(unsigned value, void *context)
{
    command(context, "VOLUME %u", value);
}

static void mute(bool muted, void *context)
{
    command(context, "MUTE %u", (unsigned)muted);
}

static void close_control(launcher_client_t *client)
{
    if (client->control >= 0)
        close(client->control);
    client->control = -1;
    client->status = (demo_service_status_t){ .passkey = -1 };
    client->width = client->height = client->fps = client->touches = 0;
}

static bool sync_display(launcher_client_t *client, const demo_options_t *options)
{
    unsigned width = demo_launcher_projection_width();
    unsigned touches = demo_launcher_touch_limit();
    if (touches > RTCP_TOUCH_CONTACTS)
        touches = RTCP_TOUCH_CONTACTS;
    if (width == client->width && options->height == client->height && options->fps == client->fps && touches == client->touches)
        return true;
    if (command(client, "DISPLAY %u %u %u %u", width, (unsigned)options->height, (unsigned)options->fps, touches) != RTCP_OK)
        return false;
    demo_launcher_apply_layout();
    client->width = width;
    client->height = options->height;
    client->fps = options->fps;
    client->touches = touches;
    return true;
}

#ifdef CARPLAY_AIC_MPP
static void close_video(launcher_client_t *client)
{
    if (client->video >= 0)
        close(client->video);
    client->video = -1;
    client->received = 0;
    client->packet.size = 0;
    demo_video_session(false);
}

static void pump_video(launcher_client_t *client, const char *directory)
{
    if (!client->decoder)
        return;
    if (client->video < 0)
        client->video = demo_socket_connect(directory, DEMO_VIDEO_SOCKET, SOCK_STREAM);
    if (client->video < 0)
        return;
    demo_video_session(true);
    if (demo_video_needs_keyframe())
        keyframe(client);
    for (unsigned iteration = 0; iteration < 8; ++iteration)
    {
        bool header = client->packet.size == 0;
        uint8_t *destination = header ? client->header : client->payload;
        size_t expected = header ? sizeof(client->header) : client->packet.size;
        ssize_t amount = recv(client->video, destination + client->received, expected - client->received, 0);
        if (amount <= 0)
        {
            if (amount == 0 || (errno != EAGAIN && errno != EINTR))
                close_video(client);
            return;
        }
        client->received += (size_t)amount;
        if (client->received < expected)
            continue;
        client->received = 0;
        if (header)
        {
            if (!demo_video_decode_header(client->header, &client->packet))
            {
                close_video(client);
                return;
            }
        }
        else
        {
            if (client->packet.session == client->status.session && client->packet.stream == client->status.stream)
                demo_video_enqueue(client->packet.configuration, destination, expected, client->packet.sender_ns / 1000);
            client->packet.size = 0;
        }
    }
}
#endif

static bool read_status(launcher_client_t *client, demo_options_t *options)
{
    char message[DEMO_CONTROL_MAX];
    demo_service_status_t status;
    if (exchange(client, "STATUS", message) != RTCP_OK || !demo_status_decode(message, &status))
        return false;
    bool same_session = client->status.session == status.session;
#ifdef CARPLAY_AIC_MPP
    if (!same_session || client->status.stream != status.stream)
        close_video(client);
#endif
    if (same_session && client->status.host_ui != status.host_ui)
        demo_launcher_show_local(NULL);
    client->status = status;
    options->wireless = (status.flags & DEMO_WIRELESS) != 0;
    return true;
}

static void present(launcher_client_t *client, demo_launcher_commands_t *commands, bool visible)
{
    const demo_service_status_t *status = &client->status;
    unsigned flags = status->flags;
    bool matching_display = status->width == client->width && status->height == client->height && status->fps == client->fps;
    carplay_phone_track_t track = { .playing = (flags & DEMO_PLAYING) != 0 };
    demo_phone_status_t phone = {
        .battery = (uint16_t)status->battery,
        .charging = (uint8_t)status->charging,
        .signal = status->signal,
        .call = (uint8_t)status->call,
        .has_battery = (flags & DEMO_BATTERY) != 0,
        .has_charging = (flags & DEMO_CHARGING) != 0,
        .has_signal = (flags & DEMO_SIGNAL) != 0,
        .has_call = (flags & DEMO_CALL) != 0,
        .airplane = (flags & DEMO_AIRPLANE) != 0,
    };
    demo_route_t route;
    memcpy(track.title, status->title, sizeof(track.title));
    memcpy(track.artist, status->artist, sizeof(track.artist));
    memcpy(phone.carrier, status->carrier, sizeof(phone.carrier));
    memcpy(route.road, status->road, sizeof(route.road));
    memcpy(route.destination, status->destination, sizeof(route.destination));
    memcpy(route.distance, status->distance, sizeof(route.distance));
    const demo_launcher_snapshot_t snapshot = {
        .receiver = { .running = (flags & DEMO_RUNNING) != 0, .transport_connected = (flags & DEMO_TRANSPORT) != 0, .authenticated = (flags & DEMO_AUTHENTICATED) != 0, .session_established = (flags & DEMO_SESSION) != 0, .input_ready = matching_display && (flags & DEMO_INPUT), .video_ready = (flags & DEMO_VIDEO) != 0, .audio_ready = (flags & DEMO_AUDIO) != 0 },
        .projection_owner = (rtcp_projection_owner_t)status->owner,
        .stream_generation = status->stream,
        .receiver_generation = status->session,
        .wired = (flags & DEMO_WIRED) != 0,
        .projection_visible = visible && matching_display && (flags & DEMO_INPUT) && status->owner != RTCP_PROJECTION_HOST,
        .track = &track,
        .phone = &phone,
        .route = &route,
        .passkey = status->passkey,
    };
    demo_launcher_step(commands, &snapshot);
}

static void usage(FILE *stream)
{
    fprintf(stream, "carplay-launcher [--state-dir DIR] [--framebuffer DEVICE] [--touch DEVICE]\n"
                    "                 [--wireless IFACE | --lan IFACE] [--fps 30|60]\n");
}

int main(int argc, char **argv)
{
    enum
    {
        STATE = 256,
        FRAMEBUFFER,
        TOUCH,
        WIRELESS,
        LAN,
        FPS
    };
    static const struct option arguments[] = {
        { "state-dir", required_argument, NULL, STATE },
        { "framebuffer", required_argument, NULL, FRAMEBUFFER },
        { "touch", required_argument, NULL, TOUCH },
        { "wireless", required_argument, NULL, WIRELESS },
        { "lan", required_argument, NULL, LAN },
        { "fps", required_argument, NULL, FPS },
        { "help", no_argument, NULL, 'h' },
        { 0 },
    };
    demo_options_t options = {
        .directory = "/var/lib/carplay",
        .framebuffer = "/dev/fb0",
        .touch = "auto",
        .fps = 30,
        .wired = true,
    };
    int option;
    while ((option = getopt_long(argc, argv, "h", arguments, NULL)) != -1)
    {
        switch (option)
        {
        case STATE:
            options.directory = optarg;
            break;
        case FRAMEBUFFER:
            options.framebuffer = optarg;
            break;
        case TOUCH:
            options.touch = optarg;
            break;
        case WIRELESS:
            options.wireless = true;
            options.interface = optarg;
            break;
        case LAN:
            options.wired = options.wireless = false;
            options.interface = optarg;
            break;
        case FPS:
            if (strcmp(optarg, "30") && strcmp(optarg, "60"))
                return 2;
            options.fps = strcmp(optarg, "30") ? 60 : 30;
            options.fps_override = true;
            break;
        case 'h':
            usage(stdout);
            return 0;
        default:
            return 2;
        }
    }
    if (optind != argc || options.directory[0] != '/')
        return 2;
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    launcher_client_t client = { .control = -1, .status.passkey = -1
#ifdef CARPLAY_AIC_MPP
                                 ,
                                 .video = -1
#endif
    };
    const demo_launcher_controls_t controls = { .pair = pair, .confirm = confirm, .volume = volume, .mute = mute, .context = &client };
    demo_launcher_commands_t commands = {
        .set_projection = projection,
        .request_keyframe = keyframe,
        .send_touch = touch,
        .set_appearance = appearance,
        .context = &client,
    };
    if (demo_launcher_open(&options, &controls) != RTCP_OK)
    {
        fprintf(stderr, "carplay-launcher: local framebuffer unavailable\n");
        demo_launcher_close();
        return 1;
    }
#ifdef CARPLAY_AIC_MPP
    rtcp_media_backend_t media = { 0 };
    client.payload = malloc(DEMO_VIDEO_MAX);
    client.decoder = client.payload && demo_video_open(&options, &media) == RTCP_OK;
    if (!client.decoder)
    {
        fprintf(stderr, "carplay-launcher: hardware video unavailable\n");
        demo_video_close();
    }
    demo_launcher_attach_media(&media);
#endif
    uint64_t retry_at = 0, status_at = 0;
    bool previously_visible = false;
    while (!stopping)
    {
        uint64_t now = rtcp_os_linux.now_ms();
        if (client.control < 0 && now >= retry_at)
        {
            retry_at = now + 250;
            client.control = demo_socket_connect(options.directory, DEMO_CONTROL_SOCKET, SOCK_SEQPACKET);
            if (command(&client, "UI 1") == RTCP_OK)
            {
                status_at = 0;
                demo_launcher_sync_audio();
            }
            else
                close_control(&client);
        }
        if (client.control >= 0 && (!sync_display(&client, &options) || (now >= status_at && !read_status(&client, &options))))
            close_control(&client);
        if (now >= status_at)
            status_at = now + 40;
        bool visible = false;
#ifdef CARPLAY_AIC_MPP
        if (client.control >= 0 && (client.status.flags & DEMO_VIDEO) && client.status.width == client.width &&
            client.status.height == client.height && client.status.fps == client.fps)
            pump_video(&client, options.directory);
        else
            close_video(&client);
        visible = demo_video_visible() && (client.status.flags & DEMO_INPUT);
#endif
        if (visible && !previously_visible)
            demo_boot_mark(client.status.flags & DEMO_WIRED ? "wired-video" : options.wireless ? "wireless-video"
                                                                                               : "lan-video");
        previously_visible = visible;
        present(&client, &commands, visible);
        if (client.control < 0)
            close_control(&client);
        rtcp_os_linux.sleep_ms(5);
    }
    close_control(&client);
    demo_launcher_close();
#ifdef CARPLAY_AIC_MPP
    close_video(&client);
    if (client.decoder)
        demo_video_close();
    free(client.payload);
#endif
    return 0;
}

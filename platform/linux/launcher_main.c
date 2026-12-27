#define _GNU_SOURCE
#include "carplay_client.h"
#include "linux_demo.h"

#include <getopt.h>
#include <stdio.h>
#include <string.h>

#include "projection_clock.h"
#include "device_settings.h"

_Static_assert(DEMO_PAIR_ROWS >= CP_PAIRINGS_SIZE, "pairing list buffer");

typedef struct
{
    cp_client *control, *observer;
    cp_state status;
    cp_details details;
    uint64_t details_at;
    bool projected, refreshing;
    unsigned width, height, fps, touches;
#ifdef PROJECTION_LOCAL_VIDEO
    bool decoder;
    bool video_connected;
#endif
} launcher_client_t;

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static int command(launcher_client_t *client, cp_request request)
{
    if (!client->control)
        return PROJECTION_ESTATE;
    request.session = client->status.session;
    request.stream = client->status.stream;
    request.pairing = client->status.pairing;
    return cp_client_send(client->control, &request);
}

static int projection(bool enabled, void *context)
{
    return command(context, (cp_request){ .command = CP_PROJECTION, .args = { enabled } });
}

static int appearance(projection_appearance_t value, void *context)
{
    return command(context, (cp_request){ .command = CP_APPEARANCE, .args = { value } });
}

static void keyframe(void *context)
{
    command(context, (cp_request){ .command = CP_KEYFRAME });
}

static void touch(const projection_touch_contact_t *contacts, void *context)
{
    int result = command(context, (cp_request){ .command = CP_TOUCH,
                                                .args = { contacts[0].x, contacts[0].y, contacts[0].down,
                                                          contacts[1].x, contacts[1].y, contacts[1].down } });
    static int previous_error;
    if (result != CP_OK && result != previous_error)
        fprintf(stderr, "carplay: touch failed rc=%d down=%u,%u\n", result, contacts[0].down, contacts[1].down);
    previous_error = result;
}

static void key(unsigned action, void *context)
{
    int result = command(context, (cp_request){ .command = CP_KEY, .args = { action } });
    if (result != CP_OK)
        fprintf(stderr, "carplay: key action=%u failed rc=%d\n", action, result);
}

static int pairings(bool refresh, char *rows, void *context)
{
    launcher_client_t *client = context;
    return cp_client_pairings(client->control, refresh, rows);
}

static bool forget(uint64_t token, void *context)
{
    launcher_client_t *client = context;
    return cp_client_forget(client->control, token) == CP_OK;
}

static void pair(void *context)
{
    command(context, (cp_request){ .command = CP_PAIR });
}

static void confirm(bool accept, void *context)
{
    command(context, (cp_request){ .command = CP_CONFIRM, .args = { accept } });
}

static void volume(unsigned value, void *context)
{
    command(context, (cp_request){ .command = CP_VOLUME, .args = { value } });
}

static void mute(bool muted, void *context)
{
    command(context, (cp_request){ .command = CP_MUTE, .args = { muted } });
}

static void close_control(launcher_client_t *client)
{
    linux_phone_details(NULL, NULL);
    client->details = (cp_details){ 0 };
    client->projected = false;
    client->refreshing = false;
    client->details_at = 0;
    cp_client_close(client->observer);
    client->observer = NULL;
    cp_client_close(client->control);
    client->control = NULL;
    client->status = (cp_state){ .passkey = -1 };
    client->width = client->height = client->fps = client->touches = 0;
}

static bool sync_display(launcher_client_t *client, const demo_options_t *options)
{
    unsigned width = demo_launcher_projection_width();
    unsigned touches = demo_launcher_touch_limit();
    if (touches > PROJECTION_DEFAULT_CONTACTS)
        touches = PROJECTION_DEFAULT_CONTACTS;
    if (width == client->width && options->height == client->height && options->fps == client->fps && touches == client->touches)
        return true;
    if (command(client, (cp_request){ .command = CP_DISPLAY, .args = { width, options->height, options->fps, touches } }) != CP_OK)
        return false;
    demo_launcher_apply_layout();
    client->width = width;
    client->height = options->height;
    client->fps = options->fps;
    client->touches = touches;
    return true;
}

#ifdef PROJECTION_LOCAL_VIDEO
static void close_video(launcher_client_t *client)
{
    cp_client_reset_video(client->control);
    client->video_connected = false;
    projection_video_session(false);
}

static void pump_video(launcher_client_t *client)
{
    if (!client->decoder)
        return;
    if (projection_video_needs_keyframe())
        keyframe(client);
    for (unsigned iteration = 0; iteration < 8; ++iteration)
    {
#ifdef PROJECTION_VIDEO_BACKPRESSURE
        if (projection_video_full())
            break;
#endif
        cp_video_header header;
        const uint8_t *payload;
        int result = cp_client_video(client->control, &header, &payload);
        if (!result)
            return;
        if (result < 0)
        {
            if (client->video_connected)
                projection_video_resync(result);
            client->video_connected = false;
            return;
        }
        if (!client->video_connected)
        {
            projection_video_source(header.session, header.stream);
            projection_video_session(true);
            client->video_connected = true;
        }
        if (projection_video_submit(header.configuration, payload, header.size, header.sender_ns / 1000, header.arrival_us) == PROJECTION_VIDEO_FATAL)
        {
            fprintf(stderr, "carplay: video reason=fatal-enqueue session=%llu stream=%u decoder=%u\n",
                    (unsigned long long)header.session, header.stream, projection_video_generation());
            close_video(client);
            stopping = 1;
            return;
        }
    }
}
#endif

static bool read_status(launcher_client_t *client, demo_options_t *options)
{
    cp_state status = client->status;
    int result = CP_OK;
    if (client->observer)
        result = cp_client_follow(client->control, client->observer, &status);
    else if (!client->refreshing)
        result = cp_client_status(client->control, &status);
    if (result < 0)
    {
        fprintf(stderr, "carplay: HMI status failed rc=%d session=%llu\n", result, (unsigned long long)client->status.session);
        return false;
    }
    if (client->observer && !result && !status.session && !status.flags && !client->refreshing)
        return true;
    bool same_session = client->status.session == status.session;
    bool changed = strcmp(client->status.title, status.title) || strcmp(client->status.artist, status.artist);
#ifdef PROJECTION_LOCAL_VIDEO
    if (!same_session || client->status.stream != status.stream)
        close_video(client);
#endif
    if (same_session && client->status.host_ui != status.host_ui)
        demo_launcher_show_local(NULL);
    uint64_t now = projection_now_ms();
    if (!same_session)
    {
        client->details = (cp_details){ 0 };
        client->details_at = 0;
        linux_phone_details(client->control, &client->details);
    }
    bool projected = demo_launcher_projected();
    if (projected != client->projected)
    {
        client->projected = projected;
        client->details_at = projected ? now + 5000 : 0;
    }
    /* Keep clock synchronization alive, but avoid metadata round trips
     * during tunnel authentication and while the dashboard is covered. */
    bool pairing = (status.flags & CP_TRANSPORT) && !(status.flags & CP_INPUT);
    if (client->refreshing || (!pairing && (now >= client->details_at || (!projected && changed))))
    {
        cp_details details;
        int received = cp_client_poll_details(client->control, &details);
        client->refreshing = received == 0;
        if (received < 0 && received != CP_ENOTSUP)
        {
            fprintf(stderr, "carplay: HMI details failed rc=%d session=%llu\n", received, (unsigned long long)status.session);
            return false;
        }
        if (received == 1 && details.session == status.session)
        {
            client->details = details;
            linux_phone_details(client->control, &details);
        }
        client->details_at = now + (projected ? 5000 : 500);
    }
    client->status = status;
    options->wireless = (status.flags & CP_WIRELESS) != 0;
    return true;
}

static void present(launcher_client_t *client, demo_launcher_commands_t *commands, bool visible)
{
    const cp_state *status = &client->status;
    unsigned flags = status->flags;
    bool matching_display = status->width == client->width && status->height == client->height && status->fps == client->fps;
    projection_track_t track = { .playing = (flags & CP_PLAYING) != 0,
                                 .has_playing = client->details.has_playing,
                                 .has_duration = client->details.has_duration,
                                 .duration_ms = client->details.duration_ms,
                                 .has_elapsed = client->details.has_elapsed,
                                 .elapsed_ms = client->details.elapsed_ms,
                                 .artwork_revision = client->details.artwork_revision };
    memcpy(track.album, client->details.album, sizeof(track.album));
    demo_phone_status_t phone = {
        .battery = (uint16_t)status->battery,
        .charging = (uint8_t)status->charging,
        .signal = status->signal,
        .call = (uint8_t)status->call,
        .has_battery = (flags & CP_BATTERY) != 0,
        .has_charging = (flags & CP_CHARGING) != 0,
        .has_signal = (flags & CP_SIGNAL) != 0,
        .has_call = (flags & CP_CALL) != 0,
        .airplane = (flags & CP_AIRPLANE) != 0,
    };
    demo_route_t route;
    memcpy(track.title, status->title, sizeof(track.title));
    memcpy(track.artist, status->artist, sizeof(track.artist));
    memcpy(phone.carrier, status->carrier, sizeof(phone.carrier));
    memcpy(route.road, status->road, sizeof(route.road));
    memcpy(route.destination, status->destination, sizeof(route.destination));
    memcpy(route.distance, status->distance, sizeof(route.distance));
    const demo_launcher_snapshot_t snapshot = {
        .receiver = { .running = (flags & CP_RUNNING) != 0, .transport_connected = (flags & CP_TRANSPORT) != 0, .authenticated = (flags & CP_AUTHENTICATED) != 0, .session_established = (flags & CP_SESSION) != 0, .input_ready = matching_display && (flags & CP_INPUT), .video_ready = (flags & CP_VIDEO) != 0, .audio_ready = (flags & CP_AUDIO) != 0 },
        .projection_owner = (projection_focus_t)status->owner,
        .stream_generation = status->stream,
        .receiver_generation = status->session,
        .wired = (flags & CP_WIRED) != 0,
        .projection_visible = visible && matching_display && (flags & CP_INPUT) && status->owner != PROJECTION_FOCUS_HOST,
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
        .managed_launcher = true,
        .directory = CP_STATE_DIRECTORY,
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
    launcher_client_t client = { .status.passkey = -1 };
    const demo_launcher_controls_t controls = { .key = key, .pairings = pairings, .forget = forget, .pair = pair, .confirm = confirm, .volume = volume, .mute = mute, .context = &client };
    demo_launcher_commands_t commands = {
        .set_projection = projection,
        .request_keyframe = keyframe,
        .send_touch = touch,
        .set_appearance = appearance,
        .context = &client,
    };
    if (demo_launcher_open(&options, &controls) != PROJECTION_OK)
    {
        fprintf(stderr, "carplay-launcher: local framebuffer unavailable\n");
        demo_launcher_close();
        return 1;
    }
#ifdef PROJECTION_LOCAL_VIDEO
    client.decoder = demo_video_open(&options) == PROJECTION_OK;
    if (!client.decoder)
    {
        fprintf(stderr, "carplay-launcher: hardware video unavailable\n");
    }
    demo_launcher_set_video_ready(client.decoder);
#endif
    uint64_t retry_at = 0, status_at = 0;
    bool previously_visible = false;
    while (!stopping)
    {
        uint64_t now = projection_now_ms();
        if (!client.control && now >= retry_at)
        {
            retry_at = now + 250;
            client.control = cp_client_open(options.directory);
            unsigned required = CP_CAP_HMI | CP_CAP_STREAM_GUARD | CP_CAP_RELEASE;
            if ((cp_client_capabilities(client.control) & required) == required && cp_client_claim(client.control, true) == CP_OK)
            {
                if (cp_client_capabilities(client.control) & CP_CAP_WATCH)
                {
                    client.observer = cp_client_open(options.directory);
                    if (cp_client_watch(client.observer) != CP_OK)
                    {
                        cp_client_close(client.observer);
                        client.observer = NULL;
                    }
                }
                status_at = 0;
                demo_launcher_sync_audio();
            }
            else
                close_control(&client);
        }
        if (client.control && (!sync_display(&client, &options) || ((client.observer || client.refreshing || now >= status_at) && !read_status(&client, &options))))
            close_control(&client);
        if (now >= status_at)
            status_at = now + 40;
        bool visible = false;
#ifdef PROJECTION_LOCAL_VIDEO
        if (client.control && (client.status.flags & CP_VIDEO) && client.status.width == client.width &&
            client.status.height == client.height && client.status.fps == client.fps)
            pump_video(&client);
        else
            close_video(&client);
        visible = projection_video_visible() && (client.status.flags & CP_INPUT);
#endif
        if (visible && !previously_visible)
            demo_boot_mark(client.status.flags & CP_WIRED ? "wired-video" : options.wireless ? "wireless-video"
                                                                                             : "lan-video");
        previously_visible = visible;
        present(&client, &commands, visible);
#ifdef PROJECTION_VIDEO_BACKPRESSURE
        if (client.video_connected && projection_video_full())
            cp_client_wait(NULL, client.observer, 1);
        else
#endif
            cp_client_wait(client.control, client.observer, 5);
    }
    close_control(&client);
#ifdef PROJECTION_LOCAL_VIDEO
    close_video(&client);
#endif
    demo_launcher_close();
#ifdef PROJECTION_LOCAL_VIDEO
    if (client.decoder)
        return demo_video_close() != PROJECTION_OK;
#endif
    return 0;
}

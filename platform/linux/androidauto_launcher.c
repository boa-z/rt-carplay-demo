#define _DEFAULT_SOURCE
#include "androidauto_client.h"
#include "linux_demo.h"
#include "carplay_button_actions.h"
#include "projection_clock.h"
#ifdef PROJECTION_LOCAL_VIDEO
#include "androidauto_h264.h"
#endif

#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    FRAME_WIDTH = 800,
    FRAME_HEIGHT = 480,
    FRAME_FPS = 30
};

typedef struct
{
    aa_client *events, *control;
    aa_state state;
    bool ready, failed, display_sent;
    unsigned contacts, advertised_contacts;
    uint64_t confirmed, display_retry;
    uint8_t *payload;
#ifdef PROJECTION_LOCAL_VIDEO
    androidauto_h264_t stream;
    projection_touch_contact_t held[PROJECTION_TOUCH_CONTACTS];
    bool live;
    uint64_t keyframe_after;
#endif
} launcher_t;

static volatile sig_atomic_t stopping;

static void stop(int signal_number)
{
    (void)signal_number;
    stopping = 1;
}

static bool send_command(launcher_t *launcher, aa_command command, int first, int second, int third, int fourth)
{
    if (!launcher->ready || launcher->failed)
        return false;
    const aa_request request = {
        .generation = launcher->state.generation,
        .stream_generation = launcher->state.stream_generation,
        .hmi = launcher->state.hmi,
        .pairing = command == AA_CONFIRM ? launcher->state.pairing : 0,
        .command = command,
        .args = { first, second, third, fourth },
    };
    if (!aa_client_send(launcher->control, &request))
        return true;
    if (errno == EPIPE || errno == ECONNRESET || errno == EPROTO || errno == ETIMEDOUT || errno == ENOTCONN ||
        (errno == ESTALE && command != AA_CONFIRM))
        launcher->failed = true;
    return false;
}

static void key(unsigned action, void *context)
{
    launcher_t *launcher = context;
    static const int codes[CARPLAY_BUTTON_ACTION_COUNT] = {
        [CARPLAY_BUTTON_ACTION_BACK] = 4,
        [CARPLAY_BUTTON_ACTION_HOME] = 3,
        [CARPLAY_BUTTON_ACTION_PREVIOUS] = 88,
        [CARPLAY_BUTTON_ACTION_PLAY_PAUSE] = 85,
        [CARPLAY_BUTTON_ACTION_NEXT] = 87,
        [CARPLAY_BUTTON_ACTION_SIRI] = 231,
    };
    if (action >= CARPLAY_BUTTON_ACTION_COUNT || !codes[action] || !(launcher->state.capabilities & AA_CAP_KEY))
        return;
    if (send_command(launcher, AA_KEY, codes[action], 1, 0, 0) && !send_command(launcher, AA_KEY, codes[action], 0, 0, 0))
        send_command(launcher, AA_RELEASE, 0, 0, 0, 0);
}

static void pair(void *context)
{
    launcher_t *launcher = context;
    send_command(launcher, launcher->state.phase == AA_PAUSED ? AA_CONNECT : AA_DISCOVER, 0, 0, 0, 0);
}

static void confirm(bool accept, void *context)
{
    launcher_t *launcher = context;
    uint64_t pairing = launcher->state.pairing;
    if (pairing && pairing != launcher->confirmed && send_command(launcher, AA_CONFIRM, accept, 0, 0, 0))
        launcher->confirmed = pairing;
}

static void volume(unsigned percent, void *context)
{
    send_command(context, AA_VOLUME, percent, 0, 0, 0);
}

static void mute(bool muted, void *context)
{
    send_command(context, AA_MUTE, muted, 0, 0, 0);
}

#ifdef PROJECTION_LOCAL_VIDEO
enum
{
    TOUCH_DOWN,
    TOUCH_UP,
    TOUCH_MOVE
};
enum
{
    VIDEO_ROLE_MASK = 1u << 0
};

static void touch(const projection_touch_contact_t *contacts, void *context)
{
    launcher_t *launcher = context;
    for (unsigned id = 0; id < PROJECTION_TOUCH_CONTACTS; ++id)
    {
        projection_touch_contact_t *held = &launcher->held[id];
        if (held->down && (!contacts || !contacts[id].down))
        {
            if (!send_command(launcher, AA_TOUCH, TOUCH_UP, id, held->x, held->y))
                launcher->failed = true;
            held->down = false;
        }
    }
    if (!contacts || !launcher->live || !launcher->state.focused)
        return;
    for (unsigned id = 0; id < launcher->contacts; ++id)
    {
        projection_touch_contact_t *held = &launcher->held[id];
        const projection_touch_contact_t *next = &contacts[id];
        if (!next->down || (held->down && held->x == next->x && held->y == next->y))
            continue;
        if (send_command(launcher, AA_TOUCH, held->down ? TOUCH_MOVE : TOUCH_DOWN, id, next->x, next->y))
            *held = *next;
    }
}

static int projection(bool enabled, void *context)
{
    launcher_t *launcher = context;
    if (!enabled && launcher->live)
    {
        memset(launcher->held, 0, sizeof(launcher->held));
        if (!send_command(launcher, AA_RELEASE, 0, 0, 0, 0))
            launcher->failed = true;
    }
    return launcher->live && launcher->state.focused ? PROJECTION_OK : PROJECTION_ESTATE;
}

static void keyframe(void *context)
{
    launcher_t *launcher = context;
    uint64_t now = projection_now_ms();
    if (launcher->live && now >= launcher->keyframe_after)
    {
        send_command(launcher, AA_KEYFRAME, 0, 0, 0, 0);
        launcher->keyframe_after = now + 500;
    }
}

static bool enqueue(bool configuration, const uint8_t *bytes, size_t size, uint64_t timestamp, void *context)
{
    (void)context;
    return projection_video_submit(configuration, bytes, size, timestamp, 0) != PROJECTION_VIDEO_FATAL;
}

static void update_video(launcher_t *launcher, const aa_state *next)
{
    const aa_state *previous = &launcher->state;
    bool replaced = previous->generation != next->generation || previous->stream_generation != next->stream_generation;
    bool live = next->stream_generation && next->phase == AA_PROJECTING && (next->streaming_roles & VIDEO_ROLE_MASK);
    if (replaced || !live || !next->focused)
        memset(launcher->held, 0, sizeof(launcher->held));
    else if (previous->contacts != next->contacts ||
             previous->width != next->width || previous->height != next->height)
        touch(NULL, launcher);
    if (launcher->live && (replaced || !live))
    {
        projection_video_session(false);
        launcher->stream = (androidauto_h264_t){ 0 };
        launcher->keyframe_after = 0;
    }
    if (live && (replaced || !launcher->live))
    {
        projection_video_source(next->generation, (uint32_t)next->stream_generation);
        projection_video_session(true);
    }
    if (replaced || launcher->live != live || previous->focused != next->focused)
        projection_video_focus(live && next->focused);
    launcher->live = live;
}
#endif

static void receive_event(launcher_t *launcher)
{
    aa_state next = { 0 };
    size_t length;
    uint64_t timestamp;
    int event = aa_client_next(launcher->events, &next, launcher->payload, AA_VIDEO_MAX, &length, &timestamp, 5);
    if (event < 0)
        launcher->failed = true;
    else if (event == AA_STATUS)
    {
        const uint32_t required = AA_CAP_VIDEO | AA_CAP_HMI | AA_CAP_STREAM_GUARD | AA_CAP_RELEASE;
        if (launcher->payload && (!next.hmi || (next.capabilities & required) != required))
        {
            launcher->failed = true;
            return;
        }
        bool sync = !launcher->ready || next.generation != launcher->state.generation;
        if (sync || (next.phase == AA_WAITING && launcher->state.phase != AA_WAITING))
        {
            launcher->display_sent = false;
            launcher->display_retry = 0;
        }
#ifdef PROJECTION_LOCAL_VIDEO
        if (launcher->payload)
            update_video(launcher, &next);
#endif
        if (sync || next.pairing != launcher->state.pairing)
            launcher->confirmed = 0;
        next.prompt[sizeof(next.prompt) - 1] = '\0';
        launcher->state = next;
        launcher->ready = true;
        if (sync)
            demo_launcher_sync_audio();
    }
#ifdef PROJECTION_LOCAL_VIDEO
    else if (event == AA_VIDEO && next.generation == launcher->state.generation &&
             next.stream_generation == launcher->state.stream_generation)
    {
        if (launcher->live && !androidauto_h264_submit(&launcher->stream, launcher->payload, length, timestamp, enqueue, NULL))
        {
            launcher->stream = (androidauto_h264_t){ 0 };
            keyframe(launcher);
        }
    }
#endif
}

static void present(launcher_t *launcher, demo_options_t *options)
{
    const aa_state *state = &launcher->state;
    unsigned contacts = demo_launcher_touch_limit();
    uint64_t now = projection_now_ms();
    if (launcher->ready && state->hmi && (!launcher->display_sent || contacts != launcher->advertised_contacts) &&
        now >= launcher->display_retry)
    {
        if (send_command(launcher, AA_DISPLAY, FRAME_WIDTH, FRAME_HEIGHT, options->fps, contacts) ||
            state->phase == AA_PROJECTING || state->phase == AA_NEGOTIATING)
        {
            launcher->advertised_contacts = contacts;
            launcher->display_sent = true;
        }
        else
            launcher->display_retry = now + 1000;
    }
    bool connected = state->phase == AA_PROJECTING;
    options->wireless = (state->capabilities & AA_CAP_WIRELESS) != 0;
    options->aa_channel = state->transport == 2 || (!state->transport && options->wireless);
    projection_track_t track = {
        .has_playing = connected,
        .playing = state->playing,
        .has_duration = state->duration_ms != 0,
        .duration_ms = state->duration_ms,
        .has_elapsed = state->elapsed_ms != 0 || state->duration_ms != 0,
        .elapsed_ms = state->elapsed_ms,
    };
    demo_phone_status_t phone = {
        .has_battery = connected && state->battery <= 100,
        .battery = state->battery,
        .has_signal = connected && state->signal != UINT32_MAX,
        .signal = state->signal,
        .has_call = connected && state->call <= 6,
        .call = state->call,
    };
    if (connected)
    {
        memcpy(track.title, state->title, sizeof(track.title) - 1);
        memcpy(track.artist, state->artist, sizeof(track.artist) - 1);
        memcpy(track.album, state->album, sizeof(track.album) - 1);
        memcpy(phone.call_summary, state->call_summary, sizeof(phone.call_summary) - 1);
    }
    demo_launcher_snapshot_t snapshot = {
        .androidauto = true,
        .wired = state->transport == 1,
        .session_ready = connected,
        .receiver.running = launcher->ready,
        .receiver.transport_connected = connected || state->phase == AA_NEGOTIATING || state->phase == AA_CONNECTING,
        .receiver.session_established = connected,
        .receiver_generation = state->generation,
        .projection_owner = state->focused ? PROJECTION_FOCUS_PHONE : PROJECTION_FOCUS_HOST,
        .track = &track,
        .phone = &phone,
        .passkey = -1,
        .pair_prompt = state->pairing && state->pairing != launcher->confirmed && state->prompt[0] ? state->prompt : NULL,
    };
#ifdef PROJECTION_LOCAL_VIDEO
    if (contacts > PROJECTION_TOUCH_CONTACTS)
        contacts = PROJECTION_TOUCH_CONTACTS;
    launcher->contacts = state->contacts < contacts ? state->contacts : contacts;
    demo_launcher_apply_layout();
    if (launcher->live && projection_video_needs_keyframe())
        keyframe(launcher);
    snapshot.receiver.video_ready = launcher->live;
    snapshot.receiver.input_ready = launcher->live && state->focused;
    snapshot.projection_visible = snapshot.receiver.input_ready && projection_video_visible();
    const demo_launcher_commands_t commands = {
        .set_projection = projection,
        .request_keyframe = keyframe,
        .send_touch = touch,
        .context = launcher,
        .touch_width = state->width ? state->width : FRAME_WIDTH,
        .touch_height = state->height ? state->height : FRAME_HEIGHT,
        .touch_limit = launcher->contacts,
    };
    demo_launcher_step(&commands, &snapshot);
#else
    demo_launcher_step(NULL, &snapshot);
#endif
}

static void disconnect_service(launcher_t *launcher)
{
#ifdef PROJECTION_LOCAL_VIDEO
    if (launcher->payload)
        update_video(launcher, &(aa_state){ 0 });
#endif
    aa_client_close(launcher->events);
    aa_client_close(launcher->control);
    *launcher = (launcher_t){ .payload = launcher->payload };
}

int main(int argc, char **argv)
{
    static const struct option arguments[] = {
        { "socket", required_argument, NULL, 's' },
        { "framebuffer", required_argument, NULL, 'f' },
        { "touch", required_argument, NULL, 't' },
        { "help", no_argument, NULL, 'h' },
        { 0 },
    };
    const char *path = AA_SOCKET_DEFAULT;
    demo_options_t options = {
        .managed_launcher = true,
        .directory = "/var/lib/carplay",
        .framebuffer = "/dev/fb0",
        .touch = "auto",
        .fps = FRAME_FPS,
        .wired = true,
        .aa_pair_display = true,
    };
    int option;
    while ((option = getopt_long(argc, argv, "h", arguments, NULL)) != -1)
    {
        switch (option)
        {
        case 's':
            path = optarg;
            break;
        case 'f':
            options.framebuffer = optarg;
            break;
        case 't':
            options.touch = optarg;
            break;
        case 'h':
            puts("androidauto-launcher [--socket PATH] [--framebuffer DEVICE] [--touch DEVICE]");
            return 0;
        default:
            return 2;
        }
    }
    if (optind != argc || path[0] != '/')
        return 2;
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    launcher_t launcher = { 0 };
    const demo_launcher_controls_t controls = {
        .key = key,
        .pair = pair,
        .confirm = confirm,
        .volume = volume,
        .mute = mute,
        .context = &launcher,
    };
    if (demo_launcher_open(&options, &controls) != PROJECTION_OK)
    {
        fprintf(stderr, "androidauto-launcher: framebuffer unavailable\n");
        demo_launcher_close();
        return 1;
    }
#ifdef PROJECTION_LOCAL_VIDEO
    launcher.payload = malloc(AA_VIDEO_MAX);
    if (!launcher.payload || demo_video_open(&options) != PROJECTION_OK)
    {
        fprintf(stderr, "androidauto-launcher: hardware video unavailable\n");
        free(launcher.payload);
        launcher.payload = NULL;
    }
    demo_launcher_set_video_ready(launcher.payload != NULL);
#endif
    uint64_t retry_at = 0;
    while (!stopping)
    {
        if (!launcher.events && projection_now_ms() >= retry_at)
        {
            launcher.events = aa_client_open(path);
            if (launcher.events)
                launcher.control = aa_client_open(path);
            launcher.failed = !launcher.control || aa_client_subscribe(launcher.events, launcher.payload != NULL) != 0;
        }
        if (launcher.events && !launcher.failed)
            receive_event(&launcher);
        if (launcher.failed)
        {
            disconnect_service(&launcher);
            retry_at = projection_now_ms() + 250;
        }
        present(&launcher, &options);
        if (!launcher.events)
            projection_sleep_ms(5);
    }
    disconnect_service(&launcher);
    demo_launcher_close();
#ifdef PROJECTION_LOCAL_VIDEO
    if (launcher.payload)
    {
        free(launcher.payload);
        return demo_video_close() != PROJECTION_OK;
    }
#endif
    return 0;
}

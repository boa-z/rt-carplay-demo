#define _GNU_SOURCE
#include "aa_runtime.h"
#include "projection_lock.h"
#include "rtaa/linux_socket.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t demo_stop;

static void stop(int signal_number)
{
    (void)signal_number;
    demo_stop = 1;
}

uint64_t aa_now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static int command_result(int result)
{
    switch (result)
    {
    case RTAA_OK:
        return 0;
    case RTAA_AGAIN:
        return -EAGAIN;
    case RTAA_ENOTSUP:
        return -ENOTSUP;
    case RTAA_ESTATE:
        return -ENOTCONN;
    case RTAA_EBOUNDS:
    case RTAA_EINVAL:
        return -EINVAL;
    default:
        return -EIO;
    }
}

static int dispatch(void *context, const aa_request *request)
{
    aa_runtime *runtime = context;
    aa_state *state = &runtime->state;
    rtaa_receiver *receiver = runtime->receiver;
    const int32_t *args = request->args;
    if (request->generation != state->generation)
        return -ESTALE;
    switch (request->command)
    {
    case AA_CONNECT:
        if (state->transport)
            return -EBUSY;
        if ((unsigned)args[0] >= AA_DISABLED)
            return -EINVAL;
        if ((args[0] == AA_USB && !(state->capabilities & AA_CAP_USB)) ||
            (args[0] == AA_WIRELESS && !(state->capabilities & AA_CAP_WIRELESS)))
            return -ENOTSUP;
        state->policy = args[0];
        state->phase = AA_WAITING;
        return 0;
    case AA_DISCONNECT:
        state->policy = AA_DISABLED;
        runtime->disconnect = true;
        state->phase = state->transport ? AA_CLOSING : AA_PAUSED;
        return 0;
    case AA_CONFIRM:
    case AA_DISCOVER:
        if (!(state->capabilities & AA_CAP_PAIR))
            return -ENOTSUP;
#ifdef AA_HAS_MANAGER
        if (runtime->manager)
        {
            if (request->command == AA_DISCOVER)
                return aa_manager_discover(runtime->manager) ? -EBUSY : 0;
            if ((unsigned)args[0] > 1)
                return -EINVAL;
            return aa_manager_confirm(runtime->manager, request->pairing, args[0]) ? -ESTALE : 0;
        }
#endif
        return -ENOTSUP;
    case AA_DISPLAY:
        if (!((args[0] == 800 && args[1] == 480) || (args[0] == 1280 && args[1] == 720) ||
              (args[0] == 1920 && args[1] == 1080)) ||
            (args[2] != 30 && args[2] != 60) ||
            (unsigned)args[3] > RTAA_MAX_TOUCH_CONTACTS)
            return -EINVAL;
        if (state->transport && (state->width != (unsigned)args[0] || state->height != (unsigned)args[1] ||
                                 state->fps != (unsigned)args[2] || state->contacts != (unsigned)args[3]))
            return -EBUSY;
        state->width = args[0];
        state->height = args[1];
        state->fps = args[2];
        state->contacts = args[3];
        return 0;
    case AA_VOLUME:
    case AA_MUTE:
#ifdef CARPLAY_ALSA
        if (!(state->capabilities & (request->command == AA_VOLUME ? AA_CAP_VOLUME : AA_CAP_MUTE)))
            return -ENOTSUP;
        if (request->command == AA_VOLUME)
        {
            if ((unsigned)args[0] > 100)
                return -EINVAL;
            demo_audio_set_local_volume(state->volume = args[0]);
        }
        else
        {
            if ((unsigned)args[0] > 1)
                return -EINVAL;
            state->muted = args[0];
            demo_audio_set_mic_muted(state->muted);
        }
        return 0;
#else
        return -ENOTSUP;
#endif
    }
    if (!receiver || state->state != RTAA_CONNECTED || runtime->disconnect)
        return -ENOTCONN;
    uint64_t now = aa_now_us();
    if (request->command == AA_RELEASE)
        return command_result(rtaa_receiver_release_input(receiver, now));
    if (state->phase != AA_PROJECTING || !state->focused)
        return -EAGAIN;
    switch (request->command)
    {
    case AA_KEYFRAME:
        return command_result(rtaa_receiver_request_keyframe(receiver));
    case AA_TOUCH:
        if ((unsigned)args[0] > 2 || (unsigned)args[1] >= state->contacts ||
            (unsigned)args[2] >= state->width || (unsigned)args[3] >= state->height)
            return -EINVAL;
        return command_result(rtaa_receiver_touch(receiver, args[0], args[1], args[2], args[3], now));
    case AA_KEY:
        if (args[0] <= 0 || (unsigned)args[1] > 1)
            return -EINVAL;
        return command_result(rtaa_receiver_key(receiver, args[0], args[1], now));
    case AA_ROTARY:
        return command_result(rtaa_receiver_rotary(receiver, args[0], now));
    default:
        return -EINVAL;
    }
}

void aa_runtime_step(aa_runtime *runtime)
{
    aa_state *state = &runtime->state;
    rtaa_snapshot snapshot;
    if (runtime->receiver && !rtaa_receiver_snapshot(runtime->receiver, &snapshot))
    {
        state->state = snapshot.state;
        state->error = snapshot.error;
        state->protocol_minor = snapshot.protocol_minor;
        state->configured_roles = snapshot.configured_roles;
        state->open_roles = snapshot.open_roles;
        state->streaming_roles = snapshot.streaming_roles;
        state->messages = snapshot.statistics.messages;
        state->video_bytes = snapshot.statistics.video_bytes;
        state->audio_bytes = snapshot.statistics.audio_bytes;
        state->microphone_bytes = snapshot.statistics.microphone_bytes;
        state->phase = snapshot.state >= RTAA_CLOSING ? AA_CLOSING : (snapshot.streaming_roles & (1u << RTAA_VIDEO)) ? AA_PROJECTING
                                                                                                                     : AA_NEGOTIATING;
    }
#ifdef AA_HAS_MANAGER
    if (runtime->manager)
    {
        state->pairing = aa_manager_prompt(runtime->manager, state->prompt);
        if (state->capabilities & AA_CAP_USB)
            state->usb_error = aa_manager_error(runtime->manager, AA_USB);
        if (state->capabilities & AA_CAP_WIRELESS)
            state->wireless_error = aa_manager_error(runtime->manager, AA_WIRELESS);
    }
#endif
    aa_ipc_step(runtime->ipc, state, dispatch, runtime);
}

static void reset_session(aa_state *state, int error)
{
    aa_phase phase = error ? AA_RECOVERING : AA_WAITING;
    *state = (aa_state){ .generation = state->generation + 1,
                         .version = AA_CLIENT_VERSION,
                         .policy = state->policy,
                         .phase = state->policy == AA_DISABLED ? AA_PAUSED : phase,
                         .capabilities = state->capabilities,
                         .error = error,
                         .width = state->width,
                         .height = state->height,
                         .fps = state->fps,
                         .contacts = state->contacts,
                         .volume = state->volume,
                         .muted = state->muted };
}

static void run(aa_runtime *runtime)
{
    aa_state *state = &runtime->state;
    rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    uint64_t retry = aa_now_us() + 500000;
    unsigned delay = 250;
    while (!demo_stop)
    {
        aa_runtime_step(runtime);
        usleep(10000);
        if (aa_now_us() < retry || demo_stop)
            continue;
        if (state->phase == AA_RECOVERING)
            state->phase = AA_WAITING;
        int kind = 0;
#ifdef AA_HAS_MANAGER
        if (runtime->manager)
            kind = aa_manager_poll(runtime->manager, state->policy, &runtime->transport, state->device);
#endif
        if (runtime->port && state->policy != AA_DISABLED)
        {
            int fd = aa_connect_local(runtime->port);
            if (fd < 0 || rtaa_linux_socket_adopt(&owner, fd, &runtime->transport))
            {
                if (fd >= 0)
                    close(fd);
                retry = aa_now_us() + 500000;
                continue;
            }
            strcpy(state->device, "localhost");
            kind = 3;
        }
        if (!kind)
            continue;
        if (kind < 0)
        {
            state->error = kind;
            state->policy = AA_DISABLED;
            state->phase = AA_PAUSED;
            continue;
        }
        runtime->disconnect = false;
        ++state->generation;
        state->transport = kind;
        state->phase = AA_CONNECTING;
        aa_runtime_step(runtime);
        int result = runtime->disconnect || demo_stop ? 0 : aa_runtime_session(runtime);
        if (runtime->transport.close)
            runtime->transport.close(runtime->transport.ctx);
        runtime->transport = (rtaa_transport){ 0 };
#ifdef AA_HAS_MANAGER
        if (runtime->manager)
        {
            int *recovery = aa_manager_recovery(runtime->manager);
            aa_manager_release(runtime->manager, recovery ? *recovery : 0);
        }
#endif
        if (!result || state->video_bytes)
            delay = 250;
        else if (delay < 4000)
            delay *= 2;
        reset_session(state, result);
        retry = aa_now_us() + delay * 1000;
    }
}

static bool parse(aa_runtime *runtime, int argc, char **argv)
{
    for (int index = 1; index < argc; ++index)
    {
        const char *option = argv[index];
        if (!strcmp(option, "--no-hfp"))
        {
            runtime->options.aa_hfp = false;
            continue;
        }
        if (!strcmp(option, "--discovery-info"))
        {
            runtime->options.aa_discovery_info = true;
            continue;
        }
        if (++index >= argc || !*argv[index])
            return false;
        const char *value = argv[index];
        if (!strcmp(option, "--socket"))
            runtime->path = value;
        else if (!strcmp(option, "--route"))
            runtime->route = value;
        else if (!strcmp(option, "--capture"))
            runtime->options.capture = strcmp(value, "off") ? value : NULL;
        else if (!strcmp(option, "--playback"))
            runtime->options.playback = value;
        else if (!strcmp(option, "--cert"))
            runtime->cert = value;
        else if (!strcmp(option, "--key"))
            runtime->key = value;
        else if (!strcmp(option, "--ca"))
            runtime->ca = value;
        else if (!strcmp(option, "--hostname"))
            runtime->hostname = value;
        else if (!strcmp(option, "--policy"))
        {
            static const char * const policies[] = { "auto", "usb", "wireless", "wireless-first" };
            unsigned policy = 0;
            while (policy < AA_DISABLED && strcmp(value, policies[policy])) ++policy;
            if (policy == AA_DISABLED)
                return false;
            runtime->state.policy = policy;
        }
        else if (!strcmp(option, "--loopback") || !strcmp(option, "--keycode"))
        {
            char *end;
            long number = strtol(value, &end, 10);
            if (*end || number < 1 || number > INT32_MAX)
                return false;
            if (!strcmp(option, "--loopback"))
            {
                if (number > 65535)
                    return false;
                runtime->port = number;
            }
            else
            {
                if (runtime->key_count >= 32)
                    return false;
                for (unsigned key = 0; key < runtime->key_count; ++key)
                    if (runtime->keys[key] == (unsigned)number)
                        return false;
                runtime->keys[runtime->key_count++] = number;
            }
        }
        else
            return false;
    }
    return !!runtime->port == !!runtime->hostname;
}

static int lock_socket_directory(const char *path)
{
    char directory[PATH_MAX];
    if (*path != '/' || strlen(path) >= sizeof(directory))
        return -1;
    strcpy(directory, path);
    *strrchr(directory, '/') = 0;
    if (mkdir(directory, 0700) && errno != EEXIST)
        return -1;
    int fd = open(directory, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    struct stat info;
    if (fd < 0)
        return -1;
    if (fstat(fd, &info) || info.st_uid != geteuid() || (info.st_mode & 077) || flock(fd, LOCK_EX | LOCK_NB))
    {
        close(fd);
        return -1;
    }
    if (!lstat(path, &info) && S_ISSOCK(info.st_mode) && info.st_uid == geteuid())
        unlink(path);
    return fd;
}

int main(int argc, char **argv)
{
    aa_runtime runtime = {
        .cert = "/etc/androidauto/client.crt",
        .key = "/etc/androidauto/client.key",
        .ca = "/etc/androidauto/gal-root.pem",
        .path = AA_SOCKET_DEFAULT,
        .route = "auto",
        .options = { .interface = "wlan0", .aa_listen = true, .aa_hfp = true, .capture = "auto", .playback = "auto" },
        .state = { .version = AA_CLIENT_VERSION, .width = 800, .height = 480, .fps = 30, .volume = 100,
                   .capabilities = AA_CAP_VIDEO | AA_CAP_INPUT | AA_CAP_WATCH | AA_CAP_HMI |
                                   AA_CAP_STREAM_GUARD | AA_CAP_RELEASE | AA_CAP_KEYFRAME },
    };
    if (!parse(&runtime, argc, argv))
    {
        fprintf(stderr, "usage: androidautod [--policy auto|usb|wireless|wireless-first] [--socket PATH] [--route ROUTE] [--capture PCM] [--playback PCM] [--no-hfp] [--discovery-info] [--keycode N] [--cert PATH --key PATH --ca PATH] [--loopback PORT --hostname NAME]\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    umask(077);
    if (getrandom(&runtime.state.generation, sizeof(uint64_t), 0) != sizeof(uint64_t))
        return 1;
    runtime.state.generation |= 1;
    int owner = -1;
    if (!strcmp(runtime.path, AA_SOCKET_DEFAULT) && (owner = lock_directory(default_state_directory)) < 0)
    {
        perror("androidautod projection owner");
        return 1;
    }
    int lock = lock_socket_directory(runtime.path);
    if (lock < 0 || !(runtime.ipc = aa_ipc_open(runtime.path)))
    {
        perror("androidautod control socket");
        return 1;
    }
    if (runtime.port)
        runtime.state.capabilities |= AA_CAP_LOOPBACK;
    for (unsigned index = 0; index < runtime.key_count; ++index)
        runtime.state.capabilities |= runtime.keys[index] == 65536 ? AA_CAP_ROTARY : AA_CAP_KEY;
#ifdef CARPLAY_ALSA
    if (runtime.options.playback && strcmp(runtime.options.playback, "off"))
        runtime.state.capabilities |= AA_CAP_AUDIO | AA_CAP_VOLUME;
    if (runtime.options.capture)
        runtime.state.capabilities |= AA_CAP_AUDIO | AA_CAP_MUTE;
#endif
#ifdef AA_HAS_MANAGER
    if (!runtime.port)
    {
#ifdef CARPLAY_USB
        runtime.state.capabilities |= AA_CAP_USB;
#else
        runtime.route = NULL;
#endif
#ifdef ANDROID_AUTO_WIRELESS
        runtime.options.aa_channel = 36;
        runtime.state.capabilities |= AA_CAP_WIRELESS | AA_CAP_PAIR;
#endif
        runtime.manager = aa_manager_create(&runtime.options, runtime.route);
        if (!runtime.manager)
        {
            aa_ipc_close(runtime.ipc);
            return 1;
        }
    }
#endif
    run(&runtime);
#ifdef AA_HAS_MANAGER
    aa_manager_destroy(runtime.manager);
#endif
    aa_ipc_close(runtime.ipc);
    close(lock);
    if (owner >= 0)
        close(owner);
    return 0;
}

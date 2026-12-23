#include <androidauto_client.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char * const policies[] = { "auto", "usb", "wireless", "wireless-first", "disabled" };

static void print_string(const char *value, size_t size)
{
    putchar('"');
    for (size_t index = 0; index < size && value[index]; ++index)
    {
        unsigned char byte = value[index];
        if (byte < 32 || byte == 127)
            printf("\\u%04x", (unsigned)byte);
        else
        {
            if (byte == '"' || byte == '\\')
                putchar('\\');
            putchar(byte);
        }
    }
    putchar('"');
}

static int print_status(const aa_state *state)
{
    static const char * const phases[] = { "waiting", "connecting", "negotiating", "projecting", "closing", "recovering", "paused" };
    static const char * const transports[] = { "idle", "usb", "wireless", "loopback" };
    printf("{\"version\":%" PRIu32 ",\"generation\":%" PRIu64 ",\"stream_generation\":%" PRIu64 ",\"pairing\":%" PRIu64,
           state->version, state->generation, state->stream_generation, state->pairing);
    printf(",\"phase_name\":\"%s\",\"policy_name\":\"%s\",\"transport_name\":\"%s\"",
           state->phase <= AA_PAUSED ? phases[state->phase] : "unknown",
           state->policy <= AA_DISABLED ? policies[state->policy] : "unknown",
           state->transport <= 3 ? transports[state->transport] : "unknown");
#define NUMBER(field, format) printf(",\"" #field "\":" format, state->field)
#define UINT_FIELD(field)     NUMBER(field, "%" PRIu32)
#define TEXT_FIELD(field)                                 \
    do                                                    \
    {                                                     \
        printf(",\"" #field "\":");                       \
        print_string(state->field, sizeof(state->field)); \
    } while (0)
    UINT_FIELD(phase);
    UINT_FIELD(policy);
    UINT_FIELD(transport);
    UINT_FIELD(capabilities);
    UINT_FIELD(state);
    NUMBER(error, "%" PRId32);
    NUMBER(usb_error, "%" PRId32);
    NUMBER(wireless_error, "%" PRId32);
    UINT_FIELD(protocol_minor);
    UINT_FIELD(configured_roles);
    UINT_FIELD(open_roles);
    UINT_FIELD(streaming_roles);
    NUMBER(messages, "%" PRIu64);
    NUMBER(video_bytes, "%" PRIu64);
    NUMBER(audio_bytes, "%" PRIu64);
    NUMBER(microphone_bytes, "%" PRIu64);
    NUMBER(drops, "%" PRIu64);
    UINT_FIELD(width);
    UINT_FIELD(height);
    UINT_FIELD(fps);
    UINT_FIELD(contacts);
    UINT_FIELD(focused);
    UINT_FIELD(volume);
    UINT_FIELD(muted);
    UINT_FIELD(playing);
    UINT_FIELD(duration_ms);
    UINT_FIELD(elapsed_ms);
    UINT_FIELD(call);
    UINT_FIELD(battery);
    UINT_FIELD(signal);
    TEXT_FIELD(device);
    TEXT_FIELD(prompt);
    TEXT_FIELD(title);
    TEXT_FIELD(artist);
    TEXT_FIELD(album);
    TEXT_FIELD(call_summary);
#undef TEXT_FIELD
#undef UINT_FIELD
#undef NUMBER
    puts("}");
    return fflush(stdout) || ferror(stdout);
}

static int parse_command(int count, char **words, aa_request *request)
{
    static const struct
    {
        const char *name;
        aa_command command;
        int count;
        int32_t maximum[4];
    } commands[] = {
        { "disconnect", AA_DISCONNECT, 0, { 0 } },
        { "discover", AA_DISCOVER, 0, { 0 } },
        { "pair", AA_CONFIRM, 0, { 0 } },
        { "keyframe", AA_KEYFRAME, 0, { 0 } },
        { "touch", AA_TOUCH, 4, { 2, UINT16_MAX, UINT16_MAX, UINT16_MAX } },
        { "key", AA_KEY, 2, { INT32_MAX, 1 } },
        { "rotary", AA_ROTARY, 1, { INT32_MAX } },
        { "display", AA_DISPLAY, 4, { 1920, 1080, 60, AA_CLIENT_MAX_CONTACTS } },
        { "volume", AA_VOLUME, 1, { 100 } },
        { "mute", AA_MUTE, 1, { 1 } },
        { "release", AA_RELEASE, 0, { 0 } },
    };
    if (!count)
        return -1;
    if (count == 1 && (!strcmp(words[0], "status") || !strcmp(words[0], "watch")))
        return 0;
    if (!strcmp(words[0], "connect") && count <= 2)
    {
        request->command = AA_CONNECT;
        for (int policy = AA_AUTO; policy <= AA_WIRELESS_FIRST; ++policy)
            if (count == 1 || !strcmp(words[1], policies[policy]))
            {
                request->args[0] = policy;
                return 0;
            }
        return -1;
    }
    for (size_t index = 0; index < sizeof(commands) / sizeof(commands[0]); ++index)
    {
        if (strcmp(words[0], commands[index].name) || count != commands[index].count + 1)
            continue;
        request->command = commands[index].command;
        for (int arg = 0; arg < count - 1; ++arg)
        {
            char *end;
            errno = 0;
            long value = strtol(words[arg + 1], &end, 10);
            if (errno || end == words[arg + 1] || *end || value > commands[index].maximum[arg] ||
                value < (request->command == AA_ROTARY ? INT32_MIN : 0))
                return -1;
            request->args[arg] = (int32_t)value;
        }
        if (request->command == AA_DISPLAY)
        {
            int width = request->args[0], height = request->args[1], fps = request->args[2];
            if ((fps != 30 && fps != 60) ||
                !((width == 800 && height == 480) || (width == 1280 && height == 720) ||
                  (width == 1920 && height == 1080)))
                return -1;
        }
        return 0;
    }
    return -1;
}

static int confirm(const aa_state *state, aa_request *request)
{
    if (!state->pairing || !state->prompt[0])
    {
        fprintf(stderr, "No pending pairing prompt.\n");
        return 1;
    }
    fprintf(stderr, "%.*s\nType yes to accept or no to reject: ", (int)sizeof(state->prompt), state->prompt);
    fflush(stderr);
    char answer[16];
    if (!fgets(answer, sizeof(answer), stdin) || (strcmp(answer, "yes\n") && strcmp(answer, "no\n")))
    {
        fprintf(stderr, "Pairing cancelled.\n");
        return 1;
    }
    request->pairing = state->pairing;
    request->args[0] = !strcmp(answer, "yes\n");
    return 0;
}

static int run(const char *path, int watch, aa_request *request)
{
    aa_client *reader = aa_client_open(path);
    if (!reader || aa_client_subscribe(reader, 0))
    {
        perror("androidautoctl subscribe");
        aa_client_close(reader);
        return 1;
    }
    aa_state state;
    int timeout = 2000;
    do
    {
        int event = aa_client_next(reader, &state, NULL, 0, NULL, NULL, timeout);
        if (event != AA_STATUS)
        {
            if (event >= 0)
                errno = event ? EPROTO : ETIMEDOUT;
            perror("androidautoctl status");
            aa_client_close(reader);
            return 1;
        }
        if (!request->command && print_status(&state))
        {
            aa_client_close(reader);
            return 1;
        }
        timeout = -1;
    } while (watch);
    aa_client_close(reader);
    if (!request->command)
        return 0;
    request->generation = state.generation;
    request->stream_generation = state.stream_generation;
    if (request->command == AA_CONFIRM && confirm(&state, request))
        return 1;
    aa_client *writer = aa_client_open(path);
    int failed = !writer || aa_client_send(writer, request);
    if (failed)
        perror("androidautoctl command");
    aa_client_close(writer);
    return failed;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version"))
    {
        printf("androidautoctl IPC %d\n", AA_CLIENT_VERSION);
        return 0;
    }
    const char *path = NULL;
    int first = 1;
    if (argc >= 3 && !strcmp(argv[1], "--socket"))
    {
        path = argv[2];
        first = 3;
    }
    aa_request request = { 0 };
    if (parse_command(argc - first, argv + first, &request))
    {
        fprintf(stderr, "Usage: androidautoctl --version | [--socket PATH] COMMAND\n"
                        "  status | watch | pair | discover | disconnect | keyframe | release\n"
                        "  connect [auto|usb|wireless|wireless-first]\n"
                        "  volume 0..100 (playback) | mute 0|1 (microphone) | rotary DELTA\n"
                        "  display WIDTH HEIGHT FPS CONTACTS (before negotiation)\n"
                        "    800x480, 1280x720 or 1920x1080, 30 or 60 fps, 0..%d contacts\n"
                        "  key CODE 0|1 | touch ACTION ID X Y (0 down, 1 up, 2 move)\n"
                        "  Diagnostic input requires a free HMI and is released on exit.\n",
                AA_CLIENT_MAX_CONTACTS);
        return 2;
    }
    return run(path, !strcmp(argv[first], "watch"), &request);
}

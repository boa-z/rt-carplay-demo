#include "carplay_client.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(FILE *output)
{
    fputs("Usage: carplayctl [--state-dir DIR] COMMAND\n"
          "  version | caps | status | watch | pair | confirm ID yes|no\n"
          "  display WIDTH HEIGHT FPS SLOTS | projection 0|1 | appearance MODE UI_NIGHT MAP_NIGHT\n"
          "  touch X0 Y0 DOWN0 X1 Y1 DOWN1 | release | keyframe | volume 0..100 | mute 0|1\n",
          output);
}

static bool number(const char *text, uint64_t *value)
{
    if (!*text || strspn(text, "0123456789") != strlen(text))
        return false;
    errno = 0;
    *value = strtoull(text, NULL, 10);
    return errno == 0;
}

static bool parse(int count, char **words, cp_request *request)
{
    static const struct
    {
        const char *name;
        cp_command command;
        int arguments;
        unsigned limits[6];
    } commands[] = {
        { "status", 0, 0, { 0 } },
        { "watch", 0, 0, { 0 } },
        { "version", 0, 0, { 0 } },
        { "caps", 0, 0, { 0 } },
        { "display", CP_DISPLAY, 4, { 65535, 65535, 60, CP_TOUCH_CONTACTS } },
        { "projection", CP_PROJECTION, 1, { 1 } },
        { "appearance", CP_APPEARANCE, 3, { 2, 1, 1 } },
        { "touch", CP_TOUCH, 6, { 65535, 65535, 1, 65535, 65535, 1 } },
        { "release", CP_RELEASE, 0, { 0 } },
        { "keyframe", CP_KEYFRAME, 0, { 0 } },
        { "pair", CP_PAIR, 0, { 0 } },
        { "volume", CP_VOLUME, 1, { 100 } },
        { "mute", CP_MUTE, 1, { 1 } },
    };
    if (count == 3 && !strcmp(words[0], "confirm"))
    {
        request->command = CP_CONFIRM;
        request->args[0] = !strcmp(words[2], "yes");
        return number(words[1], &request->pairing) && request->pairing &&
               (request->args[0] || !strcmp(words[2], "no"));
    }
    for (size_t index = 0; index < sizeof(commands) / sizeof(commands[0]); ++index)
    {
        if (count != commands[index].arguments + 1 || strcmp(words[0], commands[index].name))
            continue;
        request->command = commands[index].command;
        for (int arg = 0; arg < count - 1; ++arg)
        {
            uint64_t value;
            if (!number(words[arg + 1], &value) || value > commands[index].limits[arg])
                return false;
            request->args[arg] = (uint32_t)value;
        }
        return request->command != CP_DISPLAY || (request->args[0] && request->args[1] &&
                                                  (request->args[2] == 30 || request->args[2] == 60));
    }
    return false;
}

static void print_state(const cp_state *state)
{
    printf("session=%" PRIu64 " stream=%u flags=%u owner=%u display=%ux%u@%u host_ui=%" PRIu64 " pairing=%" PRIu64 "\n",
           state->session, state->stream, state->flags, state->owner, state->width, state->height, state->fps,
           state->host_ui, state->pairing);
    fflush(stdout);
}

static int run(cp_client *client, const char *verb, cp_request *request)
{
    if (!strcmp(verb, "version"))
    {
        printf("VERSION %d STATE 1 CPV1\n", CP_CLIENT_VERSION);
        return CP_OK;
    }
    if (!strcmp(verb, "caps"))
    {
        printf("CAPS %d %u\n", CP_CLIENT_VERSION, cp_client_capabilities(client));
        return CP_OK;
    }
    cp_state state;
    if (!strcmp(verb, "watch"))
    {
        int result = cp_client_watch(client);
        if (result != CP_OK)
            return result;
        while ((result = cp_client_next(client, &state, -1)) == 1)
            print_state(&state);
        return result;
    }
    if (request->command)
    {
        int result = cp_client_claim(client, true);
        if (result != CP_OK)
            return result;
    }
    int result = cp_client_status(client, &state);
    if (result != CP_OK)
        return result;
    if (!request->command)
    {
        print_state(&state);
        return CP_OK;
    }
    request->session = state.session;
    request->stream = state.stream;
    return cp_client_send(client, request);
}

int main(int argc, char **argv)
{
    int first = 1;
    const char *directory = NULL;
    if (argc >= 3 && !strcmp(argv[1], "--state-dir"))
    {
        directory = argv[2];
        first = 3;
    }
    if (argc == first + 1 && !strcmp(argv[first], "--help"))
    {
        usage(stdout);
        return 0;
    }
    cp_request request = { 0 };
    if (!parse(argc - first, argv + first, &request))
    {
        usage(stderr);
        return 2;
    }
    cp_client *client = cp_client_open(directory);
    if (!client)
    {
        perror("carplayctl open");
        return 1;
    }
    int result = run(client, argv[first], &request);
    cp_client_close(client);
    if (result != CP_OK)
        fprintf(stderr, "carplayctl %s failed (%d)\n", argv[first], result);
    return result == CP_OK ? 0 : 1;
}

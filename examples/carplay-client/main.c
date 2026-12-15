#include <carplay_client.h>
#include <inttypes.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc > 2)
    {
        fprintf(stderr, "Usage: carplay-client-example [STATE_DIRECTORY]\n");
        return 2;
    }
    cp_client *client = cp_client_open(argc == 2 ? argv[1] : CP_STATE_DIRECTORY);
    if (!client)
    {
        perror("cp_client_open");
        return 1;
    }
    cp_state state;
    int result = cp_client_status(client, &state);
    if (result < 0)
        perror("cp_client_status");
    else
        printf("session=%" PRIu64 " stream=%" PRIu32 " flags=%" PRIx32 " capabilities=%" PRIx32 "\n",
               state.session, state.stream, state.flags, cp_client_capabilities(client));
    cp_client_close(client);
    return result < 0;
}

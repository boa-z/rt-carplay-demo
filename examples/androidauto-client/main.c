#include <androidauto_client.h>
#include <inttypes.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc > 2)
    {
        fprintf(stderr, "Usage: androidauto-client-example [SOCKET]\n");
        return 2;
    }
    aa_client *client = aa_client_open(argc == 2 ? argv[1] : NULL);
    if (!client)
    {
        perror("aa_client_open");
        return 1;
    }
    if (aa_client_subscribe(client, 0))
    {
        perror("aa_client_subscribe");
        aa_client_close(client);
        return 1;
    }
    aa_state state;
    int event = aa_client_next(client, &state, NULL, 0, NULL, NULL, 2000);
    if (event < 0)
        perror("aa_client_next");
    else if (event != AA_STATUS)
        fprintf(stderr, "No status received.\n");
    else
        printf("generation=%" PRIu64 " phase=%" PRIu32 " transport=%" PRIu32 " device=%.*s\n",
               state.generation, state.phase, state.transport, (int)sizeof(state.device), state.device);
    aa_client_close(client);
    return event != AA_STATUS;
}

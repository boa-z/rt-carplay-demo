#include "aa_status.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    const char *path = argc == 2 ? argv[1] : getenv("RTAA_STATUS_SOCKET");
    if (argc > 2 || !path || !*path)
    {
        fprintf(stderr, "Usage: aa-status [/absolute/socket] (default: RTAA_STATUS_SOCKET)\n");
        return 2;
    }
    aa_status_v1 status;
    if (aa_status_read_v1(path, &status))
    {
        perror("aa-status");
        return 1;
    }
    printf("{\"version\":%d,\"state\":%" PRIu32 ",\"error\":%" PRId32 ",\"protocol_minor\":%" PRIu32
           ",\"configured_roles\":%" PRIu32 ",\"open_roles\":%" PRIu32 ",\"streaming_roles\":%" PRIu32
           ",\"messages\":%" PRIu64 ",\"video_bytes\":%" PRIu64 ",\"audio_bytes\":%" PRIu64
           ",\"microphone_bytes\":%" PRIu64 ",\"acks\":%" PRIu64 ",\"errors\":%" PRIu64 "}\n",
           AA_STATUS_VERSION, status.state, status.error, status.protocol_minor, status.configured_roles,
           status.open_roles, status.streaming_roles, status.messages, status.video_bytes,
           status.audio_bytes, status.microphone_bytes, status.acks, status.errors);
    return 0;
}

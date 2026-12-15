#ifndef AA_STATUS_H
#define AA_STATUS_H

#include <stdint.h>

#define AA_STATUS_VERSION 1

typedef struct
{
    uint32_t state;
    int32_t error;
    uint32_t protocol_minor, configured_roles, open_roles, streaming_roles;
    uint64_t messages, video_bytes, audio_bytes, microphone_bytes, acks, errors;
} aa_status_v1;

#ifdef __cplusplus
extern "C"
{
#endif
int aa_status_read_v1(const char *socket_path, aa_status_v1 *out);
#ifdef __cplusplus
}
#endif
#endif

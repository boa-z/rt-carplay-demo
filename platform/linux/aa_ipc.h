#pragma once
#include "androidauto_client.h"
typedef struct aa_ipc aa_ipc;
typedef int (*aa_dispatch)(void *ctx, const aa_request *request);
aa_ipc *aa_ipc_open(const char *path);
void aa_ipc_close(aa_ipc *ipc);
void aa_ipc_publish(aa_ipc *ipc, const aa_state *state);
void aa_ipc_step(aa_ipc *ipc, const aa_state *state, aa_dispatch dispatch, void *ctx);
int aa_ipc_video(aa_ipc *ipc, uint64_t generation, uint64_t stream_generation,
                 const void *bytes, size_t length, uint64_t timestamp_us);

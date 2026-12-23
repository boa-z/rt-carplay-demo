#pragma once
#include "aa_ipc.h"
#include "aa_manager.h"
#include "rtaa/receiver.h"

typedef struct
{
    demo_options_t options;
    const char *cert, *key, *ca, *hostname, *route, *path;
    unsigned port;
    aa_ipc *ipc;
    aa_manager *manager;
    aa_state state;
    rtaa_transport transport;
    rtaa_receiver *receiver;
    uint32_t keys[32];
    unsigned key_count;
    bool disconnect;
} aa_runtime;

int aa_runtime_session(aa_runtime *runtime);
void aa_runtime_step(aa_runtime *runtime);
uint64_t aa_now_us(void);
int aa_connect_local(unsigned port);

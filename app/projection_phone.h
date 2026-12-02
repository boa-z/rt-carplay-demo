#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    char carrier[65];
    uint16_t battery;
    uint32_t signal;
    uint8_t charging, call;
    bool has_battery, has_signal, has_charging, has_call, airplane;
    char call_summary[96];
} demo_phone_status_t;

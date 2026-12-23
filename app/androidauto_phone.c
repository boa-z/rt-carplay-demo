#include "androidauto_phone.h"
#include <stdio.h>

void androidauto_phone_update(demo_phone_status_t *phone, const rtaa_phone_status *value)
{
    static const char * const states[] = {
        "Unknown call", "Call active", "Call on hold", "Inactive call", "Ringing", "Conference call", "Muted call"
    };
    if (value->has_signal_strength)
    {
        phone->has_signal = true;
        phone->signal = value->signal_strength;
    }
    if (!value->calls_count)
    {
        phone->has_call = false;
        phone->call = 0;
        snprintf(phone->call_summary, sizeof(phone->call_summary), "No active call");
        return;
    }
    size_t used = 0;
    phone->has_call = value->calls[0].state <= 6;
    phone->call = phone->has_call ? value->calls[0].state : 0;
    for (size_t index = 0; index < value->calls_count; ++index)
    {
        uint32_t state = value->calls[index].state;
        const char *label = state < sizeof(states) / sizeof(states[0]) ? states[state] : states[0];
        int written = snprintf(phone->call_summary + used, sizeof(phone->call_summary) - used, "%s%s", index ? " / " : "", label);
        if (written < 0 || (size_t)written >= sizeof(phone->call_summary) - used)
            break;
        used += (size_t)written;
    }
}

void androidauto_phone_reset(demo_phone_status_t *phone)
{
    phone->has_signal = false;
    phone->has_call = false;
    phone->call = 0;
    phone->signal = 0;
    phone->call_summary[0] = '\0';
}

void androidauto_phone_battery(demo_phone_status_t *phone, const rtaa_battery_status *value)
{
    if (value->has_level)
    {
        phone->battery = (uint16_t)value->level;
        phone->has_battery = true;
    }
}

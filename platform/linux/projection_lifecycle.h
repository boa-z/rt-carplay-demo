#pragma once

#include <stdbool.h>

typedef enum
{
    PROJECTION_IDLE,
    PROJECTION_USB,
    PROJECTION_WIRELESS
} projection_transport;

static inline projection_transport projection_select(projection_transport active, bool usb_ready,
                                                     bool wireless_ready, bool wireless_first)
{
    if (active != PROJECTION_IDLE)
        return active;
    if (usb_ready && (!wireless_ready || !wireless_first))
        return PROJECTION_USB;
    return wireless_ready ? PROJECTION_WIRELESS : PROJECTION_IDLE;
}

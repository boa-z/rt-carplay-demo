#pragma once
#include "rtaa/core.h"

static inline int androidauto_aoa_start(rtaa_aoa *accessory, const rtaa_usb_control *control,
                                        const char *serial, uint64_t now)
{
    const char *identity[] = { "Android", "Android Auto", "Android Auto", "2.0.1",
                               "https://github.com/boa-z/rt-androidauto", serial };
    return rtaa_aoa_begin(accessory, control, identity, now);
}

#pragma once

#include "projection_phone.h"
#include "rtaa/receiver.h"

void androidauto_phone_update(demo_phone_status_t *phone, const rtaa_phone_status *value);
void androidauto_phone_reset(demo_phone_status_t *phone);
void androidauto_phone_battery(demo_phone_status_t *phone, const rtaa_battery_status *value);

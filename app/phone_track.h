/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "rtcp/receiver.h"
#include "projection_track.h"

typedef projection_track_t carplay_phone_track_t;

void carplay_phone_track_update(carplay_phone_track_t *track,
                                const rtcp_now_playing_details_t *update,
                                bool artwork_has_transfer_lifecycle);

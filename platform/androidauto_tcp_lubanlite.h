#pragma once

#include "projection_track.h"

bool androidauto_tcp_track_snapshot(projection_track_t *track);

#if defined(RTCARPLAY_TOUCH_PANEL) && defined(RTCARPLAY_SINGLE_SCREEN_FUSION)
#include "fusion_display.h"
bool androidauto_tcp_touch(carplay_fusion_touch_t action);
#endif

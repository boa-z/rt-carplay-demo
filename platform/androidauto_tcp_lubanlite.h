#pragma once

#include "projection_track.h"
#include "projection_phone.h"

bool androidauto_phone_snapshot(projection_track_t *track, demo_phone_status_t *phone, bool *wired);

#ifdef PROJECTION_RTTHREAD_AA_WIRELESS
bool androidauto_projection_running(void);
bool androidauto_projection_stopping(void);
int androidauto_projection_result(void);
int androidauto_projection_select(bool wireless);
void androidauto_projection_stop(void);
#endif

#if defined(RTCARPLAY_TOUCH_PANEL) && defined(RTCARPLAY_SINGLE_SCREEN_FUSION)
#include "fusion_display.h"
bool androidauto_tcp_touch(carplay_fusion_touch_t action);
#endif

#pragma once

#include "projection_track.h"
#include "rtaa/receiver.h"

void androidauto_track_metadata(projection_track_t *track, const rtaa_media_metadata *value);
void androidauto_track_status(projection_track_t *track, const rtaa_media_status *value);

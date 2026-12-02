#include "androidauto_track.h"

void androidauto_track_metadata(projection_track_t *track, const rtaa_media_metadata *value)
{
    const projection_track_update_t update = {
        .title = value->has_title ? value->title : NULL,
        .artist = value->has_artist ? value->artist : NULL,
        .album = value->has_album ? value->album : NULL,
    };
    projection_track_update(track, &update, false);
}

void androidauto_track_status(projection_track_t *track, const rtaa_media_status *value)
{
    if (value->has_state)
    {
        track->has_playing = value->state >= 1 && value->state <= 3;
        track->playing = value->state == 2;
    }
    if (value->has_position_seconds)
    {
        track->has_elapsed = value->position_seconds <= UINT32_MAX / 1000;
        track->elapsed_ms = track->has_elapsed ? value->position_seconds * 1000 : 0;
    }
}

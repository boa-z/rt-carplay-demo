/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "phone_track.h"

void carplay_phone_track_update(carplay_phone_track_t *track,
                                const rtcp_now_playing_details_t *update,
                                bool artwork_has_transfer_lifecycle)
{
    const projection_track_update_t delta = {
        .invalidated = update->invalidated,
        .title = update->item.title,
        .artist = update->item.artist,
        .album = update->item.album,
        .has_playing = update->item.has_playing,
        .playing = update->item.playing,
        .has_duration = update->has_duration,
        .duration_ms = update->duration_ms,
        .has_elapsed = update->has_elapsed,
        .elapsed_ms = update->elapsed_ms,
    };
    projection_track_update(track, &delta, artwork_has_transfer_lifecycle);
}

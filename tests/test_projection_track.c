#include "androidauto_track.h"
#include "androidauto_phone.h"
#include "phone_track.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    projection_track_t track = { 0 };
    rtcp_now_playing_details_t previous = {
        .item = { .title = "First", .artist = "Artist", .has_playing = true, .playing = true },
        .has_duration = true,
        .duration_ms = 120000,
    };
    carplay_phone_track_update(&track, &previous, true);
    track.artwork_revision = 7;
    previous.item.title = "Renamed";
    carplay_phone_track_update(&track, &previous, true);
    assert(track.artwork_revision == 7 && track.duration_ms == 120000);
    previous.invalidated = true;
    carplay_phone_track_update(&track, &previous, true);
    assert(!track.has_playing && !track.artwork_revision && !track.has_duration && !*track.artist);

    rtaa_media_metadata metadata = { .has_title = true, .has_artist = true, .artist = "Artist 2" };
    memset(metadata.title, 'x', 127);
    memcpy(metadata.title + 127, "\xe6\x9b\xb2", 4);
    androidauto_track_metadata(&track, &metadata);
    assert(strlen(track.title) == 127 && !strcmp(track.artist, "Artist 2"));
    rtaa_media_status status = { .has_state = true, .state = 2, .has_position_seconds = true, .position_seconds = 10 };
    androidauto_track_status(&track, &status);
    androidauto_track_metadata(&track, &metadata);
    assert(track.has_playing && track.playing && track.has_elapsed && track.elapsed_ms == 10000);
    metadata.has_title = false;
    metadata.artist[0] = '\0';
    androidauto_track_metadata(&track, &metadata);
    assert(!*track.artist && track.has_elapsed && *track.title);
    status.state = 0;
    status.position_seconds = UINT32_MAX;
    androidauto_track_status(&track, &status);
    assert(!track.has_playing && !track.playing && !track.has_elapsed);
    demo_phone_status_t phone = { 0 };
    androidauto_phone_battery(&phone, &(rtaa_battery_status){ .has_level = true, .level = 0 });
    rtaa_phone_status calls = { .calls_count = 2, .calls = { { .state = 4 }, { .state = 2 } }, .has_signal_strength = true, .signal_strength = 300 };
    androidauto_phone_update(&phone, &calls);
    assert(!strcmp(phone.call_summary, "Ringing / Call on hold") && phone.signal == 300);
    androidauto_phone_update(&phone, &(rtaa_phone_status){ 0 });
    assert(!strcmp(phone.call_summary, "No active call") && phone.has_signal);
    androidauto_phone_reset(&phone);
    assert(!*phone.call_summary && !phone.has_signal && phone.has_battery && phone.battery == 0);
    return 0;
}

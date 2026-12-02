#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    char title[129], artist[129], album[129];
    bool has_playing, playing;
    bool has_duration, has_elapsed;
    uint32_t duration_ms, elapsed_ms;
    uint32_t artwork_revision;
} projection_track_t;

typedef struct
{
    const char *title, *artist, *album;
    bool invalidated, has_playing, playing, has_duration, has_elapsed;
    uint32_t duration_ms, elapsed_ms;
} projection_track_update_t;

void projection_track_update(projection_track_t *track, const projection_track_update_t *update,
                             bool artwork_has_transfer_lifecycle);

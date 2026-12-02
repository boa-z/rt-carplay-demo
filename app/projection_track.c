#include "projection_track.h"
#include <string.h>

static void copy_text(char *out, size_t capacity, const char *text)
{
    size_t length = strlen(text);
    if (length >= capacity)
    {
        length = capacity - 1;
        while (length && ((unsigned char)text[length] & 0xc0) == 0x80)
            --length;
    }
    memcpy(out, text, length);
    out[length] = '\0';
}

void projection_track_update(projection_track_t *track, const projection_track_update_t *update,
                             bool artwork_has_transfer_lifecycle)
{
    if (update->invalidated)
    {
        *track = (projection_track_t){ 0 };
        return;
    }
    if (update->title)
    {
        char title[sizeof(track->title)];
        copy_text(title, sizeof(title), update->title);
        if (strcmp(track->title, title))
        {
            track->has_duration = false;
            track->has_elapsed = false;
            if (!artwork_has_transfer_lifecycle || !*title)
                track->artwork_revision = 0;
            strcpy(track->title, title);
        }
    }
    if (update->artist)
        copy_text(track->artist, sizeof(track->artist), update->artist);
    if (update->album)
        copy_text(track->album, sizeof(track->album), update->album);
    if (update->has_playing)
    {
        track->has_playing = true;
        track->playing = update->playing;
    }
    if (update->has_duration)
    {
        track->has_duration = true;
        track->duration_ms = update->duration_ms;
    }
    if (update->has_elapsed)
    {
        track->has_elapsed = true;
        track->elapsed_ms = update->elapsed_ms;
    }
}

#pragma once

#include <gio/gio.h>
#include <stdbool.h>

typedef struct
{
    GDBusConnection *bus;
    const char *owner;
    GVariant *original;
    guint agent, watch, pcm_watch;
    bool registered, accepting, released;
    bool display;
    bool hfp, window_open;
    const char *directory;
    char *request, *approved, *declined;
    char prompt[160];
    GDBusMethodInvocation *pending;
    gint64 expires;
} aa_pairing;

bool aa_pair_prepare(aa_pairing *pairing);
bool aa_pair_open(aa_pairing *pairing);
bool aa_pair_ready(aa_pairing *pairing);
bool aa_pair_window(aa_pairing *pairing, bool open);
void aa_pair_poll(aa_pairing *pairing);
void aa_pair_confirm(aa_pairing *pairing, bool accept);
void aa_pair_close(aa_pairing *pairing);
bool aa_pair_restore(aa_pairing *pairing, bool keep_power);
void aa_pair_power_off(GDBusConnection *bus, const char *owner);

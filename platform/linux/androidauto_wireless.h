#ifndef DEMO_ANDROID_AUTO_WIRELESS_H
#define DEMO_ANDROID_AUTO_WIRELESS_H

#include "linux_demo.h"
#include "androidauto_pair.h"
#include "rtaa/wireless.h"
#include <dirent.h>
#include <gio/gio.h>
#include <sys/types.h>

typedef struct
{
    char directory[64], bssid[18], ssid[33], key[33];
    pid_t hostapd, dhcp, bluealsa;
    DIR *directory_lock;
    bool assigned, hfp_required;
    const char *interface;
    uint16_t frequency;
    rtaa_wireless_config config;
    GDBusConnection *power_bus;
    char *power_owner;
    aa_pairing *pairing;
} demo_aa_ap;

int demo_aa_ap_start(demo_aa_ap *ap, const demo_options_t *options);
bool demo_aa_ap_alive(demo_aa_ap *ap);
void demo_aa_ap_stop(demo_aa_ap *ap);
int demo_aa_wireless_open(demo_aa_ap *ap, const demo_options_t *options);
void demo_aa_wireless_close(demo_aa_ap *ap);
int demo_aa_listen(const rtaa_wireless_config *config, const char *interface);
int demo_aa_exchange(int listener, int rfcomm, demo_aa_ap *ap);

#endif

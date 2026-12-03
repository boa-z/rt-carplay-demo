#ifndef ANDROIDAUTO_WIRELESS_LUBANLITE_H
#define ANDROIDAUTO_WIRELESS_LUBANLITE_H

#include "rtaa/lwip_socket.h"

enum
{
    AA_WIFI_IDLE,
    AA_WIFI_AP,
    AA_WIFI_PAIR,
    AA_WIFI_WPP,
    AA_WIFI_TCP,
    AA_WIFI_PROJECTION
};

int androidauto_wireless_open(rtaa_lwip_socket *owner, rtaa_transport *out, bool (*running)(void), uint8_t channel, bool versioned);
void androidauto_wireless_close(void);
int androidauto_wireless_phase(void);
void androidauto_wireless_pairing_reply(uint32_t request, bool accept);

#endif

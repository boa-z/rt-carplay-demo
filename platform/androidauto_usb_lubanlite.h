#pragma once
#include "rtaa/core.h"

typedef struct
{
    uint8_t bus, hub, port;
} androidauto_usb_route_t;

int androidauto_usb_open(androidauto_usb_route_t route, rtaa_transport *transport, bool (*running)(void));
struct usbh_hubport;
struct usb_endpoint_descriptor;
uint8_t androidauto_usb_select_config(struct usbh_hubport *hport);
int projection_usb_control(void *port, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                           uint8_t *data, uint16_t length, uint32_t timeout);
int projection_usb_bulk(struct usbh_hubport *port, const struct usb_endpoint_descriptor *endpoint,
                        uint8_t *toggle, void *data, size_t length, uint32_t timeout);
uint8_t projection_usb_accessory_config(struct usbh_hubport *port);

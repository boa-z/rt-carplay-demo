#include <assert.h>
#include <string.h>
#include <stdio.h>
#define RT_ENOMEM        12
#define RT_IPC_FLAG_PRIO 1
#define INIT_PREV_EXPORT(fn)
#include "../../platform/androidauto_usb_lubanlite.c"

static struct usbh_bus bus;
static struct usbh_hub hub;
static struct usbh_hubport phone, other;
static uint8_t descriptor[] = { 9, 2, 32, 0, 1, 2, 0, 0x80, 50, 9, 4, 0, 0, 2, 255, 255, 0, 0,
                                7, 5, 0x82, 2, 0, 2, 0, 7, 5, 3, 2, 0, 2, 0 };
static unsigned step, clock_ms, requests, bulk_calls;
static bool locked, stall, keep_running;

rt_mutex_t rt_mutex_create(const char *name, int flags)
{
    (void)name;
    (void)flags;
    return &locked;
}
int rt_mutex_take(rt_mutex_t mutex, int timeout)
{
    assert(mutex == &locked && !locked && timeout == RT_WAITING_FOREVER);
    locked = true;
    return 0;
}
int rt_mutex_release(rt_mutex_t mutex)
{
    assert(mutex == &locked && locked);
    locked = false;
    return 0;
}
int rt_kprintf(const char *fmt, ...)
{
    (void)fmt;
    return 0;
}
static uint64_t clock_us(void)
{
    return (uint64_t)clock_ms * 1000;
}
const struct rtcp_os rtcp_os_rtthread = { .now_us = clock_us };

int projection_usb_control(void *port, uint8_t type, uint8_t request, uint16_t value, uint16_t index,
                           uint8_t *data, uint16_t length, uint32_t timeout)
{
    assert(locked && port == &phone && !value && timeout);
    ++requests;
    if (request == 51)
    {
        assert(type == 0xc0 && length == 2);
        data[0] = 2;
        data[1] = 0;
    }
    else if (request == 52)
    {
        assert(index < 6 && requests == index + 2U && type == 0x40 && length && !data[length - 1]);
        if (!index)
            assert(!strcmp((char *)data, "Android"));
    }
    else
        assert(request == 53 && requests == 8 && !length);
    return length;
}
uint8_t projection_usb_accessory_config(struct usbh_hubport *port)
{
    assert(locked && port == &phone);
    return 1;
}
int projection_usb_bulk(struct usbh_hubport *port, const struct usb_endpoint_descriptor *ep,
                        uint8_t *toggle, void *data, size_t length, uint32_t timeout)
{
    assert(locked && port == &phone && length == 512 && timeout);
    assert(ep->bEndpointAddress == (bulk_calls < 2 ? 0x82 : 3));
    assert(*toggle == (bulk_calls == 1));
    *toggle ^= 1;
    if (ep->bEndpointAddress & 0x80)
        memset(data, 42, length);
    ++bulk_calls;
    return length;
}
void rt_thread_mdelay(int ms)
{
    clock_ms += ms;
    if (step++ == 0)
    {
        assert(androidauto_usb_select_config(&other) == 0 && !requests);
        assert(androidauto_usb_select_config(&phone) == 0 && requests == 8);
        return;
    }
    if (stall)
        return;
    phone.device_desc.idVendor = other.device_desc.idVendor = 0x18d1;
    phone.device_desc.idProduct = other.device_desc.idProduct = 0x2d01;
    assert(androidauto_usb_select_config(&other) == 0 && accessory_connect(&other, 0) < 0);
    struct usbh_hub parent = { 0 };
    struct usbh_hubport different_path = { .parent = &parent, .port = 1 };
    hub.parent = &different_path;
    assert(androidauto_usb_select_config(&phone) == 0 && accessory_connect(&phone, 0) < 0);
    hub.parent = NULL;
    assert(androidauto_usb_select_config(&phone) == 1 && !accessory_connect(&phone, 0));
}
static bool running(void)
{
    return keep_running;
}
int main(void)
{
    assert(!init_lock());
    hub.index = 1;
    phone.bus = &bus;
    phone.parent = &hub;
    phone.port = 2;
    phone.raw_config_desc = descriptor;
    phone.config.config_desc.wTotalLength = sizeof(descriptor);
    struct usbh_interface_altsetting *alt = &phone.config.intf[0].altsetting[0];
    alt->intf_desc.bNumEndpoints = 2;
    memcpy(&alt->ep[0].ep_desc, descriptor + 18, 7);
    memcpy(&alt->ep[1].ep_desc, descriptor + 25, 7);
    other = phone;
    other.port = 3;
    rtaa_transport transport = { 0 };
    androidauto_usb_route_t route = { 0, 1, 2 };
    assert(androidauto_usb_open(route, &transport, running) == RTAA_ECANCEL && !usb.armed);
    keep_running = true;
    assert(!androidauto_usb_open(route, &transport, running));
    uint8_t data[1024] = { 0 };
    assert(transport.read(NULL, data, sizeof(data), 25) == 512 && data[511] == 42);
    assert(transport.read(NULL, data, sizeof(data), 25) == 512);
    assert(transport.write(NULL, data, sizeof(data), 25) == 512);
    assert(!accessory_disconnect(&phone, 0));
    assert(accessory_connect(&phone, 0) < 0 && transport.read(NULL, data, 1, 25) == RTAA_EIO);
    transport.cancel(NULL);
    assert(transport.write(NULL, data, 1, 25) == RTAA_ECANCEL);
    transport.close(NULL);
    phone.device_desc.idVendor = 0x1234;
    requests = step = 0;
    stall = true;
    assert(androidauto_usb_open(route, &transport, running) == RTAA_ETIMEOUT && !usb.armed);
    puts("RT-Thread AOA route, re-enumeration, independent bulk toggles, disconnect and timeout passed");
}

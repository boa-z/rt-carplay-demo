#include <rtthread.h>
#include <stdatomic.h>
#include <string.h>
#include "usbh_core.h"
#include "androidauto_aoa.h"
#include "androidauto_usb_lubanlite.h"
#include "rtcp_rtthread.h"

static struct
{
    rt_mutex_t lock;
    androidauto_usb_route_t route;
    rtaa_aoa accessory;
    struct usbh_hubport *port;
    struct usb_endpoint_descriptor in, out;
    uint8_t in_toggle, out_toggle;
    uint8_t path[7], depth;
    bool armed, claimed;
    atomic_bool cancelled;
    int error;
} usb;

static int init_lock(void)
{
    usb.lock = rt_mutex_create("aa-usb", RT_IPC_FLAG_PRIO);
    return usb.lock ? 0 : -RT_ENOMEM;
}
INIT_PREV_EXPORT(init_lock);

static uint64_t now_ms(void *context)
{
    (void)context;
    return rtcp_os_rtthread.now_us() / 1000;
}

static bool selected(const struct usbh_hubport *port)
{
    if (!usb.armed || !port->bus || !port->parent || port->bus->busid != usb.route.bus ||
        port->parent->index != usb.route.hub || port->port != usb.route.port)
        return false;
    uint8_t path[sizeof(usb.path)], depth = 0;
    while (port)
    {
        if (depth == sizeof(path) || !port->parent)
            return false;
        path[depth++] = port->port;
        port = port->parent->parent;
    }
    if (usb.depth)
        return depth == usb.depth && !memcmp(path, usb.path, depth);
    memcpy(usb.path, path, depth);
    usb.depth = depth;
    return true;
}

uint8_t androidauto_usb_select_config(struct usbh_hubport *port)
{
    if (!usb.lock || !port || port->device_desc.bDeviceClass == USB_DEVICE_CLASS_HUB || port->device_desc.idVendor == 0x05ac)
        return 0;
    rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
    uint8_t index = 0;
    if (selected(port) && !usb.claimed && !usb.port && !usb.error)
    {
        if (rtaa_aoa_accessory(port->device_desc.idVendor, port->device_desc.idProduct))
            index = projection_usb_accessory_config(port);
        else if (usb.accessory.state == RTAA_AOA_IDLE)
        {
            rt_kprintf("aa_video: probing AOA on %04x:%04x\n", port->device_desc.idVendor, port->device_desc.idProduct);
            rtaa_usb_control control = { port, projection_usb_control, NULL };
            usb.error = androidauto_aoa_start(&usb.accessory, &control, "D213-AA", now_ms(NULL));
            usb.accessory.usb = (rtaa_usb_control){ 0 };
            if (usb.error)
                rt_kprintf("aa_video: AOA probe failed (%d)\n", usb.error);
            else
                rt_kprintf("aa_video: AOA %u started, waiting for accessory enumeration\n", usb.accessory.protocol);
        }
    }
    rt_mutex_release(usb.lock);
    return index;
}

static int accessory_connect(struct usbh_hubport *port, uint8_t intf)
{
    if (!usb.lock || !port || !port->raw_config_desc || intf >= CONFIG_USBHOST_MAX_INTERFACES)
        return -USB_ERR_NOTSUPP;
    rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
    int result = -USB_ERR_NOTSUPP;
    if (selected(port) && !usb.claimed && !usb.port && !usb.error)
    {
        struct usbh_interface_altsetting *alt = &port->config.intf[intf].altsetting[0];
        rtaa_aoa candidate = usb.accessory;
        int rc = rtaa_aoa_bind(&candidate, port->device_desc.idVendor, port->device_desc.idProduct,
                               port->raw_config_desc, port->config.config_desc.wTotalLength, now_ms(NULL));
        if (!rc && alt->intf_desc.bInterfaceNumber == candidate.interface_number && alt->intf_desc.bNumEndpoints == 2 && CONFIG_USBHOST_MAX_ENDPOINTS >= 2)
        {
            const struct usb_endpoint_descriptor *first = &alt->ep[0].ep_desc, *second = &alt->ep[1].ep_desc;
            usb.in = first->bEndpointAddress == candidate.endpoint_in ? *first : *second;
            usb.out = first->bEndpointAddress == candidate.endpoint_out ? *first : *second;
            if (usb.in.bEndpointAddress == candidate.endpoint_in && usb.out.bEndpointAddress == candidate.endpoint_out &&
                (usb.in.wMaxPacketSize & 0x7ff) && (usb.out.wMaxPacketSize & 0x7ff))
            {
                usb.in_toggle = usb.out_toggle = 0;
                usb.accessory = candidate;
                usb.port = port;
                result = 0;
            }
        }
        if (rc)
            usb.error = rc;
    }
    rt_mutex_release(usb.lock);
    return result;
}

static int accessory_disconnect(struct usbh_hubport *port, uint8_t intf)
{
    (void)intf;
    if (usb.lock)
    {
        rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
        if (usb.port == port)
        {
            usb.port = NULL;
            usb.error = RTAA_EIO;
            rtaa_aoa_detach(&usb.accessory);
        }
        rt_mutex_release(usb.lock);
    }
    return 0;
}

static const uint16_t accessory_ids[][2] = {
    { 0x18d1, 0x2d00 },
    { 0x18d1, 0x2d01 },
    { 0x18d1, 0x2d04 },
    { 0x18d1, 0x2d05 },
    { 0, 0 }
};
static const struct usbh_class_driver accessory_driver = {
    .driver_name = "aa-aoa",
    .connect = accessory_connect,
    .disconnect = accessory_disconnect
};
CLASS_INFO_DEFINE const struct usbh_class_info androidauto_aoa_class = {
    .match_flags = USB_CLASS_MATCH_VID_PID | USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = 0xff,
    .bInterfaceSubClass = 0xff,
    .bInterfaceProtocol = 0,
    .id_table = accessory_ids,
    .class_driver = &accessory_driver
};

static int transfer(bool input, uint8_t *bytes, size_t size, uint32_t timeout)
{
    rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
    int rc = RTAA_EIO;
    if (atomic_load(&usb.cancelled))
        rc = RTAA_ECANCEL;
    else if (usb.port && usb.claimed && !usb.error)
    {
        const struct usb_endpoint_descriptor *endpoint = input ? &usb.in : &usb.out;
        size_t packet = endpoint->wMaxPacketSize & 0x7ff;
        rc = projection_usb_bulk(usb.port, endpoint, input ? &usb.in_toggle : &usb.out_toggle,
                                 bytes, size > packet ? packet : size, timeout ? timeout : 1);
    }
    rt_mutex_release(usb.lock);
    return rc;
}

static int read_bulk(void *context, uint8_t *bytes, size_t size, uint32_t timeout)
{
    (void)context;
    return transfer(true, bytes, size, timeout);
}

static int write_bulk(void *context, const uint8_t *bytes, size_t size, uint32_t timeout)
{
    (void)context;
    return transfer(false, (uint8_t *)bytes, size, timeout);
}

static void cancel(void *context)
{
    (void)context;
    atomic_store(&usb.cancelled, true);
}

static void close_bulk(void *context)
{
    (void)context;
    rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
    usb.port = NULL;
    usb.armed = usb.claimed = false;
    rtaa_aoa_detach(&usb.accessory);
    rt_mutex_release(usb.lock);
}

int androidauto_usb_open(androidauto_usb_route_t route, rtaa_transport *transport, bool (*running)(void))
{
    if (!usb.lock || !transport || !running || route.bus >= CONFIG_USBHOST_MAX_BUS || !route.hub || !route.port)
        return RTAA_EINVAL;
    rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
    if (usb.armed)
    {
        rt_mutex_release(usb.lock);
        return RTAA_ESTATE;
    }
    usb.route = route;
    usb.depth = 0;
    usb.armed = true;
    usb.error = 0;
    usb.accessory = (rtaa_aoa){ 0 };
    atomic_store(&usb.cancelled, false);
    rt_mutex_release(usb.lock);
    rt_kprintf("aa_video: attach phone on USB bus=%u hub=%u port=%u\n", route.bus, route.hub, route.port);
    uint64_t deadline = now_ms(NULL) + 30000;
    int rc = RTAA_ETIMEOUT;
    while (running() && now_ms(NULL) < deadline)
    {
        rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
        rc = usb.error ? usb.error : rtaa_aoa_poll(&usb.accessory, now_ms(NULL));
        if (rc >= 0 && usb.port)
        {
            usb.claimed = true;
            *transport = (rtaa_transport){ NULL, read_bulk, write_bulk, now_ms, cancel, close_bulk };
            rt_mutex_release(usb.lock);
            rt_kprintf("aa_video: AOA bulk interface ready\n");
            return RTAA_OK;
        }
        rt_mutex_release(usb.lock);
        if (rc < 0)
            break;
        rc = RTAA_ETIMEOUT;
        rt_thread_mdelay(20);
    }
    if (running() && rc == RTAA_ETIMEOUT)
    {
        rt_mutex_take(usb.lock, RT_WAITING_FOREVER);
        bool enumerated = usb.depth != 0;
        rt_mutex_release(usb.lock);
        rt_kprintf("aa_video: timed out waiting for %s\n", enumerated ? "AOA bulk interface" : "phone on selected USB route");
    }
    close_bulk(NULL);
    return running() ? rc : RTAA_ECANCEL;
}

#define _DEFAULT_SOURCE
#include "linux_demo.h"
#include "rtaa/core.h"
#include <libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct
{
    libusb_context *context;
    libusb_device_handle *handle;
    rtaa_aoa aoa;
    bool claimed, cancelled;
} aa_usb;

static uint64_t now_ms(void *context)
{
    (void)context;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int control(void *context, uint8_t type, uint8_t request, uint16_t value,
                   uint16_t index, uint8_t *data, uint16_t size, uint32_t timeout)
{
    aa_usb *usb = context;
    if (demo_stop)
        return RTAA_ECANCEL;
    int result = libusb_control_transfer(usb->handle, type, request, value, index, data, size, timeout);
    if (result == LIBUSB_ERROR_TIMEOUT)
        return RTAA_ETIMEOUT;
    return result < 0 ? RTAA_EIO : result;
}

static void close_transport(void *context)
{
    aa_usb *usb = context;
    if (usb->claimed)
        libusb_release_interface(usb->handle, usb->aoa.interface_number);
    if (usb->handle)
        libusb_close(usb->handle);
    if (usb->context)
        libusb_exit(usb->context);
    free(usb);
}

static void cancel_transport(void *context)
{
    ((aa_usb *)context)->cancelled = true;
}

static int bulk(aa_usb *usb, uint8_t endpoint, uint8_t *bytes, size_t size, uint32_t timeout)
{
    if (usb->cancelled || demo_stop)
        return RTAA_ECANCEL;
    if (!size || !timeout)
        return 0;
    int count = 0;
    int result = libusb_bulk_transfer(usb->handle, endpoint, bytes,
                                      size > 16384 ? 16384 : (int)size, &count, timeout);
    if (result == LIBUSB_ERROR_TIMEOUT || result == LIBUSB_SUCCESS)
        return count;
    return RTAA_EIO;
}

static int read_bulk(void *context, uint8_t *bytes, size_t size, uint32_t timeout)
{
    aa_usb *usb = context;
    return bulk(usb, usb->aoa.endpoint_in, bytes, size, timeout);
}

static int write_bulk(void *context, const uint8_t *bytes, size_t size, uint32_t timeout)
{
    aa_usb *usb = context;
    return bulk(usb, usb->aoa.endpoint_out, (uint8_t *)bytes, size, timeout);
}

static bool device_route(libusb_device *device, char route[40])
{
    uint8_t ports[7];
    int depth = libusb_get_port_numbers(device, ports, sizeof(ports));
    if (depth <= 0)
        return false;
    int used = snprintf(route, 40, "%u", libusb_get_bus_number(device));
    for (int index = 0; index < depth; ++index)
        used += snprintf(route + used, 40 - used, "%c%u", index ? '.' : '-', ports[index]);
    return true;
}

static bool android_candidate(libusb_device *device)
{
    struct libusb_device_descriptor desc;
    if (libusb_get_device_descriptor(device, &desc) || desc.idVendor == 0x05ac || desc.bDeviceClass == LIBUSB_CLASS_HUB)
        return false;
    if (rtaa_aoa_accessory(desc.idVendor, desc.idProduct))
        return true;
    struct libusb_config_descriptor *config;
    if (libusb_get_active_config_descriptor(device, &config))
        return false;
    bool adb = false;
    for (unsigned index = 0; index < config->bNumInterfaces && !adb; ++index)
    {
        const struct libusb_interface *interface = &config->interface[index];
        for (int alt = 0; alt < interface->num_altsetting; ++alt)
        {
            const struct libusb_interface_descriptor *setting = &interface->altsetting[alt];
            if (setting->bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC && setting->bInterfaceSubClass == 0x42 && setting->bInterfaceProtocol == 1)
            {
                adb = true;
                break;
            }
        }
    }
    libusb_free_config_descriptor(config);
    return adb;
}

static int bind_accessory(aa_usb *usb, const struct libusb_device_descriptor *device)
{
    int active;
    if (libusb_get_configuration(usb->handle, &active) || !active)
        return RTAA_EIO;
    uint8_t header[9];
    for (unsigned index = 0; index < device->bNumConfigurations; ++index)
    {
        uint16_t value = (LIBUSB_DT_CONFIG << 8) | index;
        if (control(usb, 0x80, LIBUSB_REQUEST_GET_DESCRIPTOR, value, 0, header, sizeof(header), 250) != sizeof(header))
            return RTAA_EIO;
        if (header[5] != active)
            continue;
        size_t length = header[2] | (size_t)header[3] << 8;
        if (header[0] != sizeof(header) || header[1] != LIBUSB_DT_CONFIG || length < sizeof(header) || length > 16384)
            return RTAA_EBOUNDS;
        uint8_t *descriptor = malloc(length);
        if (!descriptor)
            return RTAA_EBOUNDS;
        int count = control(usb, 0x80, LIBUSB_REQUEST_GET_DESCRIPTOR, value, 0, descriptor, length, 500);
        int result = count == (int)length && !memcmp(descriptor, header, sizeof(header))
                         ? rtaa_aoa_bind(&usb->aoa, device->idVendor, device->idProduct, descriptor, length, now_ms(NULL))
                         : RTAA_EIO;
        free(descriptor);
        if (result)
            return result;
        if (libusb_claim_interface(usb->handle, usb->aoa.interface_number))
            return RTAA_EIO;
        usb->claimed = true;
        return RTAA_OK;
    }
    return RTAA_EPROTO;
}

static int inspect(aa_usb *usb, libusb_device *device)
{
    struct libusb_device_descriptor desc;
    if (libusb_get_device_descriptor(device, &desc))
        return RTAA_EIO;
    bool accessory = rtaa_aoa_accessory(desc.idVendor, desc.idProduct);
    if (!accessory && usb->aoa.state == RTAA_AOA_REENUMERATING)
        return RTAA_AGAIN;
    if (desc.bDeviceClass == LIBUSB_CLASS_HUB || desc.idVendor == 0x05ac)
        return RTAA_ENOTSUP;
    if (libusb_open(device, &usb->handle))
        return RTAA_EIO;
    if (accessory)
        return bind_accessory(usb, &desc);
    const char *identity[] = { "boa-z", "rt-androidauto", "Android Auto receiver", "0.1",
                               "https://github.com/boa-z/rt-androidauto", "Linux-AA" };
    rtaa_usb_control requests = { usb, control, NULL };
    int result = rtaa_aoa_begin(&usb->aoa, &requests, identity, now_ms(NULL));
    libusb_close(usb->handle);
    usb->handle = NULL;
    return result ? result : RTAA_AGAIN;
}

int demo_androidauto_usb_open(const char *route, rtaa_transport *transport)
{
    aa_usb *usb = calloc(1, sizeof(*usb));
    if (!usb)
        return RTAA_EBOUNDS;
    int result = RTAA_EIO;
    if (libusb_init(&usb->context))
        goto failed;
    char selected[40] = "";
    bool automatic = !strcmp(route, "auto");
    while (!demo_stop)
    {
        libusb_device **devices;
        ssize_t count = libusb_get_device_list(usb->context, &devices);
        if (count < 0)
        {
            result = RTAA_EIO;
            goto failed;
        }
        result = usb->aoa.state == RTAA_AOA_REENUMERATING ? RTAA_AGAIN : RTAA_EIO;
        libusb_device *candidate = NULL;
        bool discovering = automatic && !selected[0];
        for (ssize_t index = 0; index < count; ++index)
        {
            char path[40];
            if (!device_route(devices[index], path))
                continue;
            if (discovering)
            {
                if (!android_candidate(devices[index]))
                    continue;
                if (candidate)
                {
                    fprintf(stderr, "Multiple Android USB candidates; select a physical route\n");
                    candidate = NULL;
                    result = RTAA_EINVAL;
                    break;
                }
                strcpy(selected, path);
                candidate = devices[index];
            }
            else if (!strcmp(path, automatic ? selected : route))
            {
                candidate = devices[index];
                break;
            }
        }
        if (candidate)
            result = inspect(usb, candidate);
        libusb_free_device_list(devices, 1);
        if (result == RTAA_OK)
        {
            *transport = (rtaa_transport){ usb, read_bulk, write_bulk, now_ms, cancel_transport, close_transport };
            return RTAA_OK;
        }
        if (result != RTAA_AGAIN)
            goto failed;
        result = rtaa_aoa_poll(&usb->aoa, now_ms(NULL));
        if (result < 0)
            goto failed;
        usleep(50000);
    }
    result = RTAA_ECANCEL;
failed:
    close_transport(usb);
    return result;
}

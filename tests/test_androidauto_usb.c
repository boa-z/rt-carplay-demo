#include "rtaa/core.h"
#include <assert.h>
#include <libusb.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

volatile sig_atomic_t demo_stop;
int demo_androidauto_usb_open(const char *, rtaa_transport *, int *);
static int recovery;
static unsigned resets;
static uint8_t address = 4;
uint8_t libusb_get_device_address(libusb_device *device)
{
    assert(device);
    return address;
}
static bool blocked;
static unsigned strings_sent, switched, claims, releases, closes, scans;
int libusb_reset_device(libusb_device_handle *handle)
{
    assert(handle && claims == releases + 2);
    ++resets;
    return LIBUSB_ERROR_NOT_FOUND;
}
static int tokens[4];
static libusb_device * const phone = (libusb_device *)&tokens[0];
static libusb_device * const bystander = (libusb_device *)&tokens[1];
static libusb_device *devices[3];
static bool refuse_claim;
static bool another_accessory;
static const uint8_t *incoming;

int libusb_init(libusb_context **context)
{
    *context = (libusb_context *)&tokens[2];
    return 0;
}
void libusb_exit(libusb_context *context)
{
    assert(context == (libusb_context *)&tokens[2]);
}
ssize_t libusb_get_device_list(libusb_context *context, libusb_device ***list)
{
    (void)context;
    ++scans;
    devices[0] = bystander;
    devices[1] = phone;
    *list = devices;
    return switched && scans == 2 ? 1 : 2;
}
void libusb_free_device_list(libusb_device **list, int unref)
{
    assert(list == devices && unref == 1);
}
uint8_t libusb_get_bus_number(libusb_device *device)
{
    (void)device;
    return 3;
}
int libusb_get_port_numbers(libusb_device *device, uint8_t *ports, int capacity)
{
    assert(capacity >= 2);
    ports[0] = 4;
    ports[1] = device == phone ? 2 : 7;
    return 2;
}
int libusb_get_device_descriptor(libusb_device *device, struct libusb_device_descriptor *desc)
{
    *desc = (struct libusb_device_descriptor){ .idVendor = device == phone || another_accessory ? 0x18d1 : 0x05ac,
                                               .idProduct = switched || (another_accessory && device == bystander) ? 0x2d01 : 1,
                                               .bNumConfigurations = 1 };
    return 0;
}
static struct libusb_interface_descriptor adb = { .bInterfaceClass = 0xff, .bInterfaceSubClass = 0x42, .bInterfaceProtocol = 1 };
static struct libusb_interface interface = { .altsetting = &adb, .num_altsetting = 1 };
static struct libusb_config_descriptor config = { .bNumInterfaces = 1, .interface = &interface };
int libusb_get_active_config_descriptor(libusb_device *device, struct libusb_config_descriptor **out)
{
    assert(device == phone);
    *out = &config;
    return 0;
}
void libusb_free_config_descriptor(struct libusb_config_descriptor *value)
{
    assert(value == &config);
}
int libusb_open(libusb_device *device, libusb_device_handle **handle)
{
    assert(device == phone);
    *handle = (libusb_device_handle *)&tokens[3];
    return 0;
}
void libusb_close(libusb_device_handle *handle)
{
    assert(handle == (libusb_device_handle *)&tokens[3]);
    ++closes;
}
int libusb_get_configuration(libusb_device_handle *handle, int *active)
{
    assert(handle && switched);
    *active = 1;
    return 0;
}
int libusb_control_transfer(libusb_device_handle *handle, uint8_t type, uint8_t request, uint16_t value,
                            uint16_t index, uint8_t *bytes, uint16_t size, unsigned timeout)
{
    assert(handle && timeout);
    if (request == 51)
    {
        assert(type == 0xc0 && size == 2);
        bytes[0] = 2;
        bytes[1] = 0;
    }
    else if (request == 52)
    {
        assert(type == 0x40 && index == strings_sent && size && !bytes[size - 1]);
        const char *expected[] = { "Android", "Android Auto", "Android Auto", "2.0.1",
                                   "https://github.com/boa-z/rt-androidauto", "Linux-AA" };
        assert(index < 6 && size == strlen(expected[index]) + 1 && !memcmp(bytes, expected[index], size));
        ++strings_sent;
    }
    else if (request == 53)
    {
        assert(strings_sent == 6 && !size);
        ++switched;
    }
    else
    {
        const uint8_t descriptor[] = { 9, 2, 32, 0, 1, 1, 0, 0x80, 50, 9, 4, 3, 0, 2, 255, 255, 0, 0,
                                       7, 5, 0x81, 2, 0, 2, 0, 7, 5, 0x02, 2, 0, 2, 0 };
        assert(request == LIBUSB_REQUEST_GET_DESCRIPTOR && value == 0x200);
        assert(size == 9 || size == sizeof(descriptor));
        memcpy(bytes, descriptor, size);
    }
    return size;
}
int libusb_claim_interface(libusb_device_handle *handle, int interface)
{
    assert(handle && interface == 3);
    ++claims;
    return refuse_claim ? LIBUSB_ERROR_BUSY : 0;
}
int libusb_release_interface(libusb_device_handle *handle, int interface)
{
    assert(handle && interface == 3);
    ++releases;
    return 0;
}
int libusb_bulk_transfer(libusb_device_handle *handle, unsigned char endpoint, unsigned char *bytes,
                         int length, int *actual, unsigned timeout)
{
    if (blocked)
    {
        assert(handle && length == 10 && endpoint == 2);
        *actual = 0;
        return LIBUSB_ERROR_TIMEOUT;
    }
    assert(handle && length == 2 && timeout > 0);
    if (endpoint == 0x81)
        bytes[0] = incoming ? *incoming++ : 42;
    else
        assert(endpoint == 2 && (incoming || bytes[0] == 42));
    *actual = 1;
    return LIBUSB_ERROR_TIMEOUT;
}
int main(void)
{
    rtaa_transport transport = { 0 };
    assert(demo_androidauto_usb_open("3-4.2", &transport, &recovery) == RTAA_OK);
    assert(scans == 3 && claims == 1 && closes == 1);
    uint8_t bytes[2] = { 0 };
    assert(transport.read(transport.ctx, bytes, 2, 50) == 1 && bytes[0] == 42);
    assert(transport.write(transport.ctx, bytes, 2, 50) == 1);
    transport.cancel(transport.ctx);
    assert(transport.read(transport.ctx, bytes, 2, 50) == RTAA_ECANCEL);
    transport.close(transport.ctx);
    assert(releases == 1 && closes == 2);
    refuse_claim = true;
    assert(demo_androidauto_usb_open("3-4.2", &transport, &recovery) == RTAA_EIO);
    assert(claims == 2 && releases == 1 && closes == 3);
    switched = strings_sent = scans = 0;
    another_accessory = true;
    assert(demo_androidauto_usb_open("auto", &transport, &recovery) == RTAA_EINVAL);
    assert(!strings_sent && claims == 2 && closes == 3);
    another_accessory = refuse_claim = false;
    adb.bInterfaceProtocol = 2;
    assert(demo_androidauto_usb_open("auto", &transport, &recovery) != RTAA_OK);
    assert(!strings_sent && claims == 2 && closes == 3);
    adb = (struct libusb_interface_descriptor){ .bInterfaceClass = LIBUSB_CLASS_IMAGE, .bInterfaceSubClass = 1, .bInterfaceProtocol = 1 };
    scans = 0;
    assert(demo_androidauto_usb_open("auto", &transport, &recovery) == RTAA_OK);
    assert(scans == 3 && switched == 1 && strings_sent == 6);
    transport.close(transport.ctx);
    assert(releases == 2 && closes == 5);
    assert(demo_androidauto_usb_open("auto", &transport, &recovery) == RTAA_OK);
    assert(scans == 4 && switched == 1 && strings_sent == 6);
    const uint8_t response[] = { 0, 3, 0, 8, 0, 2, 0, 1, 0, 7, 0, 0, 0, 3, 0, 80 };
    const uint8_t request[] = { 0, 3, 0, 6, 0, 1, 0, 1, 0, 7, 0, 3, 0, 134, 0 };
    incoming = response;
    for (size_t index = 0; index + 1 < sizeof(request); ++index)
        assert(transport.write(transport.ctx, request + index, 2, 50) == 1);
    for (size_t index = 0; index < sizeof(response); ++index)
        assert(transport.read(transport.ctx, bytes, 2, 50) == 1 && bytes[0] == response[index]);
    transport.close(transport.ctx);
    assert(releases == 3 && closes == 6);
    blocked = true;
    char file[] = "/tmp/aa-retry-XXXXXX";
    int fd = mkstemp(file);
    assert(fd >= 0 && !close(fd) && !setenv("AA_USB_RETRY_FILE", file, 1));
    const char *policies[] = { "0", "1", "1", "spent" };
    for (unsigned index = 0; index < 4; ++index)
    {
        if (index == 1)
            ++address;
        assert(!setenv("AA_USB_RECOVER", policies[index], 1));
        recovery = 0;
        assert(demo_androidauto_usb_open("auto", &transport, &recovery) == RTAA_OK);
        assert(rtaa_write_all(&transport, request, 10, 2000) == RTAA_ETIMEOUT);
        assert(recovery == (index >= 2 ? 4 : 3));
        assert(resets == (index >= 2));
        transport.close(transport.ctx);
        assert(releases == 4 + index && closes == 7 + index);
    }
    assert(resets == 1);
    unlink(file);
    return 0;
}

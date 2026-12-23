#define _DEFAULT_SOURCE
#include "linux_demo.h"
#include "aa_manager.h"
#include "androidauto_aoa.h"
#include <libusb.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct
{
    libusb_context *context;
    libusb_device_handle *handle;
    rtaa_aoa aoa;
    bool claimed, cancelled, trace;
    int *recovery;
#ifdef ANDROID_AUTO_DAEMON
    int retry;
#endif
    char device_id[64];
    uint8_t version[2][12];
    uint8_t next_header[2][4];
    size_t header_used[2];
    size_t used[2];
    unsigned transfers[2];
    unsigned completed[2];
    unsigned empty_timeouts;
    uint64_t last_data_ms;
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
    if (aa_worker_cancelled())
        return RTAA_ECANCEL;
    int result = libusb_control_transfer(usb->handle, type, request, value, index, data, size, timeout);
    if (result < 0)
        fprintf(stderr, "AA USB control request=%u libusb=%d timeout=%u ms\n", request, result, timeout);
    if (result == LIBUSB_ERROR_TIMEOUT)
        return RTAA_ETIMEOUT;
    return result < 0 ? RTAA_EIO : result;
}

static void close_transport(void *context)
{
    aa_usb *usb = context;
    if (usb->trace && usb->last_data_ms)
        fprintf(stderr, "AA USB IN since_data_ms=%llu empty_timeouts=%u transfers_with_data=%u\n",
                (unsigned long long)(now_ms(NULL) - usb->last_data_ms), usb->empty_timeouts, usb->completed[1]);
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

static void trace_version(aa_usb *usb, bool input, const uint8_t *bytes, size_t count)
{
    size_t expected = input ? 12 : 10;
    size_t used = usb->used[input];
    size_t remaining = expected - used;
    if (count > remaining && usb->header_used[input] < 4)
    {
        uint8_t *header = usb->next_header[input];
        size_t offset = usb->header_used[input];
        size_t take = count - remaining;
        if (take > 4 - offset)
            take = 4 - offset;
        memcpy(header + offset, bytes + remaining, take);
        usb->header_used[input] += take;
        if (usb->header_used[input] == 4)
            fprintf(stderr, "AA post-version %s channel=%u flags=0x%02x length=%u\n",
                    input ? "IN" : "OUT", header[0], header[1], header[2] * 256 + header[3]);
    }
    if (!remaining)
        return;
    if (count > remaining)
        count = remaining;
    uint8_t *frame = usb->version[input];
    memcpy(frame + used, bytes, count);
    usb->used[input] += count;
    if (usb->used[input] != expected)
        return;
    if (frame[0] || (frame[1] & ~RTAA_CONTROL) != (RTAA_FIRST | RTAA_LAST) ||
        frame[2] || frame[3] != expected - 4 || frame[4] || frame[5] != (input ? 2 : 1))
    {
        fprintf(stderr, "AA unexpected first %s frame channel=%u flags=%02x length=%u\n",
                input ? "IN" : "OUT", frame[0], frame[1], frame[2] * 256 + frame[3]);
        return;
    }
    fprintf(stderr, "AA Version %s", input ? "IN" : "OUT");
    for (size_t index = 0; index < expected; ++index)
        fprintf(stderr, " %02x", frame[index]);
    fprintf(stderr, " version=%u.%u", frame[6] * 256 + frame[7], frame[8] * 256 + frame[9]);
    if (input)
        fprintf(stderr, " status=0x%02x%02x", frame[10], frame[11]);
    fputc('\n', stderr);
}

static void stale_accessory(aa_usb *usb)
{
#ifdef ANDROID_AUTO_DAEMON
    if (!usb->recovery || usb->retry < 0)
        return;
    *usb->recovery = usb->retry ? 4 : 3;
    if (usb->retry == 1)
    {
        int reset = libusb_reset_device(usb->handle);
        fprintf(stderr, "AA USB stale AOA %s, device reset libusb=%d, closing for rediscovery\n", usb->device_id, reset);
    }
#else
    const char *policy = getenv("AA_USB_RECOVER");
    const char *file = getenv("AA_USB_RETRY_FILE");
    if (!policy || !file || !usb->recovery || !usb->device_id[0])
        return;
    size_t size = strlen(usb->device_id);
    char previous[sizeof(usb->device_id)];
    int fd = open(file, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd < 0)
        return;
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
        info.st_nlink != 1 || (info.st_mode & 077))
    {
        close(fd);
        return;
    }
    bool same = read(fd, previous, sizeof(previous)) == (ssize_t)size && !memcmp(previous, usb->device_id, size);
    if (!same || !strcmp(policy, "0"))
    {
        if (!ftruncate(fd, 0) && pwrite(fd, usb->device_id, size, 0) == (ssize_t)size)
            *usb->recovery = 3;
    }
    else if (!strcmp(policy, "1"))
    {
        int reset = libusb_reset_device(usb->handle);
        *usb->recovery = 4;
        fprintf(stderr, "AA USB stale AOA %s, device reset libusb=%d, closing for rediscovery\n", usb->device_id, reset);
    }
    else
    {
        *usb->recovery = 4;
        fprintf(stderr, "AA USB stale AOA persists, reconnect the phone cable\n");
    }
    close(fd);
#endif
}

static int bulk(aa_usb *usb, uint8_t endpoint, uint8_t *bytes, size_t size, uint32_t timeout)
{
    if (usb->cancelled)
        return RTAA_ECANCEL;
    if (!size || !timeout)
        return 0;
    int count = 0;
    int length = size > 16384 ? 16384 : (int)size;
    bool input = endpoint == usb->aoa.endpoint_in;
    uint64_t start = now_ms(NULL);
    int result = libusb_bulk_transfer(usb->handle, endpoint, bytes, length, &count, timeout);
    unsigned sequence = ++usb->transfers[input];
    if (result == LIBUSB_ERROR_NO_DEVICE)
        fprintf(stderr, "AA USB device detached\n");
    if (!input && sequence == 1 && !usb->aoa.protocol && usb->claimed && !demo_stop &&
        result == LIBUSB_ERROR_TIMEOUT && !count && length == 10 && !memcmp(bytes, "\x00\x03\x00\x06\x00\x01", 6))
        stale_accessory(usb);
    if (usb->trace && input && count > 0)
    {
        usb->last_data_ms = now_ms(NULL);
        usb->empty_timeouts = 0;
    }
    else if (usb->trace && input && result == LIBUSB_ERROR_TIMEOUT)
        ++usb->empty_timeouts;
    bool early_data = usb->trace && count > 0 && ++usb->completed[input] <= 24;
    bool read_timeout = input && result == LIBUSB_ERROR_TIMEOUT;
    if ((result && !read_timeout) || (usb->trace && (early_data || sequence <= 12 || (read_timeout && sequence % 50 == 0))))
        fprintf(stderr, "AA USB bulk %s #%u interface=%u ep=0x%02x libusb=%d bytes=%d/%d elapsed=%llu ms timeout=%u ms\n",
                input ? "IN" : "OUT", sequence, usb->aoa.interface_number, endpoint, result, count, length,
                (unsigned long long)(now_ms(NULL) - start), timeout);
    if (result == LIBUSB_ERROR_TIMEOUT || result == LIBUSB_SUCCESS)
    {
        if (usb->trace && count > 0 && count <= length)
            trace_version(usb, input, bytes, (size_t)count);
        return count;
    }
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
    bool candidate = !config->bNumInterfaces;
    for (unsigned index = 0; index < config->bNumInterfaces && !candidate; ++index)
    {
        const struct libusb_interface *interface = &config->interface[index];
        for (int alt = 0; alt < interface->num_altsetting; ++alt)
        {
            const struct libusb_interface_descriptor *setting = &interface->altsetting[alt];
            bool mtp = setting->bInterfaceClass == LIBUSB_CLASS_IMAGE && setting->bInterfaceSubClass == 1;
            bool adb = setting->bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC && setting->bInterfaceSubClass == 0x42 && setting->bInterfaceProtocol == 1;
            bool android = desc.idVendor == 0x18d1 && setting->bInterfaceClass == LIBUSB_CLASS_VENDOR_SPEC && !setting->bInterfaceSubClass;
            if (mtp || adb || android)
            {
                candidate = true;
                break;
            }
        }
    }
    libusb_free_config_descriptor(config);
    return candidate;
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
        int claim = libusb_claim_interface(usb->handle, usb->aoa.interface_number);
        fprintf(stderr, "AA USB claim interface=%u in=0x%02x out=0x%02x libusb=%d\n",
                usb->aoa.interface_number, usb->aoa.endpoint_in, usb->aoa.endpoint_out, claim);
        if (claim == LIBUSB_ERROR_BUSY)
            fprintf(stderr, "AA USB accessory interface busy, leaving current owner attached\n");
        if (claim)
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
    {
        char route[40];
        if (device_route(device, route))
            snprintf(usb->device_id, sizeof(usb->device_id), "%s:%u:%04x", route,
                     libusb_get_device_address(device), desc.idProduct);
        return bind_accessory(usb, &desc);
    }
    fprintf(stderr, "AA USB switching to AOA\n");
    rtaa_usb_control requests = { usb, control, NULL };
    int result = androidauto_aoa_start(&usb->aoa, &requests, "Linux-AA", now_ms(NULL));
    if (!result)
        usb->aoa.deadline = now_ms(NULL) + 15000;
    libusb_close(usb->handle);
    usb->handle = NULL;
    return result ? result : RTAA_AGAIN;
}

int demo_androidauto_usb_open(const char *route, rtaa_transport *transport, int *recovery)
{
    aa_usb *usb = calloc(1, sizeof(*usb));
    if (!usb)
        return RTAA_EBOUNDS;
    usb->recovery = recovery;
    const char *trace = getenv("AA_TRACE");
    usb->trace = trace && !strcmp(trace, "1");
    int result = RTAA_EIO;
    uint64_t started = now_ms(NULL);
    if (libusb_init(&usb->context))
        goto failed;
    char selected[40] = "";
    bool automatic = !strcmp(route, "auto");
    while (!aa_worker_cancelled())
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
        if (candidate && !aa_worker_cancelled())
            result = inspect(usb, candidate);
        libusb_free_device_list(devices, 1);
#ifdef ANDROID_AUTO_DAEMON
        if (!candidate && result == RTAA_EIO)
        {
            usleep(200000);
            continue;
        }
#endif
        if (result == RTAA_OK)
        {
#ifdef ANDROID_AUTO_DAEMON
            usb->retry = aa_worker_usb_device(usb->device_id);
#endif
            fprintf(stderr, "AA USB route=%s AOA=%s elapsed=%llu ms\n", automatic ? selected : route,
                    usb->aoa.protocol ? "re-enumerated" : "already active", (unsigned long long)(now_ms(NULL) - started));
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
    if (aa_worker_cancelled())
        result = RTAA_ECANCEL;
    fprintf(stderr, "AA USB open route=%s stage=%s rc=%d elapsed=%llu ms\n", route,
            usb->aoa.protocol ? "AOA switch/bind" : "select/open/bind", result, (unsigned long long)(now_ms(NULL) - started));
    close_transport(usb);
    return result;
}

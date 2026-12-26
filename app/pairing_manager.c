/* SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__has_include)
#if __has_include(<rtconfig.h>)
#include <rtconfig.h>
#endif
#endif
#include "pairing_manager.h"
#include "pairing_files.h"
#include "airplay_pairing_store.h"
#include "rtcp_lubanlite.h"
#include "rtcp/rtcp.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
bool carplay_pair_filename_allowed(const char *name)
{
    if (!name)
        return false;
    if (!strcmp(name, "rt-carplay-pairings.bin"))
        return true;
    const char *prefix = "rt-carplay-usb-";
    size_t n = strlen(name), p = strlen(prefix);
    if (n < p + 16 + 4 || n > p + 64 + 4 || strncmp(name, prefix, p) ||
        strcmp(name + n - 4, ".bin"))
        return false;
    for (size_t i = p; i < n - 4; ++i)
    {
        unsigned char c = (unsigned char)name[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '-'))
            return false;
    }
    return true;
}
static int scan_files(bool usb_only, const char *directory, carplay_pair_file_t *files,
                            unsigned capacity, unsigned *count, bool *more)
{
    if (!directory || !files || !count || !more)
        return RTCP_EINVAL;
    *count = 0;
    *more = false;
    DIR *dir = opendir(directory);
    if (!dir)
        return RTCP_EIO;
    int ret = RTCP_OK;
    struct dirent *entry;
    for (;;)
    {
        errno = 0;
        entry = readdir(dir);
        if (!entry)
        {
            if (errno)
                ret = RTCP_EIO;
            break;
        }
        char name[CARPLAY_PAIR_FILENAME_MAX];
        size_t n = strlen(entry->d_name);
        if (n >= sizeof(name))
            continue;
        memcpy(name, entry->d_name, n + 1);
        if (n > 4 && (!strcmp(name + n - 4, ".bak") || !strcmp(name + n - 4, ".tmp")))
            name[n - 4] = 0;
        if (!carplay_pair_filename_allowed(name) || (usb_only && !strcmp(name, "rt-carplay-pairings.bin")))
            continue;
        unsigned i;
        for (i = 0; i < *count; ++i)
            if (!strcmp(files[i].name, name))
                break;
        if (i != *count)
            continue;
        if (*count >= capacity)
        {
            *more = true;
            continue;
        }
        char path[256];
        int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
        if (length < 0 || length >= (int)sizeof(path))
        {
            ret = RTCP_EINVAL;
            break;
        }
        struct stat st;
        if (stat(path, &st) != 0)
        {
            snprintf(path, sizeof(path), "%s/%s.bak", directory, name);
            if (stat(path, &st) != 0)
            {
                snprintf(path, sizeof(path), "%s/%s.tmp", directory, name);
                if (stat(path, &st) != 0)
                    continue;
            }
        }
        if (!S_ISREG(st.st_mode))
            continue;
        files[*count] = (carplay_pair_file_t){ .kind = CARPLAY_PAIR_USB };
        snprintf(files[*count].name, sizeof(files[*count].name), "%s", name);
        files[*count].bytes = (size_t)st.st_size;
        ++*count;
    }
    if (closedir(dir) != 0)
        ret = RTCP_EIO;
    return ret;
}
int carplay_pair_file_forget(const char *directory, const char *name)
{
    if (!directory || !carplay_pair_filename_allowed(name))
        return RTCP_EINVAL;
    /* Remove recovery copies first, so a partially failed deletion never
     * resurrects a backup after a successful removal of the primary. */
    static const char *suffixes[] = { ".tmp", ".bak", "" };
    for (unsigned i = 0; i < 3; ++i)
    {
        char path[256];
        int n = snprintf(path, sizeof(path), "%s/%s%s", directory, name, suffixes[i]);
        if (n < 0 || n >= (int)sizeof(path))
            return RTCP_EINVAL;
        if (remove(path) != 0 && !carplay_file_errno_is(errno, ENOENT))
            return RTCP_EIO;
    }
    return RTCP_OK;
}

int carplay_pair_files_scan(const char *directory, carplay_pair_file_t *files,
                            unsigned capacity, unsigned *count, bool *more)
{
    return scan_files(false, directory, files, capacity, count, more);
}

#define AIRPLAY_PATH "/data/rt-carplay-pairings.bin"

static int load_controllers(uint8_t *blob, size_t capacity, size_t *length, void *context)
{
    (void)context;
    return carplay_file_load(AIRPLAY_PATH, blob, capacity, length);
}

static int save_controllers(const uint8_t *blob, size_t length, void *context)
{
    (void)context;
    int result = carplay_file_save(AIRPLAY_PATH, blob, length);
    /* The previous table still authorizes the forgotten controller. */
    if (result == RTCP_OK && remove(AIRPLAY_PATH ".bak") && !carplay_file_errno_is(errno, ENOENT))
        return RTCP_EIO;
    return result;
}

static int controllers(const carplay_pair_file_t *target, carplay_pair_file_t *devices, unsigned *count)
{
    const airplay_pairing_store_backend_t backend = { .load = load_controllers, .save = save_controllers };
    int result = airplay_pairing_store_init(&backend);
    if (result != RTCP_OK)
        return result;
    if (target && target->kind == CARPLAY_PAIR_AIRPLAY)
        result = airplay_pairing_store_remove(target->identifier, target->identifier_len);
    size_t total = 0;
    int scan = airplay_pairing_store_count(&total);
    for (size_t i = 0; scan == RTCP_OK && i < total; ++i)
    {
        carplay_pair_file_t *device = &devices[*count];
        device->kind = CARPLAY_PAIR_AIRPLAY;
        scan = airplay_pairing_store_identifier(i, device->identifier, &device->identifier_len);
        if (scan == RTCP_OK)
            ++*count;
    }
    airplay_pairing_store_deinit();
    return result == RTCP_OK ? scan : result;
}

int carplay_paired_devices(const carplay_pair_file_t *target, carplay_pair_file_t *devices,
                           unsigned *count, bool *more)
{
    _Static_assert(AIRPLAY_PAIRING_STORE_MAX_CONTROLLERS < CARPLAY_PAIR_FILES_MAX, "Controller capacity");
    _Static_assert(AIRPLAY_PAIRING_STORE_MAX_IDENTIFIER_BYTES <= sizeof(devices->identifier), "Identifier size");
    *count = 0;
    *more = false;
    int result = controllers(target, devices, count);
    if (target && target->kind == CARPLAY_PAIR_USB)
    {
        if (strncmp(target->name, "rt-carplay-usb-", strlen("rt-carplay-usb-")))
            return RTCP_EINVAL;
        int rc = carplay_pair_file_forget("/data", target->name);
        if (rc != RTCP_OK)
            result = rc;
    }
#if defined(LPKG_RT_CARPLAY_LUBANLITE_BT)
    if (target && target->kind == CARPLAY_PAIR_BLUETOOTH)
    {
        int rc = rtcp_bt_lubanlite_forget_peer(target->name);
        if (rc != RTCP_OK)
            result = rc;
    }
    char peers[CARPLAY_PAIR_FILES_MAX][18];
    unsigned bonds = 0;
    int bt = rtcp_bt_lubanlite_peers(peers, CARPLAY_PAIR_FILES_MAX - *count, &bonds);
    if (bt != RTCP_OK)
        result = bt;
    for (unsigned i = 0; i < bonds; ++i)
    {
        carplay_pair_file_t *device = &devices[(*count)++];
        device->kind = CARPLAY_PAIR_BLUETOOTH;
        memcpy(device->name, peers[i], sizeof(peers[i]));
    }
#endif
    unsigned usb = 0;
    int scan = scan_files(true, "/data", devices + *count, CARPLAY_PAIR_FILES_MAX - *count, &usb, more);
    *count += usb;
    return result == RTCP_OK ? scan : result;
}

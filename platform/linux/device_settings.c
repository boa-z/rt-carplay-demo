/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "device_settings.h"
#include "pairing_files.h"
#include "ui_language.h"
#include "projection_clock.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/rtc.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>
#ifndef PROJECTION_AA_ONLY
#include "gnss_demo.h"
#include "phone_cover.h"
#endif

LV_FONT_DECLARE(carplay_ui_15);
LV_FONT_DECLARE(carplay_ui_18);
static struct
{
    const demo_options_t *options;
    lv_obj_t *status, *keyboard, *alias, *clock, *date, *time, *zone, *server;
    int offset;
    bool automatic, syncing;
#ifndef PROJECTION_AA_ONLY
    cp_client *client;
    cp_details details;
    lv_obj_t *coordinates[4], *speed, *location, *counts;
    uint64_t next_clock;
    uint32_t shown;
#endif
} settings;

static void message(const char *text)
{
    carplay_ui_set_text(settings.status, text);
}

static bool save(const char *key, const char *value)
{
    char path[256];
    return snprintf(path, sizeof(path), "%s/%s", settings.options->directory, key) < (int)sizeof(path) &&
           carplay_file_save(path, (const uint8_t *)value, strlen(value)) == PROJECTION_OK;
}

static void load(const char *key, char *value, size_t capacity, const char *fallback)
{
    char path[256];
    size_t length;
    if (snprintf(path, sizeof(path), "%s/%s", settings.options->directory, key) < (int)sizeof(path) &&
        carplay_file_load(path, (uint8_t *)value, capacity - 1, &length) == PROJECTION_OK && length)
        value[length] = 0;
    else
        snprintf(value, capacity, "%s", fallback);
}

static void close_keyboard(lv_event_t *event)
{
    (void)event;
    if (settings.keyboard)
    {
        lv_keyboard_set_textarea(settings.keyboard, NULL);
        lv_obj_add_flag(settings.keyboard, LV_OBJ_FLAG_HIDDEN);
    }
}

static void edit_field(lv_event_t *event)
{
    lv_obj_t *input = lv_event_get_target_obj(event);
    lv_obj_t *page = lv_obj_get_parent(input);
    if (!settings.keyboard)
    {
        settings.keyboard = lv_keyboard_create(page);
        lv_obj_set_size(settings.keyboard, CARPLAY_SETTINGS_DETAIL_WIDTH - 4, 180);
        lv_obj_align(settings.keyboard, LV_ALIGN_TOP_LEFT, 0, 204);
        static const char *numbers[] = { "1", "2", "3", "-", "\n", "4", "5", "6", "+", "\n",
                                         "7", "8", "9", ":", "\n", LV_SYMBOL_CLOSE, "0", ".", LV_SYMBOL_BACKSPACE, LV_SYMBOL_OK, "" };
        static const lv_buttonmatrix_ctrl_t widths[] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
        lv_keyboard_set_map(settings.keyboard, LV_KEYBOARD_MODE_USER_1, numbers, widths);
        lv_obj_add_event_cb(settings.keyboard, close_keyboard, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(settings.keyboard, close_keyboard, LV_EVENT_CANCEL, NULL);
        carplay_ui_style(settings.keyboard, CARPLAY_STYLE_CARD);
        carplay_ui_style_part(settings.keyboard, CARPLAY_STYLE_INPUT, LV_PART_ITEMS);
    }
    if (lv_obj_get_parent(settings.keyboard) != page)
        lv_obj_set_parent(settings.keyboard, page);
    lv_obj_move_foreground(settings.keyboard);
    lv_keyboard_set_mode(settings.keyboard, lv_textarea_get_accepted_chars(input) ? LV_KEYBOARD_MODE_USER_1 : LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_keyboard_set_textarea(settings.keyboard, input);
    lv_obj_remove_flag(settings.keyboard, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *label(lv_obj_t *page, const char *text, int x, int y, int width)
{
    return carplay_launcher_label(page, text, x, y, width, &carplay_ui_15, CARPLAY_STYLE_TEXT);
}

static lv_obj_t *field(lv_obj_t *page, const char *title, int x, int y, int width, unsigned limit, const char *allowed)
{
    if (title)
        label(page, title, x, y, width);
    lv_obj_t *input = lv_textarea_create(page);
    lv_obj_set_pos(input, x, y + 24);
    lv_obj_set_size(input, width, 48);
    lv_textarea_set_one_line(input, true);
    lv_textarea_set_max_length(input, limit);
    lv_textarea_set_accepted_chars(input, allowed);
    lv_obj_set_style_text_font(input, &carplay_ui_18, LV_PART_MAIN);
    carplay_ui_style(input, CARPLAY_STYLE_INPUT);
    lv_obj_add_event_cb(input, edit_field, LV_EVENT_CLICKED, NULL);
    return input;
}

static lv_obj_t *button(lv_obj_t *page, const char *title, int x, int y, int width, lv_event_cb_t handler, uintptr_t value)
{
    lv_obj_t *item = carplay_launcher_panel(page, x, y, width, 48, 9, CARPLAY_STYLE_CARD_ALT);
    lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
    carplay_ui_style_part(item, CARPLAY_STYLE_ACCENT_CARD, LV_STATE_PRESSED);
    lv_obj_center(label(item, title, 0, 0, 0));
    lv_obj_add_event_cb(item, handler, LV_EVENT_CLICKED, (void *)value);
    return item;
}

static void save_alias(lv_event_t *event)
{
    (void)event;
    const char *name = lv_textarea_get_text(settings.alias);
    if (!*name || strlen(name) > 32 || strspn(name, " ") == strlen(name) || strpbrk(name, "\r\n\t"))
    {
        message("Invalid Bluetooth name");
        return;
    }
    close_keyboard(NULL);
    message(save("bluetooth-name", name) ? "Saved. Restart the receiver to apply." : "Settings not saved.");
}

static void format_zone(char text[8])
{
    unsigned offset = (unsigned)abs(settings.offset) % 1440;
    snprintf(text, 8, "%c%02u:%02u", settings.offset < 0 ? '-' : '+', offset / 60, offset % 60);
}

static bool apply_time(int64_t seconds)
{
    if (seconds < 1577836800 || seconds >= 4102444800LL ||
        clock_settime(CLOCK_REALTIME, &(struct timespec){ .tv_sec = seconds }) < 0)
        return false;
    int rtc = open("/dev/rtc0", O_RDWR | O_CLOEXEC);
    if (rtc >= 0)
    {
        struct tm utc;
        time_t now = seconds;
        if (gmtime_r(&now, &utc))
        {
            struct rtc_time hardware = { .tm_year = utc.tm_year, .tm_mon = utc.tm_mon, .tm_mday = utc.tm_mday, .tm_hour = utc.tm_hour, .tm_min = utc.tm_min, .tm_sec = utc.tm_sec };
            if (ioctl(rtc, RTC_SET_TIME, &hardware) < 0)
                perror("HMI: RTC_SET_TIME");
        }
        close(rtc);
    }
    return true;
}

static bool save_clock(bool automatic, int offset)
{
    char mode[32];
    snprintf(mode, sizeof(mode), "%d %d", automatic, offset);
    if (!save("clock-mode", mode))
        return false;
    settings.automatic = automatic;
    settings.offset = offset;
    return true;
}

static void manual_time(lv_event_t *event)
{
    (void)event;
    if (settings.syncing)
        return;
    const char *zone = lv_textarea_get_text(settings.zone);
    char datetime[32], check[32];
    snprintf(datetime, sizeof(datetime), "%s %s", lv_textarea_get_text(settings.date), lv_textarea_get_text(settings.time));
    int h, m;
    struct tm local = { 0 };
    const char *format = "%Y-%m-%d %H:%M:%S";
    char *end = strptime(datetime, format, &local);
    time_t seconds = timegm(&local);
    strftime(check, sizeof(check), format, &local);
    if (!end || *end || strcmp(check, datetime) || strlen(zone) != 6 || (*zone != '+' && *zone != '-') ||
        strspn(zone + 1, "0123456789") != 2 || zone[3] != ':' || strspn(zone + 4, "0123456789") != 2 ||
        sscanf(zone + 1, "%2d:%2d", &h, &m) != 2 || h < 0 || m < 0 || m > 59 ||
        h * 60 + m > (*zone == '-' ? 720 : 840))
    {
        message("Invalid date, time or UTC offset");
        return;
    }
    int offset = (h * 60 + m) * (*zone == '-' ? -1 : 1);
    close_keyboard(NULL);
    if (!apply_time(seconds - offset * 60))
        message("Unable to set clock");
    else
        message(save_clock(false, offset) ? "Clock updated" : "Settings not saved.");
}

/* The worker only resolves and samples the server. Apply the result on the
 * HMI thread, where the clock mode and timezone are owned. */
static atomic_llong network_sample;
static char server_name[128];
static void *sample_server(void *unused)
{
    (void)unused;
    struct addrinfo hints = { .ai_socktype = SOCK_DGRAM, .ai_family = AF_INET }, *list;
    if (getaddrinfo(server_name, "123", &hints, &list))
    {
        atomic_store(&network_sample, -1);
        return NULL;
    }
    int fd = socket(list->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    uint8_t request[48] = { 0x23 }, reply[512];
    struct pollfd poller = { .fd = fd, .events = POLLIN };
    int64_t sample = -2;
    if (fd >= 0 && connect(fd, list->ai_addr, list->ai_addrlen) == 0 && getrandom(request + 40, 8, 0) == 8 &&
        send(fd, request, sizeof(request), 0) == sizeof(request) && poll(&poller, 1, 3500) > 0 &&
        recv(fd, reply, sizeof(reply), 0) >= 48 && (reply[0] & 7) == 4 && (reply[0] >> 6) != 3 &&
        reply[1] && reply[1] < 16 && !memcmp(reply + 24, request + 40, 8))
    {
        uint32_t stamp;
        memcpy(&stamp, reply + 40, sizeof(stamp));
        sample = stamp ? (uint32_t)(ntohl(stamp) - 2208988800U) : -2LL;
        if (sample < 1577836800 || sample >= 4102444800LL)
            sample = -2;
    }
    if (fd >= 0)
        close(fd);
    freeaddrinfo(list);
    atomic_store(&network_sample, sample);
    return NULL;
}

static void sync_time(lv_event_t *event)
{
    (void)event;
    if (settings.syncing)
        return;
    close_keyboard(NULL);
    const char *host = lv_textarea_get_text(settings.server);
    if (!*host || strlen(host) >= sizeof(server_name) || strspn(host, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") != strlen(host))
    {
        message("Invalid server address.");
        return;
    }
    if (!save("time-server", host))
    {
        message("Could not save the time server.");
        return;
    }
    strcpy(server_name, host);
    atomic_store(&network_sample, 0);
    pthread_t worker;
    if (pthread_create(&worker, NULL, sample_server, NULL))
    {
        message("Network time unavailable");
        return;
    }
    pthread_detach(worker);
    settings.syncing = true;
    message("Synchronizing network time...");
}

#ifndef PROJECTION_AA_ONLY
void linux_phone_details(cp_client *client, const cp_details *details)
{
    if (!client || !details || settings.details.session != details->session)
    {
        settings.next_clock = 0;
        settings.shown = UINT32_MAX;
    }
    settings.client = client;
    settings.details = details ? *details : (cp_details){ 0 };
    uint64_t now = projection_now_ms();
    if (!settings.automatic || !details || !details->utc || settings.syncing || now < settings.next_clock)
        return;
    settings.next_clock = now + 60000;
    if (llabs(time(NULL) - details->utc) > 1 && !apply_time(details->utc))
    {
        message("Unable to set clock");
        return;
    }
    if (details->has_zone && details->offset_minutes != settings.offset && !save_clock(true, details->offset_minutes))
        message("Settings not saved.");
}

void linux_phone_media(carplay_phone_hub_t *hub, carplay_dashboard_t *dashboard)
{
    /* LVGL may retain the compressed PNG by pointer. A failed COVER reply
     * must not overwrite the image that is still on screen. */
    static _Alignas(4) uint8_t bytes[2][CP_COVER_MAX];
    static unsigned front;
    cp_details *data = &settings.details;
    carplay_ui_set_text(hub->remaining, data->remaining);
    for (unsigned i = 0; i < CARPLAY_HUB_MANEUVER_ROWS; ++i)
        carplay_ui_set_text(hub->maneuvers[i], data->maneuvers[i]);
    lv_obj_update_flag(hub->lane_strip, LV_OBJ_FLAG_HIDDEN, !data->lanes[0]);
    for (unsigned i = 0; i < CARPLAY_HUB_LANES; ++i)
    {
        char direction = data->lanes[i];
        const char *arrow = direction == 'l' || direction == 'L' ? LV_SYMBOL_LEFT : direction == 'r' || direction == 'R' ? LV_SYMBOL_RIGHT
                                                                                                                         : LV_SYMBOL_UP;
        carplay_ui_set_text(hub->lanes[i], direction ? arrow : "");
        bool selected = direction >= 'A' && direction <= 'Z';
        lv_obj_set_style_text_color(hub->lanes[i], lv_color_hex(carplay_ui_color(selected ? CARPLAY_UI_ACCENT : CARPLAY_UI_MUTED)), 0);
    }
    uint32_t revision = data->artwork_revision;
    if (settings.shown == revision)
        return;
    unsigned next = front ^ 1U;
    int size = revision ? cp_client_cover(settings.client, revision, bytes[next]) : 0;
    if (size < 0)
        return;
    front = next;
    settings.shown = revision;
    present_phone_cover(hub, dashboard, bytes[front], size);
}

static void sync_phone(lv_event_t *event)
{
    (void)event;
    close_keyboard(NULL);
    if (!save_clock(true, settings.offset))
    {
        message("Settings not saved.");
        return;
    }
    settings.next_clock = 0;
    message(settings.details.utc ? "iPhone time received" : "Waiting for iPhone time");
}

static void simulate(lv_event_t *event)
{
    cp_details change = settings.details;
    change.mode = (uintptr_t)lv_event_get_user_data(event);
    if (change.mode)
    {
        int *points[] = { &change.latitude, &change.longitude, &change.end_latitude, &change.end_longitude };
        for (unsigned i = 0; i < (change.mode == 2 ? 4U : 2U); ++i)
        {
            int32_t number;
            if (!carplay_gnss_parse(lv_textarea_get_text(settings.coordinates[i]), i % 2 ? 180 : 90, &number))
            {
                message("Invalid coordinates");
                return;
            }
            *points[i] = number;
        }
        if (change.mode == 2)
        {
            change.speed = atoi(lv_textarea_get_text(settings.speed));
            if (!change.speed || change.speed > CARPLAY_GNSS_MAX_SPEED_KMH)
            {
                message("Speed must be 1 to 300 km/h");
                return;
            }
        }
    }
    close_keyboard(NULL);
    int result = cp_client_simulate(settings.client, &change);
    if (result == CP_EINVAL)
        message("Choose a different destination");
    else if (result != CP_OK)
        message("GNSS settings busy");
    else
        message(change.mode && !change.advertised ? "Reconnect wireless CarPlay" : "");
}

static void build_location(lv_obj_t *page)
{
    const char *titles[] = { "A · Latitude", "A · Longitude", "B · Latitude", "B · Longitude" };
    for (int i = 0; i < 4; ++i)
        settings.coordinates[i] = field(page, titles[i], 8 + i % 2 * 232, 8 + i / 2 * 84, 220, 11, "0123456789+-.");
    settings.speed = field(page, "Speed (km/h)", 478, 8, 200, 3, "0123456789");
    button(page, "Off", 478, 116, 200, simulate, 0);
    button(page, "Fixed point", 8, 206, 220, simulate, 1);
    button(page, "A to B", 240, 206, 220, simulate, 2);
    settings.location = label(page, "", 8, 280, 700);
    settings.counts = label(page, "", 8, 316, 700);
}
#endif

static struct
{
    lv_obj_t *mode, *networks, *password, *join, *forget, *scan, *reconnect, *status, *sharing;
    lv_obj_t *password_title, *ssid;
    bool maintenance;
    char state[32];
    uint64_t started;
} wifi;

static bool runtime_request(const char *path, const char *value)
{
    return carplay_file_save(path, (const uint8_t *)value, strlen(value)) == PROJECTION_OK;
}

static void wifi_action(lv_event_t *event)
{
    enum
    {
        MODE,
        SCAN,
        JOIN,
        RECONNECT,
        FORGET,
        SHARE
    };
    unsigned action = (uintptr_t)lv_event_get_user_data(event);
    close_keyboard(NULL);
    bool ok;
    if (action == MODE)
    {
        if (wifi.maintenance)
            ok = unlink("/run/carplay/maintenance") == 0;
        else
            ok = runtime_request("/run/carplay/maintenance", "1\n");
        lv_textarea_set_text(wifi.password, "");
    }
    else if (action == SHARE)
    {
        char value[4];
        load("share-ethernet", value, sizeof(value), "0");
        ok = save("share-ethernet", value[0] == '1' ? "0" : "1") && runtime_request("/run/carplay/reload", "1\n");
    }
    else
    {
        if (access("/run/carplay/request", F_OK) == 0)
            return;
        if (action == JOIN)
        {
            char ssid[34], hex[65], config[256];
            lv_dropdown_get_selected_str(wifi.networks, ssid, sizeof(ssid));
            const char *password = lv_textarea_get_text(wifi.password);
            size_t length = strlen(ssid);
            if (!length || length > 32 || strlen(password) < 8 || strlen(password) > 63 || strpbrk(password, "\r\n\""))
            {
                message("Check Wi-Fi mode, network and password.");
                return;
            }
            for (size_t i = 0; i < length; ++i)
                snprintf(hex + i * 2, 3, "%02x", (unsigned char)ssid[i]);
            snprintf(config, sizeof(config), "network={\n    ssid=%s\n    key_mgmt=WPA-PSK\n    psk=\"%s\"\n}\n", hex, password);
            if (!save("station.conf", config))
            {
                message("Settings not saved.");
                return;
            }
            lv_textarea_set_text(wifi.password, "");
        }
        const char *request = action == FORGET ? "forget\n" : action == SCAN ? "scan\n"
                                                                             : "join\n";
        ok = runtime_request("/run/carplay/request", request);
    }
    strcpy(wifi.state, "refresh");
    message(ok ? "Wi-Fi operation in progress..." : "Settings not saved.");
}

static void wifi_refresh(void)
{
    if (!wifi.mode)
        return;
    char state[32] = "";
    size_t length = 0;
    if (carplay_file_load("/run/carplay/wifi-state", (uint8_t *)state, sizeof(state) - 1, &length) != PROJECTION_OK || !length)
        strcpy(state, "offline");
    state[strcspn(state, "\r\n")] = 0;
    bool maintenance = access("/run/carplay/maintenance", F_OK) == 0;
    if (strcmp(state, wifi.state) || maintenance != wifi.maintenance)
    {
        strcpy(wifi.state, state);
        wifi.maintenance = maintenance;
        wifi.started = projection_now_ms();
        carplay_ui_set_text(lv_obj_get_child(wifi.mode, 0), maintenance ? "Leave STA maintenance" : "Pause CarPlay and enable Wi-Fi");
        lv_obj_t *station[] = { wifi.scan, wifi.join, wifi.reconnect, wifi.forget, wifi.networks, wifi.password, wifi.password_title };
        for (size_t i = 0; i < sizeof(station) / sizeof(station[0]); ++i)
            lv_obj_update_flag(station[i], LV_OBJ_FLAG_HIDDEN, !maintenance);
        lv_obj_update_flag(wifi.sharing, LV_OBJ_FLAG_HIDDEN, maintenance);
        lv_obj_update_flag(wifi.ssid, LV_OBJ_FLAG_HIDDEN, maintenance);
        if (!maintenance)
        {
            char name[40] = "";
            if (carplay_file_load("/run/carplay/ssid", (uint8_t *)name, sizeof(name) - 1, &length) == PROJECTION_OK)
            {
                name[strcspn(name, "\n")] = 0;
                carplay_ui_set_text(wifi.ssid, name);
            }
        }
        char value[4];
        load("share-ethernet", value, sizeof(value), "0");
        carplay_ui_set_text(lv_obj_get_child(wifi.sharing, 0), value[0] == '1' ? "Disable Ethernet sharing" : "Share Ethernet via AP");
        if (maintenance && strcmp(state, "scanning"))
        {
            char networks[1024] = "";
            if (carplay_file_load("/run/carplay/networks", (uint8_t *)networks, sizeof(networks) - 1, &length) != PROJECTION_OK)
                length = 0;
            if (length && networks[length - 1] == '\n')
                networks[--length] = 0;
            lv_dropdown_set_options(wifi.networks, length ? networks : carplay_ui_translate("No scan results"));
            lv_obj_set_state(wifi.join, LV_STATE_DISABLED, !length);
        }
        message("");
    }
    const char *status = "Wi-Fi operation in progress...";
    if (!strcmp(state, "offline"))
        status = "CarPlay access point inactive";
    else if (!strcmp(state, "failed"))
        status = "Check Wi-Fi mode, network and password.";
    else if (!strcmp(state, "ap"))
        status = access("/run/carplay/sharing", F_OK) == 0 ? "Ethernet sharing active" : "CarPlay access point active";
    else if (!strcmp(state, "scanned"))
        status = "Select a Wi-Fi network.";
    else if (!strcmp(state, "forgotten"))
        status = "Wi-Fi network forgotten.";
    else if (!strcmp(state, "connecting"))
        status = projection_now_ms() - wifi.started > 30000 ? "Wi-Fi association failed." : "Waiting for DHCP";
    if (maintenance && !strcmp(state, "connecting"))
    {
        struct ifaddrs *list;
        if (!getifaddrs(&list))
        {
            for (struct ifaddrs *p = list; p; p = p->ifa_next)
                if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET && !strcmp(p->ifa_name, settings.options->interface))
                    status = "IPv4 ready";
            freeifaddrs(list);
        }
    }
    carplay_ui_set_text(wifi.status, status);
}

static void build_wifi(lv_obj_t *page)
{
    if (!getenv("CARPLAY_MANAGED_AP") || strcmp(settings.options->directory, "/var/lib/carplay"))
        return;
    wifi.mode = button(page, "Pause CarPlay and enable Wi-Fi", 8, 82, 342, wifi_action, 0);
    wifi.scan = button(page, "Scan", 360, 82, 154, wifi_action, 1);
    wifi.networks = lv_dropdown_create(page);
    lv_obj_set_pos(wifi.networks, 8, 142);
    lv_obj_set_size(wifi.networks, 340, 48);
    lv_obj_set_style_text_font(wifi.networks, &carplay_ui_18, 0);
    lv_obj_set_style_text_font(lv_dropdown_get_list(wifi.networks), &carplay_ui_18, 0);
    lv_dropdown_set_options(wifi.networks, carplay_ui_translate("No scan results"));
    wifi.ssid = label(page, "", 8, 154, 680);
    wifi.password_title = label(page, "Wi-Fi password", 360, 132, 342);
    wifi.password = field(page, NULL, 360, 132, 342, 63, NULL);
    lv_textarea_set_password_mode(wifi.password, true);
    wifi.join = button(page, "Connect", 8, 205, 200, wifi_action, 2);
    wifi.reconnect = button(page, "Reconnect", 220, 205, 200, wifi_action, 3);
    wifi.forget = button(page, "Forget network", 432, 205, 228, wifi_action, 4);
    wifi.sharing = button(page, "Share Ethernet via AP", 8, 205, 342, wifi_action, 5);
    wifi.status = label(page, "", 8, 278, 720);
    wifi_refresh();
}

void linux_settings_enter(settings_page_t route)
{
    close_keyboard(NULL);
    if (route == SETTINGS_CLOCK)
    {
        time_t now = time(NULL) + settings.offset * 60;
        struct tm local;
        char text[32];
        if (gmtime_r(&now, &local))
        {
            strftime(text, sizeof(text), "%Y-%m-%d", &local);
            lv_textarea_set_text(settings.date, text);
            strftime(text, sizeof(text), "%H:%M:%S", &local);
            lv_textarea_set_text(settings.time, text);
        }
        format_zone(text);
        lv_textarea_set_text(settings.zone, text);
    }
#ifndef PROJECTION_AA_ONLY
    if (route == SETTINGS_GNSS && settings.location)
    {
        cp_details *d = &settings.details;
        int points[] = { d->latitude, d->longitude, d->end_latitude, d->end_longitude };
        char text[20];
        for (unsigned i = 0; i < 4; ++i)
        {
            carplay_gnss_format_coordinate(points[i], text, sizeof(text));
            lv_textarea_set_text(settings.coordinates[i], text);
        }
        snprintf(text, sizeof(text), "%u", d->speed);
        lv_textarea_set_text(settings.speed, text);
    }
#endif
}

void linux_settings_tick(settings_page_t route)
{
    if (route == SETTINGS_WIFI)
        wifi_refresh();
    long long sample = atomic_load(&network_sample);
    if (settings.syncing && sample)
    {
        settings.syncing = false;
        const char *result = "Network time unavailable";
        if (sample == -1)
            result = "Time server address could not be resolved.";
        if (sample > 0)
            result = apply_time(sample) ? "Network time synchronized" : "Unable to set clock";
        if (route == SETTINGS_CLOCK)
            message(result);
    }
#ifndef PROJECTION_AA_ONLY
    if (route == SETTINGS_GNSS && settings.location)
    {
        cp_details *d = &settings.details;
        const char *state = "Simulation off";
        if (!(cp_client_capabilities(settings.client) & CP_CAP_SIMULATION))
            state = settings.client ? "Serial GNSS active" : "Not connected";
        else if (d->mode)
        {
            state = "Waiting for GNSS request";
            if (!d->advertised)
                state = "Reconnect wireless CarPlay";
            else if (d->requested)
                state = d->mode == 1 ? "Fixed point" : d->motion == CARPLAY_GNSS_ARRIVED ? "Arrived at B"
                                                                                         : "Moving from A to B";
        }
        carplay_ui_set_text(settings.location, state);
        lv_label_set_text_fmt(settings.counts, "GGA / RMC / PASCD   %u     %s   %u", d->sent, carplay_ui_translate("Failed"), d->failed);
    }
#endif
}

void linux_clock_display(lv_obj_t *clock, carplay_phone_details_t *phone)
{
    time_t seconds = time(NULL) + settings.offset * 60;
    struct tm local;
    char text[64], zone[8];
    if (!gmtime_r(&seconds, &local))
        return;
    strftime(text, sizeof(text), "%H:%M", &local);
    carplay_ui_set_text(clock, text);
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
    carplay_ui_set_text(phone->clock, text);
    format_zone(zone);
    const char *mode = "Manual clock";
#ifndef PROJECTION_AA_ONLY
    if (settings.automatic && !settings.options->aa_pair_display)
        mode = settings.details.utc ? "iPhone time received" : "Waiting for iPhone time";
#endif
    carplay_ui_set_text(phone->clock_mode, mode);
    lv_label_set_text_fmt(settings.clock, "%s   UTC%s   %s", text, zone, carplay_ui_translate(mode));
}

void linux_settings_build(const demo_options_t *options, lv_obj_t **pages, lv_obj_t *status, unsigned routes)
{
    settings.options = options;
    settings.status = status;
    char value[128];
    load("clock-mode", value, sizeof(value), "");
    int automatic, offset;
    if (sscanf(value, "%d %d", &automatic, &offset) == 2 && offset >= -720 && offset <= 840)
    {
        settings.offset = offset;
        settings.automatic = automatic == 1;
    }
    else
    {
        time_t now = time(NULL);
        struct tm local;
        if (localtime_r(&now, &local))
            settings.offset = local.tm_gmtoff / 60;
    }
    lv_obj_t *page = pages[SETTINGS_CLOCK];
    settings.clock = label(page, "", 8, 4, 720);
    settings.date = field(page, "Date", 8, 38, 178, 10, "0123456789-");
    settings.time = field(page, "Time", 196, 38, 145, 8, "0123456789:");
    settings.zone = field(page, "UTC offset", 351, 38, 130, 6, "0123456789+-:");
    button(page, "Apply", 491, 62, 174, manual_time, 0);
    settings.server = field(page, "Time server", 8, 119, 333, 100, NULL);
    load("time-server", value, sizeof(value), "pool.ntp.org");
    lv_textarea_set_text(settings.server, value);
    button(page, "Sync via network", 351, 143, 180, sync_time, 0);
#ifndef PROJECTION_AA_ONLY
    if (!options->aa_pair_display)
        button(page, "Sync with iPhone", 8, 216, 220, sync_phone, 0);
    if (routes & CARPLAY_SETTINGS_ROUTE(SETTINGS_GNSS))
        build_location(pages[SETTINGS_GNSS]);
#endif
    if (routes & CARPLAY_SETTINGS_ROUTE(SETTINGS_WIFI))
        build_wifi(pages[SETTINGS_WIFI]);
    if (routes & CARPLAY_SETTINGS_ROUTE(SETTINGS_BLUETOOTH))
    {
        page = pages[SETTINGS_BLUETOOTH];
        settings.alias = field(page, "Bluetooth name", 8, 103, 415, 32, NULL);
        load("bluetooth-name", value, 33, "Luban CarPlay");
        lv_textarea_set_text(settings.alias, value);
        button(page, "Apply", 441, 127, 164, save_alias, 0);
    }
}

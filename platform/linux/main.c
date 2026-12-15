#define _GNU_SOURCE
#include "linux_demo.h"
#include "projection_lock.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <ifaddrs.h>
#include <linux/rtnetlink.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PROJECTION_AA_ONLY
#include "airplay_info_plist.h"
#include "airplay_pairing_store.h"
#include "airplay_txt.h"
#include "connection_retry.h"
#include "mdns_responder.h"
#include "mbedtls/platform_util.h"
#include "rtcp/version.h"
#include "rtcp_linux.h"
#include "receiver_session.h"
#include "projection_lifecycle.h"
#include "service_ipc.h"

#include "../../assets/rt-carplay-oem-png.h"

static const rtcp_oem_icon_t demo_oem_icon = {
    .png = carplay_demo_oem_icon_png,
    .png_len = sizeof(carplay_demo_oem_icon_png),
    .width_pixels = CARPLAY_DEMO_OEM_ICON_SIZE,
    .height_pixels = CARPLAY_DEMO_OEM_ICON_SIZE,
};

static const char demo_name[] = "Luban CarPlay";
static char active_interface[IF_NAMESIZE];
static struct rtcp_net network;
#endif
volatile sig_atomic_t demo_stop;

static void stop(int signal_number)
{
    (void)signal_number;
    demo_stop = 1;
}

#ifndef PROJECTION_AA_ONLY
static int listen_on_interface(uint8_t family, uint16_t port)
{
    return rtcp_net_linux_listen_on(family, port, active_interface);
}

static int udp_on_interface(uint8_t family, uint16_t port, bool reuse)
{
    return rtcp_net_linux_udp_open_on(family, port, reuse, active_interface);
}

static int join_on_interface(int fd, const uint8_t group[4])
{
    struct ip_mreqn request = { .imr_ifindex = (int)if_nametoindex(active_interface) };
    memcpy(&request.imr_multiaddr, group, 4);
    return request.imr_ifindex != 0 &&
                   setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &request, sizeof(request)) == 0 &&
                   setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &request, sizeof(request)) == 0
               ? RTCP_OK
               : RTCP_EIO;
}

static bool lan_address(const char *interface, char address[64])
{
    struct ifaddrs *addresses;
    if (getifaddrs(&addresses) != 0)
        return false;
    bool found = false;
    for (struct ifaddrs *entry = addresses; entry; entry = entry->ifa_next)
    {
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET ||
            !(entry->ifa_flags & IFF_UP) || strcmp(entry->ifa_name, interface) != 0)
            continue;
        const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)entry->ifa_addr;
        found = inet_ntop(AF_INET, &ipv4->sin_addr, address, 64) != NULL;
        break;
    }
    freeifaddrs(addresses);
    return found;
}

static int watch_addresses(void)
{
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (fd >= 0)
    {
        struct sockaddr_nl address = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR };
        if (bind(fd, (const struct sockaddr *)&address, sizeof(address)) != 0)
        {
            close(fd);
            fd = -1;
        }
    }
    return fd;
}

static bool addresses_changed(int fd)
{
    bool changed = false;
    for (unsigned batch = 0; batch < 16; ++batch)
    {
        uint8_t buffer[4096];
        ssize_t got = recv(fd, buffer, sizeof(buffer), 0);
        if (got <= 0)
            return changed || errno == ENOBUFS;
        changed = true;
    }
    return changed;
}

static mdns_responder_t *advertise(const demo_endpoint_t *endpoint,
                                   const demo_identity_t *identity,
                                   const airplay_info_plist_config_t *info, uint16_t port)
{
    char features[32], host[32];
    if (!airplay_txt_format_features(airplay_info_plist_features(info), features, sizeof(features)))
        return NULL;
    snprintf(host, sizeof(host), "luban-%.12s", identity->public_key);
    airplay_txt_config_t text = {
        .device_id = identity->device_id,
        .public_key = identity->public_key,
        .pairing_id = identity->device_id,
        .features = features,
        .model = info->model,
        .source_version = AIRPLAY_INFO_DEFAULT_SOURCE_VERSION,
        .protocol_version = "1.1",
    };
    airplay_txt_record_t records[AIRPLAY_TXT_MAX_RECORDS];
    size_t count = airplay_txt_build(&text, records, AIRPLAY_TXT_MAX_RECORDS);
    uint8_t txt[768];
    mdns_responder_config_t config = {
        .host_name = host,
        .instance_name = demo_name,
        .port = port,
        .txt = txt,
        .txt_len = airplay_txt_encode(records, count, txt, sizeof(txt)),
    };
    if (!config.txt_len || inet_pton(AF_INET, endpoint->address, config.ipv4) != 1)
        return NULL;
    mdns_responder_t *responder = mdns_responder_create(&config);
    if (responder && mdns_responder_open(responder, &network) == RTCP_OK)
        return responder;
    mdns_responder_destroy(responder);
    return NULL;
}

#endif
static void usage(FILE *stream)
{
#ifdef PROJECTION_ANDROIDAUTO
    fprintf(stream, "rt-carplay-demo androidauto-tcp PORT CERT.pem KEY.pem CA.pem PEER_NAME > video.h264\n");
#ifdef ANDROID_AUTO_WIRELESS
    fprintf(stream, "rt-carplay-demo androidauto-wireless IFACE --bootstrap-only [--pair] [--channel 36|6]\n");
    fprintf(stream, "rt-carplay-demo androidauto-wireless IFACE CERT.pem KEY.pem CA.pem PEER_NAME [--pair] [--channel 36|6] > video.h264\n");
    fprintf(stream, "  --pair temporarily enables hci0 as Luban-AA. Confirm pairing and service requests on this terminal.\n");
    fprintf(stream, "  --listen keeps RFCOMM available after pairing closes. --hfp runs BlueALSA Hands-Free on hci0. Both require a pairing agent.\n");
#ifdef CARPLAY_LVGL
    fprintf(stream, "  --pair-display confirms BlueZ requests on the local dashboard instead of stdin.\n");
#endif
#endif
    fprintf(stream, "  Add --trust ca-hostname|android-auto-ca|cert-pinning after PEER_NAME; use - as PEER_NAME outside ca-hostname.\n");
    fprintf(stream, "  cert-pinning also requires --peer-sha256 64_HEX_DIGITS.\n");
    fprintf(stream, "  Add --state-dir DIR to select the shared receiver state directory.\n");
    fprintf(stream, "  --discovery-info adds development board metadata to Service Discovery.\n");
#ifdef CARPLAY_ALSA
    fprintf(stream, "  Add --playback PCM to enable Android Auto media, system and speech audio.\n");
    fprintf(stream, "  --capture auto probes the default microphone. --capture PCM requires that device. --playback off disables playback.\n");
    fprintf(stream, "  Use --mic-status-first for peers expecting status/session and START.\n");
#endif
#ifdef CARPLAY_LVGL
    fprintf(stream, "  Add --dashboard after PEER_NAME to display Android Auto media on the local Phone Hub.\n");
#ifdef PROJECTION_AIC_DISPLAY
    fprintf(stream, "  Add --display to present video through the ArtInChip decoder and Launcher.\n");
#endif
#endif
#ifdef CARPLAY_USB
    fprintf(stream, "rt-carplay-demo androidauto-usb auto|BUS-PORT[.PORT] CERT.pem KEY.pem CA.pem PEER_NAME > video.h264\n");
#endif
#endif
#ifndef PROJECTION_AA_ONLY
    fprintf(stream, "carplayd [--wired | --lan IFACE] [--headless]\n"
                    "  --wireless AP_IFACE --ap-config FILE --bluetooth-adapter hci0\n"
                    "  --state-dir DIR --i2c DEVICE\n"
                    "  --mfi-mode hardware|software|auto --mfi-cert DER --mfi-key DER --mfi-protocol 2|3\n"
                    "  --playback PCM --capture PCM --port PORT --width PX --height PX --fps 30|60 --gnss TTY\n"
                    "  --help --version\n");
#endif
}

static bool number(const char *text, unsigned long maximum, unsigned long *value)
{
    if (text[0] < '0' || text[0] > '9')
        return false;
    char *end;
    errno = 0;
    *value = strtoul(text, &end, 10);
    return errno == 0 && *end == '\0' && *value != 0 && *value <= maximum;
}

#ifndef PROJECTION_AA_ONLY
static bool same_endpoint(const demo_endpoint_t *left, const demo_endpoint_t *right)
{
    return left->generation == right->generation && !strcmp(left->interface, right->interface) &&
           !strcmp(left->address, right->address);
}

static void invalidate_session(demo_service_ipc_t *ipc)
{
    ++ipc->status.session;
    demo_ipc_reset_video(ipc);
    demo_track_update(&(rtcp_now_playing_details_t){ .invalidated = true }, NULL);
    demo_phone_update(&(rtcp_phone_status_t){ .kind = RTCP_PHONE_STATUS_INVALIDATED }, NULL);
    demo_route_update(&(rtcp_route_details_t){ .invalidated = true }, NULL);
}

static void stop_advertising(mdns_responder_t **mdns)
{
    if (*mdns)
    {
        mdns_responder_close(*mdns, &network);
        mdns_responder_destroy(*mdns);
        *mdns = NULL;
    }
}

static int close_listener(demo_service_ipc_t *ipc, rtcp_receiver_t **receiver, mdns_responder_t **mdns,
                          const demo_endpoint_t *active, rtcp_receiver_state_t *previous)
{
#ifdef CARPLAY_USB
    if (active->generation)
        demo_wired_publish(active->generation, 0, &(rtcp_receiver_state_t){ 0 });
#endif
#ifdef CARPLAY_BLUEZ
    if (!active->generation && (ipc->status.flags & DEMO_WIRELESS))
        demo_wireless_step(NULL, NULL, false);
#endif
    stop_advertising(mdns);
    invalidate_session(ipc);
    ipc->receiver = NULL;
    int result = carplay_session_close(receiver);
    if (result != RTCP_OK)
        fprintf(stderr, "carplay: close on %s failed (%d)\n", active->interface, result);
    *previous = (rtcp_receiver_state_t){ 0 };
    return result;
}

static void publish_status(demo_service_ipc_t *ipc, const rtcp_receiver_state_t *state, bool wired,
                           const demo_options_t *options, const airplay_info_plist_config_t *info)
{
    carplay_phone_track_t track;
    demo_phone_status_t phone;
    demo_route_t route;
    demo_phone_snapshot(&track, &phone, &route);
    demo_service_status_t status = {
        .flags = (state->running ? DEMO_RUNNING : 0) | (state->transport_connected ? DEMO_TRANSPORT : 0) |
                 (state->authenticated ? DEMO_AUTHENTICATED : 0) | (state->session_established ? DEMO_SESSION : 0) |
                 (state->video_ready ? DEMO_VIDEO : 0) | (state->audio_ready ? DEMO_AUDIO : 0) |
                 (state->input_ready ? DEMO_INPUT : 0) | (wired ? DEMO_WIRED : 0) |
                 (options->wireless ? DEMO_WIRELESS : 0) | (track.playing ? DEMO_PLAYING : 0) |
                 (phone.has_battery ? DEMO_BATTERY : 0) | (phone.has_charging ? DEMO_CHARGING : 0) |
                 (phone.has_signal ? DEMO_SIGNAL : 0) | (phone.has_call ? DEMO_CALL : 0) |
                 (phone.airplane ? DEMO_AIRPLANE : 0),
        .owner = rtcp_receiver_get_projection_owner(ipc->receiver),
        .stream = rtcp_receiver_get_projection_stream_generation(ipc->receiver),
        .session = ipc->status.session,
        .host_ui = ipc->status.host_ui,
        .passkey = -1,
        .width = info->width_pixels,
        .height = info->height_pixels,
        .fps = info->max_fps,
        .battery = phone.battery,
        .charging = phone.charging,
        .signal = phone.signal,
        .call = phone.call,
    };
#ifdef CARPLAY_BLUEZ
    status.passkey = demo_wireless_passkey();
    status.pairing = demo_wireless_pairing_id();
#endif
    memcpy(status.title, track.title, sizeof(status.title));
    memcpy(status.artist, track.artist, sizeof(status.artist));
    memcpy(status.carrier, phone.carrier, sizeof(status.carrier));
    memcpy(status.road, route.road, sizeof(status.road));
    memcpy(status.destination, route.destination, sizeof(status.destination));
    memcpy(status.distance, route.distance, sizeof(status.distance));
    demo_ipc_publish(ipc, &status);
}

static int run(demo_options_t *options)
{
    rtcp_receiver_config_t config = { 0 };
    demo_identity_t identity = { 0 };
    demo_mfi_t *mfi = NULL;
    rtcp_receiver_t *receiver = NULL;
    mdns_responder_t *mdns = NULL;
    int route_watch = -1;
    demo_service_ipc_t ipc;
    int result = demo_ipc_open(&ipc, options->directory);
    if (result != RTCP_OK)
        return result;
    airplay_info_plist_config_t info = {
        .device_id = identity.device_id,
        .name = demo_name,
        .model = "ArtInChip",
        .width_pixels = options->width,
        .height_pixels = options->height,
        .max_fps = options->fps,
        .oem_icons = &demo_oem_icon,
        .oem_icon_count = 1,
        .oem_icon_label = "rt-carplay",
    };
    publish_status(&ipc, &(rtcp_receiver_state_t){ 0 }, false, options, &info);
    result = demo_identity_open(&identity, options->directory, &config.platform.pairing);
    if (result != RTCP_OK)
    {
        fprintf(stderr, "carplay: could not load identity and pair records (%d)\n", result);
        goto done;
    }
    if (options->wired || options->wireless || options->mfi_mode != DEMO_MFI_DEFAULT)
        result = demo_mfi_open(options, &mfi);
    if (result != RTCP_OK)
        goto done;
    if (demo_stop)
    {
        result = RTCP_OK;
        goto done;
    }
    options->mfi_provider = demo_mfi_provider(mfi);
    config.platform.mfi_provider = options->mfi_provider;
    demo_boot_mark("receiver-identity");
    if (options->gnss && !demo_gnss_open(options->gnss))
        fprintf(stderr, "carplay: GNSS unavailable on %s\n", options->gnss);
    bool playback = false, capture = false;
#ifdef CARPLAY_ALSA
    uint64_t audio_report_at = 0;
    if (!options->headless)
        demo_audio_open(options, &config.media, &playback, &capture);
#endif
    config.media.on_video = demo_ipc_video;
    config.media.video_context = &ipc;
    info.audio_output = playback;
    info.audio_input = capture;
    info.audio_compressed = playback;
    uint8_t plist[AIRPLAY_INFO_PLIST_MAX_BYTES];
    network = rtcp_net_linux;
    network.listen = listen_on_interface;
    network.udp_open = udp_on_interface;
    network.udp_join = join_on_interface;
    config.platform.net = &network;
    config.platform.os = &rtcp_os_linux;
    config.platform.info_plist = plist;
    config.port = options->port;
    const carplay_session_callbacks_t callbacks = {
        .now_playing = demo_track_update,
        .host_ui = demo_ipc_host_ui,
        .context = &ipc,
    };
    demo_endpoint_t active = { 0 }, candidate = { 0 };
    rtcp_receiver_state_t previous = { 0 };
    carplay_connection_retry_t retry = { 0 };
    uint64_t advertise_after = 0;
    uint64_t address_rescan = 0;
    demo_endpoint_t lan = { 0 };
    if (options->interface)
    {
        route_watch = watch_addresses();
        snprintf(lan.interface, sizeof(lan.interface), "%s", options->interface);
    }
#ifdef CARPLAY_BLUEZ
    bool wireless_ready = false;
    uint64_t wireless_retry = 0;
#endif
#ifdef CARPLAY_USB
    bool wired_ready = false;
    uint64_t wired_retry = 0;
    uint64_t wired_layout_retry_until = 0;
#endif
    while (!demo_stop)
    {
        uint64_t now = rtcp_os_linux.now_ms();
        demo_endpoint_t usb = { 0 };
#ifdef CARPLAY_USB
        if (options->wired && !wired_ready && now >= wired_retry)
        {
            wired_ready = demo_wired_start(options, &identity) == RTCP_OK;
            if (!wired_ready)
                fprintf(stderr, "carplay: cannot start USB host worker, retrying\n");
            wired_retry = now + 3000;
        }
        if (wired_ready)
            demo_wired_snapshot(&usb);
#endif
#ifdef CARPLAY_BLUEZ
        if (options->wireless && !wireless_ready && now >= wireless_retry)
        {
            wireless_ready = demo_wireless_configure(options, &identity) == RTCP_OK;
            if (!wireless_ready)
                fprintf(stderr, "carplay: waiting for valid AP configuration %s\n", options->ap_config);
            else
                address_rescan = 0;
            wireless_retry = now + 1000;
        }
#endif
        if ((!options->wired
#ifdef CARPLAY_BLUEZ
             || wireless_ready
#endif
             ) &&
            ((route_watch >= 0 && addresses_changed(route_watch)) || now >= address_rescan))
        {
            if (!lan_address(options->interface, lan.address))
                lan.address[0] = '\0';
            address_rescan = now + (route_watch >= 0 ? 5000 : 500);
        }
        bool lan_ready = lan.address[0] != 0;
#ifdef CARPLAY_USB
        lan_ready = lan_ready && now >= wired_layout_retry_until;
#endif
        projection_transport owner = PROJECTION_IDLE;
        if (receiver && (previous.transport_connected || previous.session_established) &&
            same_endpoint(&active, active.generation ? &usb : &lan))
            owner = active.generation ? PROJECTION_USB : PROJECTION_WIRELESS;
        projection_transport selected = projection_select(owner, usb.address[0] != 0, lan_ready, false);
        demo_endpoint_t endpoint = { 0 };
        if (selected == PROJECTION_USB)
            endpoint = usb;
        else if (selected == PROJECTION_WIRELESS)
            endpoint = lan;

        bool layout_changed = info.width_pixels != options->width || info.height_pixels != options->height ||
                              info.max_fps != options->fps;
        if (layout_changed)
        {
            info.width_pixels = options->width;
            info.height_pixels = options->height;
            info.max_fps = options->fps;
            fprintf(stderr, "carplay: renegotiating display %ux%u @ %u fps\n",
                    info.width_pixels, info.height_pixels, info.max_fps);
        }
        if (layout_changed || !same_endpoint(&candidate, &endpoint))
        {
            candidate = endpoint;
            retry = (carplay_connection_retry_t){ 0 };
        }
        if (receiver && (layout_changed || !same_endpoint(&active, &endpoint)))
        {
#ifdef CARPLAY_USB
            if (layout_changed && active.generation && active.generation == endpoint.generation)
            {
                demo_wired_reconnect(active.generation);
                wired_layout_retry_until = now + 5000;
                endpoint = (demo_endpoint_t){ 0 };
            }
#endif
            result = close_listener(&ipc, &receiver, &mdns, &active, &previous);
            if (result != RTCP_OK)
                goto done;
        }
        if (!receiver && endpoint.address[0] && !carplay_retry_remaining(&retry, (uint32_t)now))
        {
            info.width_physical_mm = (uint16_t)((200U * info.width_pixels + 512U) / 1024U);
            if (!airplay_info_plist_build(&info, plist, sizeof(plist), &config.platform.info_plist_len))
            {
                result = RTCP_EINVAL;
                goto done;
            }
            memcpy(active_interface, endpoint.interface, sizeof(active_interface));
            config.family = endpoint.generation ? RTCP_AF_INET6 : RTCP_AF_INET;
#ifdef CARPLAY_ALSA
            if (playback)
                demo_audio_transport(options->wireless && !endpoint.generation);
#endif
            config.iap2 = (rtcp_iap2_backend_t){ 0 };
#ifdef CARPLAY_BLUEZ
            if (options->wireless && !endpoint.generation)
                demo_wireless_backend(&config.iap2);
#endif
            result = carplay_session_open(&receiver, &config, &callbacks);
            if (result != RTCP_OK)
            {
                fprintf(stderr, "carplay: listen on %s failed (%d)\n", active_interface, result);
                carplay_retry_schedule(&retry, (uint32_t)now, result);
                result = carplay_session_close(&receiver);
                if (result != RTCP_OK)
                    goto done;
            }
            else
            {
                active = endpoint;
                ipc.receiver = receiver;
                ++ipc.status.session;
                fprintf(stderr, "carplay: RTSP ready on %s [%s]:%u, display %ux%u @ %u fps\n", active.interface,
                        active.address, rtcp_receiver_port(receiver), info.width_pixels, info.height_pixels, info.max_fps);
                demo_boot_mark(active.generation ? "wired-listener" : options->wireless ? "wireless-listener"
                                                                                        : "lan-listener");
                advertise_after = 0;
            }
        }
        if (receiver && !active.generation && !mdns && now >= advertise_after)
        {
            mdns = advertise(&active, &identity, &info, rtcp_receiver_port(receiver));
            if (!mdns)
                fprintf(stderr, "carplay: mDNS unavailable on %s\n", active.interface);
            else
                demo_boot_mark(options->wireless ? "wireless-mdns" : "lan-mdns");
            advertise_after = now + 2000;
        }
#ifdef CARPLAY_BLUEZ
        if (wireless_ready)
            demo_wireless_step(receiver, active.address, mdns != NULL);
#endif
        rtcp_receiver_state_t state = { 0 };
        if (receiver)
        {
            int error = rtcp_receiver_poll(receiver, 5);
            if (demo_stop)
                break;
            if (error == RTCP_OK)
                error = rtcp_receiver_get_state(receiver, &state);
            if (error != RTCP_OK || !state.running)
            {
                if (error == RTCP_OK)
                    error = RTCP_ESTATE;
                fprintf(stderr, "carplay: receiver on %s failed (%d), retrying\n", active.interface, error);
                carplay_retry_schedule(&retry, (uint32_t)now, error);
                result = close_listener(&ipc, &receiver, &mdns, &active, &previous);
                if (result != RTCP_OK)
                    goto done;
                state = (rtcp_receiver_state_t){ 0 };
            }
            else if (state.session_established)
                retry = (carplay_connection_retry_t){ 0 };
            if (state.input_ready && !previous.input_ready)
                demo_boot_mark(active.generation ? "wired-session" : options->wireless ? "wireless-session"
                                                                                       : "lan-session");
        }
        else
            rtcp_os_linux.sleep_ms(10);
        if (state.transport_connected != previous.transport_connected ||
            state.session_established != previous.session_established ||
            state.input_ready != previous.input_ready || state.video_ready != previous.video_ready)
            fprintf(stderr, "carplay: %s RTSP tcp=%u record=%u event=%u screen=%u\n", active.interface,
                    state.transport_connected, state.session_established, state.input_ready, state.video_ready);
        if ((previous.transport_connected && !state.transport_connected) ||
            (previous.session_established && !state.session_established))
            invalidate_session(&ipc);
        else if (previous.video_ready && !state.video_ready)
            demo_ipc_reset_video(&ipc);
        previous = state;
        if (mdns)
        {
            int error = mdns_responder_poll(mdns, &network, 0);
            if (error < 0)
            {
                fprintf(stderr, "carplay: mDNS on %s failed (%d), retrying\n", active.interface, error);
                stop_advertising(&mdns);
                advertise_after = now + 2000;
            }
        }
#ifdef CARPLAY_USB
        if (receiver && active.generation)
            demo_wired_publish(active.generation, rtcp_receiver_port(receiver), &state);
#endif
        bool wired = receiver && active.generation;
        publish_status(&ipc, &state, wired, options, &info);
        demo_ipc_step(&ipc, options, receiver);
#ifdef CARPLAY_ALSA
        if (playback && now >= audio_report_at)
        {
            demo_audio_report(receiver, active_interface);
            audio_report_at = now + 1000;
        }
#endif
    }
    result = RTCP_OK;
done:
    demo_ipc_close(&ipc, options->directory);
    if (route_watch >= 0)
        close(route_watch);
#ifdef CARPLAY_USB
    demo_wired_stop();
#endif
    stop_advertising(&mdns);
    int closed = carplay_session_close(&receiver);
    if (result == RTCP_OK)
        result = closed;
#ifdef CARPLAY_BLUEZ
    demo_wireless_close();
#endif
#ifdef CARPLAY_ALSA
    demo_audio_close();
#endif
    demo_mfi_close(mfi);
    demo_gnss_close();
    mbedtls_platform_zeroize(&identity, sizeof(identity));
    return result;
}

#endif
int main(int argc, char **argv)
{
#ifdef PROJECTION_ANDROIDAUTO
    bool aa_usb = false;
#ifdef CARPLAY_USB
    aa_usb = argc > 1 && !strcmp(argv[1], "androidauto-usb");
#endif
    bool aa_wireless = false;
#ifdef ANDROID_AUTO_WIRELESS
    aa_wireless = argc > 1 && !strcmp(argv[1], "androidauto-wireless");
#endif
    if (argc > 1 && (aa_usb || aa_wireless || !strcmp(argv[1], "androidauto-tcp")))
    {
        bool bootstrap = aa_wireless && argc >= 4 && !strcmp(argv[3], "--bootstrap-only");
        unsigned long port = 0;
        bool dashboard = false;
        bool display = false;
        bool mic_status_first = false;
        bool peer_pin_set = false;
        const char *peer_sha256 = NULL;
        rtaa_tls_trust_policy trust_policy = RTAA_TLS_CA_HOSTNAME;
        demo_options_t options = { .directory = default_state_directory, .framebuffer = "/dev/fb0", .touch = "auto", .fps = 30, .wired = aa_usb };
        if (aa_wireless && argc >= 3)
        {
            options.interface = argv[2];
            options.aa_channel = 36;
        }
        for (int index = bootstrap ? 4 : 7; index < argc; ++index)
        {
            if (aa_wireless && !strcmp(argv[index], "--pair"))
                options.aa_pair = true;
            else if (aa_wireless && !strcmp(argv[index], "--listen"))
                options.aa_listen = true;
            else if (aa_wireless && !strcmp(argv[index], "--hfp"))
                options.aa_hfp = true;
            else if (aa_wireless && !strcmp(argv[index], "--channel") && index + 1 < argc)
            {
                unsigned long channel;
                if (!number(argv[++index], 36, &channel) || (channel != 6 && channel != 36))
                    return 2;
                options.aa_channel = (unsigned)channel;
            }
            else if (!strcmp(argv[index], "--state-dir") && index + 1 < argc)
                options.directory = argv[++index];
            else if (bootstrap)
                return 2;
            else if (!strcmp(argv[index], "--trust") && index + 1 < argc)
            {
                const char *policy = argv[++index];
                if (!strcmp(policy, "ca-hostname"))
                    trust_policy = RTAA_TLS_CA_HOSTNAME;
                else if (!strcmp(policy, "android-auto-ca"))
                    trust_policy = RTAA_TLS_ANDROID_AUTO_CA;
                else if (!strcmp(policy, "cert-pinning"))
                    trust_policy = RTAA_TLS_CERT_PINNING;
                else
                {
                    usage(stderr);
                    return 2;
                }
            }
            else if (!bootstrap && !strcmp(argv[index], "--discovery-info"))
                options.aa_discovery_info = true;
            else if (!strcmp(argv[index], "--peer-sha256") && index + 1 < argc)
            {
                peer_sha256 = argv[++index];
                peer_pin_set = true;
            }
#ifdef CARPLAY_ALSA
            else if (!strcmp(argv[index], "--playback") && index + 1 < argc)
                options.playback = argv[++index];
            else if (!strcmp(argv[index], "--capture") && index + 1 < argc)
                options.capture = argv[++index];
            else if (!strcmp(argv[index], "--mic-status-first"))
                mic_status_first = true;
#endif
#ifdef CARPLAY_LVGL
            else if (aa_wireless && !strcmp(argv[index], "--pair-display"))
                options.aa_pair_display = true;
            else if (!strcmp(argv[index], "--dashboard"))
                dashboard = true;
#endif
#ifdef PROJECTION_AIC_DISPLAY
            else if (!strcmp(argv[index], "--display"))
                display = dashboard = true;
#endif
            else
            {
                usage(stderr);
                return 2;
            }
        }
        const char *hostname = !bootstrap && argc >= 7 && strcmp(argv[6], "-") ? argv[6] : NULL;
        bool invalid_tls = !bootstrap && (argc < 7 || (trust_policy == RTAA_TLS_CA_HOSTNAME) != (hostname != NULL) ||
                                          (trust_policy == RTAA_TLS_CERT_PINNING) != peer_pin_set);
        if (argc < 3 || !*argv[2] || invalid_tls || (mic_status_first && !options.capture) ||
            (options.aa_pair_display && (!dashboard || options.aa_pair)) ||
            ((options.aa_listen || options.aa_hfp) && !options.aa_pair && !options.aa_pair_display) ||
            (!aa_wireless && !aa_usb && !number(argv[2], UINT16_MAX, &port)))
        {
            usage(stderr);
            return 2;
        }
        pid_t foreground = options.aa_pair ? tcgetpgrp(STDIN_FILENO) : -1;
        if (options.aa_pair && (!isatty(STDIN_FILENO) || (foreground > 0 && foreground != getpgrp())))
        {
            fprintf(stderr, "AA --pair needs a foreground terminal for yes/no confirmation\n");
            return 2;
        }
        signal(SIGINT, stop);
        signal(SIGTERM, stop);
        signal(SIGPIPE, SIG_IGN);
        int lock = lock_directory(options.directory);
        if (lock < 0)
        {
            fprintf(stderr, "Android Auto cannot acquire state directory %s: %s\n", options.directory, strerror(errno));
            return 1;
        }
        int result;
#ifdef ANDROID_AUTO_WIRELESS
        if (bootstrap)
            result = demo_aa_bootstrap(&options);
        else
#endif
            result = demo_androidauto_receive((unsigned)port, aa_usb ? argv[2] : NULL,
                                              argv[3], argv[4], argv[5], hostname,
                                              trust_policy, peer_sha256, dashboard, display,
                                              &options, mic_status_first);
        close(lock);
        return result;
    }
#endif
#ifdef PROJECTION_AA_ONLY
    usage(stdout);
    return argc == 2 && !strcmp(argv[1], "--help") ? 0 : 2;
#else
    enum
    {
        OPTION_WIRED = 256,
        OPTION_LAN,
        OPTION_WIRELESS,
        OPTION_AP_CONFIG,
        OPTION_ADAPTER,
        OPTION_HEADLESS,
        OPTION_STATE,
        OPTION_FB,
        OPTION_TOUCH,
        OPTION_I2C,
        OPTION_MFI_MODE,
        OPTION_MFI_CERT,
        OPTION_MFI_KEY,
        OPTION_MFI_PROTOCOL,
        OPTION_PLAYBACK,
        OPTION_CAPTURE,
        OPTION_PORT,
        OPTION_WIDTH,
        OPTION_HEIGHT,
        OPTION_FPS,
        OPTION_GNSS
    };
    static const struct option arguments[] = {
        { "wired", no_argument, NULL, OPTION_WIRED },
        { "lan", required_argument, NULL, OPTION_LAN },
        { "wireless", required_argument, NULL, OPTION_WIRELESS },
        { "ap-config", required_argument, NULL, OPTION_AP_CONFIG },
        { "bluetooth-adapter", required_argument, NULL, OPTION_ADAPTER },
        { "headless", no_argument, NULL, OPTION_HEADLESS },
        { "state-dir", required_argument, NULL, OPTION_STATE },
        { "framebuffer", required_argument, NULL, OPTION_FB },
        { "touch", required_argument, NULL, OPTION_TOUCH },
        { "i2c", required_argument, NULL, OPTION_I2C },
        { "mfi-mode", required_argument, NULL, OPTION_MFI_MODE },
        { "mfi-cert", required_argument, NULL, OPTION_MFI_CERT },
        { "mfi-key", required_argument, NULL, OPTION_MFI_KEY },
        { "mfi-protocol", required_argument, NULL, OPTION_MFI_PROTOCOL },
        { "playback", required_argument, NULL, OPTION_PLAYBACK },
        { "capture", required_argument, NULL, OPTION_CAPTURE },
        { "port", required_argument, NULL, OPTION_PORT },
        { "width", required_argument, NULL, OPTION_WIDTH },
        { "height", required_argument, NULL, OPTION_HEIGHT },
        { "gnss", required_argument, NULL, OPTION_GNSS },
        { "fps", required_argument, NULL, OPTION_FPS },
        { "help", no_argument, NULL, 'h' },
        { "version", no_argument, NULL, 'V' },
        { NULL, 0, NULL, 0 },
    };
    demo_options_t options = {
        .directory = default_state_directory,
        .framebuffer = "/dev/fb0",
        .ap_config = "/run/carplay/hostapd.conf",
        .adapter = "hci0",
        .touch = "auto",
        .i2c = "/dev/i2c-0",
        .playback = "default",
        .capture = "default",
        .width = 1024,
        .height = 600,
        .fps = 30,
        .touch_limit = RTCP_TOUCH_CONTACTS,
        .wired = true,
    };
    int option;
    unsigned long value;
    while ((option = getopt_long(argc, argv, "hV", arguments, NULL)) != -1)
    {
        switch (option)
        {
        case OPTION_WIRED:
            options.wired = true;
            break;
        case OPTION_LAN:
            options.wired = false;
            options.interface = optarg;
            break;
        case OPTION_WIRELESS:
            options.wireless = true;
            options.interface = optarg;
            break;
        case OPTION_AP_CONFIG:
            options.ap_config = optarg;
            break;
        case OPTION_ADAPTER:
            options.adapter = optarg;
            break;
        case OPTION_HEADLESS:
            options.headless = true;
            break;
        case OPTION_STATE:
            options.directory = optarg;
            break;
        case OPTION_FB:
            options.framebuffer = optarg;
            break;
        case OPTION_TOUCH:
            options.touch = optarg;
            break;
        case OPTION_I2C:
            options.i2c = optarg;
            break;
        case OPTION_MFI_MODE:
            if (!strcmp(optarg, "hardware"))
                options.mfi_mode = DEMO_MFI_HARDWARE;
            else if (!strcmp(optarg, "software"))
                options.mfi_mode = DEMO_MFI_SOFTWARE;
            else if (!strcmp(optarg, "auto"))
                options.mfi_mode = DEMO_MFI_AUTO;
            else
                return 2;
            break;
        case OPTION_MFI_CERT:
            options.mfi_cert = optarg;
            break;
        case OPTION_MFI_KEY:
            options.mfi_key = optarg;
            break;
        case OPTION_MFI_PROTOCOL:
            if (!number(optarg, 3, &value) || value < 2)
                return 2;
            options.mfi_protocol = (uint8_t)value;
            break;
        case OPTION_GNSS:
            options.gnss = optarg;
            break;
        case OPTION_PLAYBACK:
            options.playback = optarg;
            break;
        case OPTION_CAPTURE:
            options.capture = optarg;
            break;
        case OPTION_PORT:
            if (!number(optarg, UINT16_MAX, &value))
                return 2;
            options.port = (uint16_t)value;
            break;
        case OPTION_WIDTH:
        case OPTION_HEIGHT:
            if (!number(optarg, UINT16_MAX, &value) || !value)
                return 2;
            if (option == OPTION_WIDTH)
                options.width = (uint16_t)value;
            else
                options.height = (uint16_t)value;
            break;
        case OPTION_FPS:
            if (!number(optarg, 60, &value) || (value != 30 && value != 60))
                return 2;
            options.fps = (uint8_t)value;
            options.fps_override = true;
            break;
        case 'h':
            usage(stdout);
            return 0;
        case 'V':
            printf("rt-carplay %s (%s)\n", rtcp_version_string(), rtcp_build_git_sha());
            return 0;
        default:
            return 2;
        }
    }
    if (optind != argc || ((!options.wired || options.wireless) && (!options.interface || !options.interface[0] || strlen(options.interface) >= IF_NAMESIZE)) ||
        (options.wireless && !options.wired))
        return 2;
    bool has_software_args = options.mfi_cert || options.mfi_key || options.mfi_protocol;
    if ((options.mfi_mode == DEMO_MFI_SOFTWARE || (options.mfi_mode == DEMO_MFI_AUTO && has_software_args))
            ? !options.mfi_cert || !options.mfi_key || !options.mfi_protocol
            : has_software_args)
    {
        fprintf(stderr, "carplay: select software or auto and supply the MFi certificate, key and protocol together\n");
        return 2;
    }
#ifndef CARPLAY_BLUEZ
    if (options.wireless)
        return 2;
#endif
#ifndef CARPLAY_USB
    if (options.wired)
    {
        fprintf(stderr, "carplay: this build requires --lan IFACE\n");
        return 2;
    }
#endif
    umask(0077);
    int lock = lock_directory(options.directory);
    if (lock < 0)
    {
        int error = errno;
        fprintf(stderr, "carplay: cannot use state directory %s: %s\n", options.directory,
                error == EWOULDBLOCK ? "state lock in use by another instance" : strerror(error));
        return 1;
    }
    struct sigaction action = { .sa_handler = stop };
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    signal(SIGPIPE, SIG_IGN);
    int result = run(&options);
    close(lock);
    return result == RTCP_OK ? 0 : 1;
#endif
}

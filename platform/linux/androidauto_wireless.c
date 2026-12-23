#define _GNU_SOURCE
#include "androidauto_wireless.h"
#include "androidauto_pair.h"
#include "aa_manager.h"
#include "rtaa/linux_socket.h"
#include <arpa/inet.h>
#include <errno.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char profile_path[] = "/org/luban/AndroidAuto/Profile";
static const char profile_xml[] =
    "<node><interface name='org.bluez.Profile1'>"
    "<method name='Release'/><method name='NewConnection'><arg type='o' direction='in'/>"
    "<arg type='h' direction='in'/><arg type='a{sv}' direction='in'/></method>"
    "<method name='RequestDisconnection'><arg type='o' direction='in'/></method>"
    "</interface></node>";

typedef struct
{
    const char *owner;
    int fd;
    bool released;
} aa_profile;

static bool secure_link(GDBusConnection *bus, const char *owner, const char *device, int fd)
{
    enum
    {
        linux_sol_bluetooth = 274,
        bt_security = 4,
        security_medium = 2
    };
    uint8_t security[2] = { 0 };
    socklen_t size = sizeof(security);
    if (getsockopt(fd, linux_sol_bluetooth, bt_security, security, &size) || !size || security[0] < security_medium)
        return false;
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus, owner, device, "org.freedesktop.DBus.Properties",
                                                            "Get", g_variant_new("(ss)", "org.bluez.Device1", "Paired"), G_VARIANT_TYPE("(v)"), 0, 3000, NULL, NULL);
    if (!reply)
        return false;
    g_autoptr(GVariant) paired = NULL;
    g_variant_get(reply, "(v)", &paired);
    return g_variant_is_of_type(paired, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(paired);
}

static void profile_call(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                         const char *method, GVariant *params, GDBusMethodInvocation *invocation, gpointer data)
{
    (void)path;
    (void)interface;
    aa_profile *profile = data;
    if (g_strcmp0(sender, profile->owner))
        goto reject;
    if (!strcmp(method, "NewConnection"))
    {
        fprintf(stderr, "AA BlueZ RFCOMM NewConnection channel=9\n");
        if (profile->released || profile->fd >= 0)
            goto reject;
        const char *device;
        gint handle;
        g_variant_get(params, "(&oh@a{sv})", &device, &handle, NULL);
        GUnixFDList *list = g_dbus_message_get_unix_fd_list(g_dbus_method_invocation_get_message(invocation));
        if (!list || handle < 0 || handle >= g_unix_fd_list_get_length(list))
            goto reject;
        int fd = g_unix_fd_list_get(list, handle, NULL);
        if (fd < 0)
            goto reject;
        if (!g_str_has_prefix(device, "/org/bluez/hci0/dev_") || !secure_link(bus, sender, device, fd))
        {
            close(fd);
            fprintf(stderr, "AA RFCOMM requires a paired device and encrypted link\n");
            goto reject;
        }
        profile->fd = fd;
#ifdef ANDROID_AUTO_DAEMON
        aa_worker_device(device + strlen("/org/bluez/hci0/dev_"));
#endif
        fprintf(stderr, "AA BlueZ paired RFCOMM accepted\n");
    }
    else
    {
        if (!strcmp(method, "Release"))
            profile->released = true;
        if (profile->fd >= 0)
            shutdown(profile->fd, SHUT_RDWR);
    }
    g_dbus_method_invocation_return_value(invocation, NULL);
    return;
reject:
    fprintf(stderr, "AA BlueZ RFCOMM %s rejected\n", method);
    g_dbus_method_invocation_return_dbus_error(invocation, "org.bluez.Error.Rejected", "Unavailable or unauthorized");
}

static GVariant *profile_args(void)
{
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "Name", g_variant_new_string("Android Auto"));
    g_variant_builder_add(&options, "{sv}", "Role", g_variant_new_string("server"));
    g_variant_builder_add(&options, "{sv}", "Channel", g_variant_new_uint16(9));
    g_variant_builder_add(&options, "{sv}", "RequireAuthentication", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&options, "{sv}", "RequireAuthorization", g_variant_new_boolean(TRUE));
    return g_variant_new("(os@a{sv})", profile_path, RTAA_WIRELESS_UUID, g_variant_builder_end(&options));
}

int demo_aa_listen(const rtaa_wireless_config *config, const char *interface)
{
    struct sockaddr_in local = { .sin_family = AF_INET, .sin_port = htons(config->port) };
    if (inet_pton(AF_INET, config->address, &local.sin_addr) != 1 || !local.sin_addr.s_addr || !config->port)
        return RTAA_EINVAL;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return RTAA_EIO;
    int reuse = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) ||
        setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, interface, strlen(interface) + 1) ||
        bind(fd, (struct sockaddr *)&local, sizeof(local)) || listen(fd, 2))
    {
        close(fd);
        return RTAA_EIO;
    }
    return fd;
}

static void peer_status(void *ctx, uint16_t message, bool present, int32_t status, const char *text)
{
    (void)ctx;
    (void)text;
    fprintf(stderr, "AA WPP message=%u status_present=%u status=%d\n", message, present, (int)status);
}

int demo_aa_exchange(int listener, int rfcomm, demo_aa_ap *ap)
{
    const rtaa_wireless_config *config = &ap->config;
    rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    rtaa_transport stream;
    rtaa_wireless session = { 0 };
    int result = rtaa_linux_socket_adopt(&owner, rfcomm, &stream);
    if (!result)
        result = rtaa_wireless_begin_versioned(&session, &stream, config, ap->frequency, peer_status, NULL);
    if (result)
    {
        close(rfcomm);
        return result;
    }
    bool sent = false, disconnected = false;
    fprintf(stderr, "AA WPP 6.0 negotiation\n");
    while (!aa_worker_cancelled() && stream.now_ms(stream.ctx) - session.started < config->timeout_ms)
    {
        g_main_context_iteration(g_main_context_get_thread_default(), FALSE);
        if (!demo_aa_ap_alive(ap))
        {
            fprintf(stderr, "AA AP or DHCP stopped during WPP\n");
            result = RTAA_EIO;
            goto done;
        }
        if (!disconnected)
        {
            result = rtaa_wireless_poll(&session, 20);
            if (result < 0)
            {
                if (!sent || result != RTAA_EIO)
                    goto done;
                disconnected = true;
            }
        }
        struct pollfd pending = { .fd = listener, .events = POLLIN };
        int count = poll(&pending, 1, disconnected ? 20 : 0);
        if ((count < 0 && errno != EINTR) || pending.revents & (POLLERR | POLLHUP | POLLNVAL))
        {
            result = RTAA_EIO;
            goto done;
        }
        if (!sent && session.state == RTAA_WIRELESS_WAIT_TCP)
        {
            sent = true;
            fprintf(stderr, "AA WPP credentials transmitted, waiting for TCP\n");
        }
        if (count > 0)
        {
            int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd < 0 && (errno == EAGAIN || errno == EINTR))
                continue;
            if (fd < 0)
            {
                result = RTAA_EIO;
                goto done;
            }
            if (!sent)
            {
                close(fd);
                continue;
            }
            fprintf(stderr, "AA wireless TCP accepted\n");
            result = fd;
            goto done;
        }
    }
    result = aa_worker_cancelled() ? RTAA_ECANCEL : RTAA_ETIMEOUT;
done:
    rtaa_wireless_close(&session);
    return result;
}

static int serve(demo_aa_ap *ap, int listener, const demo_options_t *options)
{
    bool interactive = options->aa_pair || options->aa_pair_display;
    static const GDBusInterfaceVTable handlers = { .method_call = profile_call };
    g_autoptr(GError) error = NULL;
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &error);
    if (!bus)
        return RTAA_EIO;
    g_dbus_connection_set_exit_on_close(bus, FALSE);
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(profile_xml, &error);
    if (!node)
        return RTAA_EIO;
    g_autoptr(GVariant) owner = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                                            "org.freedesktop.DBus", "GetNameOwner", g_variant_new("(s)", "org.bluez"), G_VARIANT_TYPE("(s)"), 0, 3000, NULL, &error);
    if (!owner)
    {
        fprintf(stderr, "AA BlueZ unavailable: %s\n", error->message);
        return RTAA_EIO;
    }
    aa_profile profile = { .fd = -1 };
    g_variant_get(owner, "(&s)", &profile.owner);
    aa_pairing pairing = { .bus = bus, .owner = profile.owner, .display = options->aa_pair_display, .hfp = options->aa_hfp, .directory = ap->directory };
    guint registration = g_dbus_connection_register_object(bus, profile_path, node->interfaces[0], &handlers, &profile, NULL, &error);
    if (!registration)
        return RTAA_EIO;
    int result = RTAA_EIO;
    if (interactive && !aa_pair_prepare(&pairing))
    {
        fprintf(stderr, "AA could not prepare hci0 and the console agent\n");
        aa_pair_restore(&pairing, false);
        g_dbus_connection_unregister_object(bus, registration);
        return result;
    }
    g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus, profile.owner, "/org/bluez", "org.bluez.ProfileManager1",
                                                            "RegisterProfile", profile_args(), NULL, 0, 5000, NULL, &error);
    if (reply)
    {
        g_autofree char *listening = g_build_filename(ap->directory, "listening", NULL);
        g_autofree char *discover = g_build_filename(ap->directory, "discover", NULL);
        fprintf(stderr, "AA BlueZ RegisterProfile accepted RFCOMM=9 TCP=%s:%u\n",
                ap->config.address, ap->config.port);
        if (interactive && !aa_pair_open(&pairing))
            goto unregister_profile;
        if (!interactive)
            fprintf(stderr, "AA waiting for RFCOMM using external BlueZ agent (use --pair for console pairing)\n");
        gint64 deadline = g_get_monotonic_time() + 120000000;
        gint64 health_check = 0;
        if (options->aa_listen && (!*ap->directory || !g_file_set_contents(listening, "", 0, NULL)))
            goto unregister_profile;
        ap->pairing = &pairing;
        while (!aa_worker_cancelled() && !profile.released && !pairing.released && profile.fd < 0 && !g_dbus_connection_is_closed(bus) &&
               demo_aa_ap_alive(ap))
        {
            gint64 now = g_get_monotonic_time();
            if (now >= deadline)
            {
                if (!options->aa_listen)
                    break;
                if (pairing.window_open && !aa_pair_window(&pairing, false))
                    break;
            }
            bool requested = options->aa_listen && !unlink(discover);
#ifdef ANDROID_AUTO_DAEMON
            requested |= aa_worker_discover();
#endif
            if (requested)
            {
                if ((pairing.window_open && !aa_pair_window(&pairing, false)) || !aa_pair_window(&pairing, true))
                    break;
                deadline = now + 120000000;
            }
            if (options->aa_listen && now >= health_check)
            {
                if (!aa_pair_ready(&pairing))
                {
                    fprintf(stderr, "AA BlueZ adapter or required service lost, restarting listener\n");
                    break;
                }
                health_check = now + 5000000;
            }
            g_main_context_iteration(g_main_context_get_thread_default(), FALSE);
            aa_pair_poll(&pairing);
#if defined(CARPLAY_LVGL) && !defined(ANDROID_AUTO_DAEMON)
            if (pairing.display)
                demo_launcher_step(NULL, &(demo_launcher_snapshot_t){ .androidauto = true, .passkey = -1, .pair_prompt = pairing.pending ? pairing.prompt : NULL });
#endif
            g_usleep(20000);
        }
        if (options->aa_listen)
            unlink(listening);
        ap->pairing = NULL;
        aa_pair_close(&pairing);
#if defined(CARPLAY_LVGL) && !defined(ANDROID_AUTO_DAEMON)
        if (pairing.display)
            demo_launcher_step(NULL, &(demo_launcher_snapshot_t){ .androidauto = true, .passkey = -1 });
#endif
        if (profile.fd >= 0)
        {
            result = demo_aa_exchange(listener, profile.fd, ap);
            profile.fd = -1;
        }
        else if (aa_worker_cancelled() || (!options->aa_listen && g_get_monotonic_time() >= deadline))
        {
            result = aa_worker_cancelled() ? RTAA_ECANCEL : RTAA_ETIMEOUT;
            if (result == RTAA_ETIMEOUT)
                fprintf(stderr, "AA RFCOMM timeout before WPP, no authorized connection in 120s\n");
        }
        else
            fprintf(stderr, "AA RFCOMM listener stopped (profile released=%d agent released=%d bus closed=%d)\n",
                    profile.released, pairing.released, g_dbus_connection_is_closed(bus));
    unregister_profile:;
        g_autoptr(GVariant) removed = g_dbus_connection_call_sync(bus, profile.owner, "/org/bluez", "org.bluez.ProfileManager1",
                                                                  "UnregisterProfile", g_variant_new("(o)", profile_path), NULL, 0, 3000, NULL, NULL);
    }
    else
        fprintf(stderr, "AA RegisterProfile failed: %s\n", error->message);
    g_dbus_connection_unregister_object(bus, registration);
    if (aa_pair_restore(&pairing, result >= 0))
    {
        ap->power_bus = g_object_ref(bus);
        ap->power_owner = g_strdup(profile.owner);
    }
    return result;
}

int demo_aa_wireless_open(demo_aa_ap *ap, const demo_options_t *options)
{
    int result = demo_aa_ap_start(ap, options);
    if (result)
    {
        fprintf(stderr, "AA AP startup failed rc=%d\n", result);
        return result;
    }
    int listener = demo_aa_listen(&ap->config, ap->interface);
    if (listener < 0)
    {
        fprintf(stderr, "AA TCP listener failed interface=%s port=%u\n", ap->interface, ap->config.port);
        return listener;
    }
    result = aa_worker_cancelled() ? RTAA_ECANCEL : serve(ap, listener, options);
    close(listener);
    return result;
}

void demo_aa_wireless_close(demo_aa_ap *ap)
{
    if (ap->power_bus)
    {
        aa_pair_power_off(ap->power_bus, ap->power_owner);
        g_clear_object(&ap->power_bus);
        g_clear_pointer(&ap->power_owner, g_free);
    }
    demo_aa_ap_stop(ap);
}

int demo_aa_bootstrap(const demo_options_t *options)
{
    demo_aa_ap ap = { 0 };
    int fd = demo_aa_wireless_open(&ap, options);
    if (fd >= 0)
        close(fd);
    else
        fprintf(stderr, "AA bootstrap failed rc=%d\n", fd);
    demo_aa_wireless_close(&ap);
    return fd < 0 ? 1 : 0;
}

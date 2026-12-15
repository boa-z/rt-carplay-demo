#include "androidauto_pair.h"
#include "linux_demo.h"
#include "aa_manager.h"
#include "rtaa/wireless.h"
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static const char adapter[] = "/org/bluez/hci0";
static const char handsfree[] = "0000111e-0000-1000-8000-00805f9b34fb";
static const char agent_path[] = "/org/luban/AndroidAuto/Agent";
static const char agent_xml[] =
    "<node><interface name='org.bluez.Agent1'>"
    "<method name='Release'/><method name='Cancel'/>"
    "<method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='RequestAuthorization'><arg type='o' direction='in'/></method>"
    "<method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
    "</interface></node>";

static GVariant *call(aa_pairing *pairing, const char *path, const char *interface, const char *method,
                      GVariant *params, const GVariantType *type)
{
    g_autoptr(GError) error = NULL;
    GVariant *reply = g_dbus_connection_call_sync(pairing->bus, pairing->owner, path, interface, method,
                                                  params, type, 0, 5000, NULL, &error);
    if (!reply)
        fprintf(stderr, "AA BlueZ %s failed: %s\n", method, error->message);
    return reply;
}

static bool agent_method(aa_pairing *pairing, const char *method, GVariant *params)
{
    g_autoptr(GVariant) reply = call(pairing, "/org/bluez", "org.bluez.AgentManager1", method, params, G_VARIANT_TYPE_UNIT);
    return reply != NULL;
}

static bool set_property(aa_pairing *pairing, const char *key, GVariant *value)
{
    g_autoptr(GVariant) reply = call(pairing, adapter, "org.freedesktop.DBus.Properties", "Set",
                                     g_variant_new("(ssv)", "org.bluez.Adapter1", key, value), G_VARIANT_TYPE_UNIT);
    if (!reply)
        fprintf(stderr, "AA hci0 could not set %s\n", key);
    return reply != NULL;
}

static GVariant *properties(aa_pairing *pairing)
{
    g_autoptr(GVariant) reply = call(pairing, adapter, "org.freedesktop.DBus.Properties", "GetAll",
                                     g_variant_new("(s)", "org.bluez.Adapter1"), G_VARIANT_TYPE("(a{sv})"));
    return reply ? g_variant_get_child_value(reply, 0) : NULL;
}

static void answer(aa_pairing *pairing, bool accepted, const char *source)
{
    if (!pairing->pending)
        return;
#ifdef ANDROID_AUTO_DAEMON
    aa_worker_prompt(NULL, 0);
#endif
    if (pairing->request)
    {
        unlink(pairing->request);
        unlink(pairing->approved);
        unlink(pairing->declined);
        g_clear_pointer(&pairing->request, g_free);
        g_clear_pointer(&pairing->approved, g_free);
        g_clear_pointer(&pairing->declined, g_free);
    }
    if (aa_worker_cancelled() || g_get_monotonic_time() >= pairing->expires)
    {
        source = aa_worker_cancelled() ? "shutdown" : "timeout";
        accepted = false;
    }
    if (accepted)
        g_dbus_method_invocation_return_value(pairing->pending, NULL);
    else
        g_dbus_method_invocation_return_dbus_error(pairing->pending, "org.bluez.Error.Rejected", "Not confirmed");
    pairing->pending = NULL;
    fprintf(stderr, "AA BlueZ request %s (%s)\n", accepted ? "confirmed" : "declined", source);
}

void aa_pair_confirm(aa_pairing *pairing, bool accept)
{
    if (pairing && pairing->display)
        answer(pairing, accept, "touchscreen");
}

static void agent_call(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                       const char *method, GVariant *params, GDBusMethodInvocation *invocation, gpointer data)
{
    (void)bus;
    (void)path;
    (void)interface;
    aa_pairing *pairing = data;
    if (g_strcmp0(sender, pairing->owner))
        goto reject;
    if (!strcmp(method, "Cancel") || !strcmp(method, "Release"))
    {
        if (!strcmp(method, "Release"))
            pairing->released = true;
        answer(pairing, false, method);
        g_dbus_method_invocation_return_value(invocation, NULL);
        return;
    }
    if (!pairing->accepting || pairing->pending || pairing->released || aa_worker_cancelled())
        goto reject;
    if (!pairing->window_open && strcmp(method, "AuthorizeService"))
        goto reject;
    const char *device;
    g_variant_get_child(params, 0, "&o", &device);
    if (!g_str_has_prefix(device, "/org/bluez/hci0/dev_"))
        goto reject;
    const char *action = "pair without passkey";
    char prompt[64];
    if (!strcmp(method, "RequestConfirmation"))
    {
        guint32 number;
        g_variant_get_child(params, 1, "u", &number);
        snprintf(prompt, sizeof(prompt), "confirm matching passkey %06u", number);
        action = prompt;
    }
    else if (!strcmp(method, "AuthorizeService"))
    {
        const char *uuid;
        g_variant_get_child(params, 1, "&s", &uuid);
        if (!g_ascii_strcasecmp(uuid, RTAA_WIRELESS_UUID))
            action = "authorize Android Auto";
        else if (pairing->hfp && !g_ascii_strcasecmp(uuid, handsfree))
            action = "authorize HFP Hands-Free";
        else
            goto reject;
        fprintf(stderr, "AA BlueZ service authorization requested uuid=%s\n", uuid);
    }
    else if (strcmp(method, "RequestAuthorization"))
        goto reject;
    if (!pairing->display && tcflush(STDIN_FILENO, TCIFLUSH))
        goto reject;
    pairing->pending = invocation;
    pairing->expires = g_get_monotonic_time() + 20000000;
    if (pairing->display)
    {
        snprintf(pairing->prompt, sizeof(pairing->prompt), "Android Auto  %s\n%s (20s)",
                 device + strlen("/org/bluez/hci0/dev_"), action);
#ifdef ANDROID_AUTO_DAEMON
        aa_worker_prompt(pairing->prompt, pairing->expires);
        fprintf(stderr, "AA BlueZ %s: confirm on touchscreen or run androidautoctl pair within 20s\n", method);
#else
        g_autofree char *id = g_uuid_string_random();
        pairing->request = g_strdup_printf("%s/pair-%s.pending", pairing->directory, id);
        pairing->approved = g_strconcat(pairing->request, ".yes", NULL);
        pairing->declined = g_strconcat(pairing->request, ".no", NULL);
        bool published = g_file_set_contents(pairing->request, pairing->prompt, -1, NULL);
        fprintf(stderr, "AA BlueZ %s: confirm on touchscreen%s within 20s\n", method,
                published ? " or run /etc/init.d/S95androidauto pair" : " (serial unavailable)");
#endif
        return;
    }
    fprintf(stderr, "AA %s %s (yes/no, 20s): ", device, action);
    fflush(stderr);
    return;
reject:
    fprintf(stderr, "AA BlueZ agent rejected %s (window=%d pending=%d)\n", method, pairing->window_open, pairing->pending != NULL);
    g_dbus_method_invocation_return_dbus_error(invocation, "org.bluez.Error.Rejected", "Unavailable or unauthorized");
}

void aa_pair_poll(aa_pairing *pairing)
{
    if (!pairing->pending)
        return;
    struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
#ifdef ANDROID_AUTO_DAEMON
    int decision = aa_worker_decision();
#endif
    if (aa_worker_cancelled() || g_get_monotonic_time() >= pairing->expires)
        answer(pairing, false, "timeout");
#ifdef ANDROID_AUTO_DAEMON
    else if (decision)
        answer(pairing, decision > 0, "IPC");
#endif
    else if (pairing->request && !access(pairing->declined, F_OK))
        answer(pairing, false, "serial");
    else if (pairing->request && !access(pairing->approved, F_OK))
        answer(pairing, true, "serial");
    else if (!pairing->display && poll(&input, 1, 0) > 0)
    {
        char line[32];
        ssize_t size = read(STDIN_FILENO, line, sizeof(line));
        answer(pairing, size == 4 && !memcmp(line, "yes\n", 4), "terminal");
    }
}

static void device_changed(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                           const char *signal, GVariant *params, gpointer data)
{
    (void)bus;
    (void)sender;
    (void)interface;
    (void)signal;
    (void)data;
    if (!g_str_has_prefix(path, "/org/bluez/hci0/dev_") || !g_variant_is_of_type(params, G_VARIANT_TYPE("(sa{sv}as)")))
        return;
    g_autoptr(GVariant) changes = g_variant_get_child_value(params, 1);
    const char *keys[] = { "Connected", "Paired", "ServicesResolved" };
    for (unsigned index = 0; index < G_N_ELEMENTS(keys); ++index)
    {
        gboolean enabled;
        if (g_variant_lookup(changes, keys[index], "b", &enabled))
            fprintf(stderr, "AA BlueZ device %s=%s\n", keys[index], enabled ? "yes" : "no");
    }
}

static void pcm_changed(GDBusConnection *bus, const char *sender, const char *path, const char *interface,
                        const char *signal, GVariant *params, gpointer data)
{
    (void)bus;
    (void)sender;
    (void)path;
    (void)interface;
    (void)signal;
    (void)data;
    if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(sa{sv}as)")))
        return;
    g_autoptr(GVariant) changes = g_variant_get_child_value(params, 1);
    const char *codec;
    guint32 sampling;
    if (g_variant_lookup(changes, "Codec", "&s", &codec) && g_variant_lookup(changes, "Sampling", "u", &sampling))
        fprintf(stderr, "AA BlueALSA HFP PCM update codec=%s sampling=%u Hz\n", codec, sampling);
}

bool aa_pair_prepare(aa_pairing *pairing)
{
    static const GDBusInterfaceVTable table = { .method_call = agent_call };
    g_autoptr(GVariant) initial = properties(pairing);
    gboolean powered, pairable, discoverable;
    const char *alias;
    if (!initial || !g_variant_lookup(initial, "Powered", "b", &powered) ||
        !g_variant_lookup(initial, "Pairable", "b", &pairable) ||
        !g_variant_lookup(initial, "Discoverable", "b", &discoverable) ||
        !g_variant_lookup(initial, "Alias", "&s", &alias))
        return false;
    pairing->original = g_steal_pointer(&initial);
    fprintf(stderr, "AA hci0 initial powered=%d pairable=%d discoverable=%d\n", powered, pairable, discoverable);
    if ((!powered && !set_property(pairing, "Powered", g_variant_new_boolean(TRUE))) ||
        !set_property(pairing, "Alias", g_variant_new_string("Luban-AA")))
        return false;
    g_autoptr(GDBusNodeInfo) node = g_dbus_node_info_new_for_xml(agent_xml, NULL);
    if (!node)
        return false;
    pairing->agent = g_dbus_connection_register_object(pairing->bus, agent_path, node->interfaces[0], &table, pairing, NULL, NULL);
    if (!pairing->agent || !agent_method(pairing, "RegisterAgent", g_variant_new("(os)", agent_path, "DisplayYesNo")))
        return false;
    pairing->registered = true;
    pairing->watch = g_dbus_connection_signal_subscribe(pairing->bus, pairing->owner, "org.freedesktop.DBus.Properties",
                                                        "PropertiesChanged", NULL, "org.bluez.Device1", 0, device_changed, NULL, NULL);
    if (pairing->hfp)
        pairing->pcm_watch = g_dbus_connection_signal_subscribe(pairing->bus, "org.bluealsa", "org.freedesktop.DBus.Properties",
                                                                "PropertiesChanged", NULL, "org.bluealsa.PCM1", 0, pcm_changed, NULL, NULL);
    return agent_method(pairing, "RequestDefaultAgent", g_variant_new("(o)", agent_path));
}

bool aa_pair_window(aa_pairing *pairing, bool open)
{
    if (!set_property(pairing, "Pairable", g_variant_new_boolean(open)) ||
        !set_property(pairing, "Discoverable", g_variant_new_boolean(open)))
        return false;
    pairing->window_open = open;
    fprintf(stderr, "AA pairing window %s\n", open ? "open for 120s" : "closed, still listening for paired phones");
    return true;
}

bool aa_pair_ready(aa_pairing *pairing)
{
    g_autoptr(GVariant) current = properties(pairing);
    gboolean powered = FALSE;
    if (!current || !g_variant_lookup(current, "Powered", "b", &powered) || !powered)
        return false;
    g_autoptr(GVariant) uuids = g_variant_lookup_value(current, "UUIDs", G_VARIANT_TYPE_STRING_ARRAY);
    if (!uuids)
        return false;
    bool found_aa = false, found_hfp = false;
    GVariantIter values;
    const char *uuid;
    g_variant_iter_init(&values, uuids);
    while (g_variant_iter_next(&values, "&s", &uuid))
    {
        found_aa |= !g_ascii_strcasecmp(uuid, RTAA_WIRELESS_UUID);
        found_hfp |= !g_ascii_strcasecmp(uuid, handsfree);
    }
    return found_aa && (!pairing->hfp || found_hfp);
}

bool aa_pair_open(aa_pairing *pairing)
{
    for (unsigned attempt = 0; !aa_worker_cancelled() && attempt < 20; ++attempt)
    {
        if (aa_pair_ready(pairing))
        {
            if (pairing->hfp)
                fprintf(stderr, "AA hci0 HFP HF UUID 111e verified\n");
            if (!aa_pair_window(pairing, true))
                return false;
            pairing->accepting = true;
            fprintf(stderr, "AA hci0 UUID verified, connect phone to Luban-AA within 120s\n");
            return true;
        }
        g_usleep(100000);
    }
    fprintf(stderr, "AA hci0 UUID missing after RegisterProfile (required: Android Auto%s)\n", pairing->hfp ? " and HFP HF" : "");
    return false;
}

void aa_pair_close(aa_pairing *pairing)
{
    pairing->accepting = false;
    answer(pairing, false, "agent closed");
    if (pairing->watch)
        g_dbus_connection_signal_unsubscribe(pairing->bus, pairing->watch);
    pairing->watch = 0;
    if (pairing->pcm_watch)
        g_dbus_connection_signal_unsubscribe(pairing->bus, pairing->pcm_watch);
    pairing->pcm_watch = 0;
    if (pairing->registered && !pairing->released)
        agent_method(pairing, "UnregisterAgent", g_variant_new("(o)", agent_path));
    if (pairing->agent)
        g_dbus_connection_unregister_object(pairing->bus, pairing->agent);
    pairing->registered = false;
    pairing->agent = 0;
}

bool aa_pair_restore(aa_pairing *pairing, bool keep_power)
{
    aa_pair_close(pairing);
    if (!pairing->original)
        return false;
    gboolean powered = TRUE;
    g_variant_lookup(pairing->original, "Powered", "b", &powered);
    const char *keys[] = { "Discoverable", "Pairable", "Alias" };
    for (unsigned index = 0; index < G_N_ELEMENTS(keys); ++index)
    {
        g_autoptr(GVariant) value = g_variant_lookup_value(pairing->original, keys[index], NULL);
        set_property(pairing, keys[index], value);
    }
    g_clear_pointer(&pairing->original, g_variant_unref);
    if (!powered && !keep_power)
        aa_pair_power_off(pairing->bus, pairing->owner);
    return !powered && keep_power;
}

void aa_pair_power_off(GDBusConnection *bus, const char *owner)
{
    aa_pairing pairing = { .bus = bus, .owner = owner };
    set_property(&pairing, "Powered", g_variant_new_boolean(FALSE));
}

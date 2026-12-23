#include "aa_manager.h"
#include "androidauto_client.h"
#include "androidauto_wireless.h"
#include "projection_lifecycle.h"
#include <assert.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

volatile sig_atomic_t demo_stop;
static int usb_opens, usb_closes, usb_cancelled, wireless_opens, wireless_closes, checks;
static int allow_usb, allow_wireless, failed, pairing, discoveries, decision;
static int retry, changed_device, usb_error;
static GThread *bluez;
static GMainContext *wireless_context;
static int dispatched;
static int peer = -1;

static gboolean active_event(gpointer data)
{
    assert(!data && g_thread_self() == bluez);
    g_atomic_int_set(&dispatched, 1);
    return G_SOURCE_REMOVE;
}

static void wait_for(int *value, int expected)
{
    while (g_atomic_int_get(value) != expected)
        g_usleep(1000);
}

static void close_usb(void *context)
{
    assert(context == &usb_closes);
    g_atomic_int_inc(&usb_closes);
}

int demo_androidauto_usb_open(const char *route, rtaa_transport *transport, int *recovery)
{
    assert(!strcmp(route, "auto") && recovery && !*recovery);
    g_atomic_int_inc(&usb_opens);
    int error = g_atomic_int_exchange(&usb_error, 0);
    if (error)
        return error;
    while (!g_atomic_int_get(&allow_usb))
    {
        if (aa_worker_cancelled())
        {
            g_atomic_int_inc(&usb_cancelled);
            return RTAA_ECANCEL;
        }
        g_usleep(1000);
    }
    retry = aa_worker_usb_device(changed_device ? "other" : "phone");
    *transport = (rtaa_transport){ .ctx = &usb_closes, .close = close_usb };
    return 0;
}

int demo_aa_wireless_open(demo_aa_ap *ap, const demo_options_t *options)
{
    assert(ap && options->aa_pair_display && g_main_context_get_thread_default());
    bluez = g_thread_self();
    wireless_context = g_main_context_get_thread_default();
    g_atomic_int_inc(&wireless_opens);
    while (!g_atomic_int_get(&allow_wireless))
    {
        if (aa_worker_cancelled())
            return RTAA_ECANCEL;
        if (aa_worker_discover())
            g_atomic_int_inc(&discoveries);
        if (g_atomic_int_compare_and_exchange(&pairing, 1, 0))
            aa_worker_prompt("same prompt", g_get_monotonic_time() + 20000000);
        int answer = aa_worker_decision();
        if (answer)
        {
            aa_worker_prompt(NULL, 0);
            g_atomic_int_set(&decision, answer);
        }
        g_usleep(1000);
    }
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    peer = sockets[1];
    aa_worker_device("wireless phone");
    return sockets[0];
}

bool demo_aa_ap_alive(demo_aa_ap *ap)
{
    assert(ap && bluez == g_thread_self());
    g_atomic_int_inc(&checks);
    return !g_atomic_int_get(&failed);
}

void demo_aa_wireless_close(demo_aa_ap *ap)
{
    assert(ap && bluez == g_thread_self());
    if (peer >= 0)
    {
        char byte;
        assert(recv(peer, &byte, 1, MSG_DONTWAIT) == 0);
        close(peer);
        peer = -1;
    }
    g_atomic_int_inc(&wireless_closes);
}

static uint64_t request(aa_manager *manager)
{
    char prompt[160];
    g_atomic_int_set(&pairing, 1);
    uint64_t id;
    while (!(id = aa_manager_prompt(manager, prompt)))
        g_usleep(1000);
    assert(!strcmp(prompt, "same prompt"));
    return id;
}

static void test_policy(void)
{
    assert(projection_select(PROJECTION_IDLE, false, false, false) == PROJECTION_IDLE);
    assert(projection_select(PROJECTION_IDLE, true, true, false) == PROJECTION_USB);
    assert(projection_select(PROJECTION_IDLE, true, true, true) == PROJECTION_WIRELESS);
    assert(projection_select(PROJECTION_IDLE, true, false, true) == PROJECTION_USB);
    assert(projection_select(PROJECTION_IDLE, false, true, false) == PROJECTION_WIRELESS);
    assert(projection_select(PROJECTION_WIRELESS, true, true, false) == PROJECTION_WIRELESS);
    assert(projection_select(PROJECTION_USB, true, true, true) == PROJECTION_USB);
}

static void test_recovery(void)
{
    int closed = usb_closes;
    g_atomic_int_set(&allow_usb, 1);
    demo_options_t options = { 0 };
    aa_manager *manager = aa_manager_create(&options, "auto");
    rtaa_transport transport = { 0 };
    char device[96] = "unchanged";
    assert(manager);
    assert(aa_manager_poll(manager, AA_WIRELESS, &transport, device) == RTAA_ENOTSUP);
    assert(aa_manager_error(manager, AA_WIRELESS) == RTAA_ENOTSUP);
    assert(aa_manager_error(manager, AA_AUTO) == RTAA_EINVAL);
    assert(aa_manager_poll(manager, AA_DISABLED + 1, &transport, device) == RTAA_EINVAL);
    g_atomic_int_set(&usb_error, RTAA_EIO);
    assert(!aa_manager_poll(manager, AA_AUTO, &transport, device));
    while (!aa_manager_error(manager, AA_USB))
        g_usleep(1000);
    assert(aa_manager_error(manager, AA_USB) == RTAA_EIO);
    assert(!transport.close && !strcmp(device, "unchanged"));
    int result;
    while (!(result = aa_manager_poll(manager, AA_AUTO, &transport, device)))
        g_usleep(1000);
    assert(result == AA_USB && !aa_manager_error(manager, AA_USB));
    assert(aa_manager_alive(manager) && !retry);
    assert(!aa_manager_poll(manager, AA_DISABLED, &transport, device));
    assert(aa_manager_alive(manager) && transport.close == close_usb);
    transport.close(transport.ctx);
    aa_manager_release(manager, 0);
    aa_manager_release(manager, 0);
    assert(!aa_manager_alive(manager) && !aa_manager_recovery(manager));
    aa_manager_destroy(manager);
    assert(usb_closes == closed + 1);
}

static void test_unclaimed_wireless(void)
{
    int closed = wireless_closes;
    g_atomic_int_set(&failed, 1);
    demo_options_t options = { .aa_channel = 6 };
    aa_manager *manager = aa_manager_create(&options, NULL);
    rtaa_transport transport = { 0 };
    char device[96];
    g_atomic_int_set(&allow_wireless, 1);
    assert(!aa_manager_poll(manager, AA_AUTO, &transport, device));
    wait_for(&wireless_closes, closed + 1);
    assert(aa_manager_error(manager, AA_WIRELESS) == RTAA_EIO);
    assert(!aa_manager_alive(manager) && !transport.close);
    assert(!aa_manager_poll(manager, AA_DISABLED, &transport, device));
    assert(!aa_manager_error(manager, AA_WIRELESS));
    g_atomic_int_set(&failed, 0);
    int before = g_atomic_int_get(&checks);
    assert(!aa_manager_poll(manager, AA_AUTO, &transport, device));
    while (g_atomic_int_get(&checks) < before + 2)
        g_usleep(1000);
    aa_manager_destroy(manager);
    assert(wireless_closes == closed + 2);
}

int main(void)
{
    alarm(10);
    test_policy();
    demo_options_t options = { .aa_channel = 6 };
    aa_manager *manager = aa_manager_create(&options, "auto");
    char device[96], prompt[160];
    rtaa_transport transport;
    assert(manager && !aa_manager_alive(manager));
    assert(!aa_manager_poll(manager, AA_AUTO, &transport, device));
    wait_for(&usb_opens, 1);
    wait_for(&wireless_opens, 1);
    assert(!aa_manager_discover(manager));
    wait_for(&discoveries, 1);
    uint64_t first = request(manager);
    assert(!aa_manager_confirm(manager, first, true));
    assert(aa_manager_confirm(manager, first, true) < 0);
    wait_for(&decision, 1);
    uint64_t second = request(manager);
    assert(second != first && aa_manager_confirm(manager, first, true) < 0);
    assert(!aa_manager_confirm(manager, second, false));
    wait_for(&decision, -1);
    uint64_t stale = request(manager);
    assert(!aa_manager_poll(manager, AA_DISABLED, &transport, device));
    assert(!aa_manager_prompt(manager, prompt) && !*prompt);
    assert(aa_manager_confirm(manager, stale, true) < 0);
    wait_for(&usb_cancelled, 1);
    wait_for(&wireless_closes, 1);
    g_atomic_int_set(&allow_usb, 1);
    g_atomic_int_set(&allow_wireless, 1);
    for (int round = 0; round < 2; ++round)
    {
        int policy = round ? AA_WIRELESS_FIRST : AA_AUTO;
        int before = g_atomic_int_get(&checks);
        assert(!aa_manager_poll(manager, policy, &transport, device));
        wait_for(&usb_opens, round + 2);
        while (g_atomic_int_get(&checks) < before + 2)
            g_usleep(1000);
        assert(aa_manager_poll(manager, policy, &transport, device) == (round ? AA_WIRELESS : AA_USB));
        assert(!strcmp(device, round ? "wireless phone" : "phone"));
        assert(aa_manager_alive(manager));
        if (round)
        {
            wait_for(&usb_closes, 2);
            GSource *event = g_idle_source_new();
            g_source_set_callback(event, active_event, NULL, NULL);
            g_source_attach(event, wireless_context);
            g_source_unref(event);
            wait_for(&dispatched, 1);
            g_atomic_int_set(&failed, 1);
            while (aa_manager_alive(manager))
                g_usleep(1000);
            assert(aa_manager_error(manager, AA_WIRELESS) == RTAA_EIO);
            assert(g_atomic_int_get(&wireless_closes) == 2);
        }
        else
        {
            wait_for(&wireless_closes, 2);
            assert(!retry && !*aa_manager_recovery(manager));
        }
        assert(!aa_manager_poll(manager, round ? AA_USB : AA_WIRELESS, &transport, device));
        transport.close(transport.ctx);
        aa_manager_release(manager, round ? 0 : 3);
    }
    wait_for(&wireless_closes, 3);
    int expected[] = { 1, 2, 0 };
    for (unsigned index = 0; index < G_N_ELEMENTS(expected); ++index)
    {
        changed_device = index == 2;
        int result;
        while (!(result = aa_manager_poll(manager, AA_USB, &transport, device)))
            g_usleep(1000);
        assert(result == AA_USB && retry == expected[index]);
        transport.close(transport.ctx);
        aa_manager_release(manager, 4);
    }
    g_atomic_int_set(&allow_wireless, 0);
    assert(!aa_manager_poll(manager, AA_WIRELESS, &transport, device));
    wait_for(&wireless_opens, 4);
    aa_manager_destroy(manager);
    assert(wireless_closes == 4 && usb_closes == 5 && !demo_stop);
    test_recovery();
    test_unclaimed_wireless();
    return 0;
}

#include "androidauto_wireless.h"
#include "rtaa/linux_socket.h"
#include <assert.h>
#include <stdlib.h>
#include <unistd.h>

bool __real_aa_pair_prepare(aa_pairing *pairing);
gint64 __real_g_get_monotonic_time(void);

gint64 __wrap_g_get_monotonic_time(void)
{
    const char *advance = getenv("TEST_AA_ADVANCE");
    return __real_g_get_monotonic_time() + (advance && !access(advance, F_OK) ? 121000000 : 0);
}

bool __wrap_aa_pair_prepare(aa_pairing *pairing)
{
    const char *directory = getenv("TEST_AA_PAIR_DIR");
    if (directory)
    {
        pairing->display = true;
        pairing->directory = directory;
    }
    return __real_aa_pair_prepare(pairing);
}

static int peer_fd(void)
{
    const char *value = getenv("TEST_AA_PEER");
    assert(value && atoi(value) > 2);
    return atoi(value);
}

int demo_androidauto_usb_open(const char *route, rtaa_transport *transport, int *recovery)
{
    (void)recovery;
    static rtaa_linux_socket owner = RTAA_LINUX_SOCKET_INIT;
    assert(route);
    return rtaa_linux_socket_adopt(&owner, peer_fd(), transport);
}

bool __wrap_demo_aa_ap_alive(demo_aa_ap *ap)
{
    return ap != NULL;
}

int __wrap_demo_aa_ap_start(demo_aa_ap *ap, const demo_options_t *options)
{
    assert(options->aa_channel == 6);
    if (options->aa_listen)
    {
        assert(options->aa_hfp);
        assert(g_strlcpy(ap->directory, getenv("TEST_AA_PAIR_DIR"), sizeof(ap->directory)) < sizeof(ap->directory));
    }
    ap->interface = "lo";
    ap->config.address = "127.0.0.1";
    ap->config.port = (uint16_t)atoi(getenv("TEST_AA_PORT"));
    return RTAA_OK;
}

int __wrap_demo_aa_wireless_open(demo_aa_ap *ap, const demo_options_t *options)
{
    assert(ap && options->aa_channel == 36);
    rtaa_wireless_config config = { "Synthetic", "fixture-only", "02:00:00:00:00:01", "127.0.0.1",
                                    (uint16_t)atoi(getenv("TEST_AA_PORT")), true, 3000 };
    int listener = demo_aa_listen(&config, "lo");
    assert(listener >= 0);
    ap->config = config;
    ap->config.address = "192.0.2.1";
    ap->frequency = 5180;
    int result = demo_aa_exchange(listener, peer_fd(), ap);
    close(listener);
    return result;
}

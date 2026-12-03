#include "androidauto_wireless_lubanlite.h"

#include <errno.h>
#include <lwip/sockets.h>
#include <mbedtls/platform_util.h>
#include <rtthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <wlan_mgnt.h>

#include "rtaa/wireless.h"
#include "rtcp/rtcp.h"
#include "rtcp_lubanlite.h"
#include "rtcp_rtthread.h"

enum
{
    PROJECTION_PORT = 5288
};
static bool ap_owned;
static atomic_int phase;
static atomic_uint_fast64_t pairing_reply;

int androidauto_wireless_phase(void)
{
    return atomic_load(&phase);
}

void androidauto_wireless_pairing_reply(uint32_t request, bool accept)
{
    atomic_store(&pairing_reply, ((uint64_t)request << 1) | accept);
}

static uint64_t now_ms(void *context)
{
    (void)context;
    return rtcp_os_rtthread.now_us() / 1000U;
}

static int read_rfcomm(void *context, uint8_t *data, size_t size, uint32_t timeout)
{
    int result = rtcp_bt_lubanlite_recv_timeout(*(int *)context, data, size, (int)timeout);
    return result == RTCP_ETIMEDOUT ? 0 : result <= 0 ? RTAA_EIO
                                                      : result;
}

static int write_rfcomm(void *context, const uint8_t *data, size_t size, uint32_t timeout)
{
    (void)timeout;
    int result = rtcp_bt_lubanlite_send(*(int *)context, data, size);
    return result < 0 ? RTAA_EIO : result;
}

static void close_rfcomm(void *context)
{
    int *link = context;
    if (*link >= 0)
    {
        rtcp_bt_lubanlite_drop_link(*link);
        *link = -1;
    }
}

static void peer_status(void *context, uint16_t message, bool has_status, int32_t status, const char *text)
{
    (void)context;
    (void)text;
    rt_kprintf("aa_video: WPP message=%u has_status=%u status=%ld\n", message, has_status, (long)status);
}

static int accept_projection(int listener, rtaa_lwip_socket *owner, rtaa_transport *out)
{
    int candidate = lwip_accept(listener, NULL, NULL);
    if (candidate < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? RTAA_AGAIN : RTAA_EIO;
    int result = rtaa_lwip_socket_adopt(owner, candidate, out);
    if (result)
        lwip_close(candidate);
    return result;
}

static int bootstrap(int listener, rtaa_lwip_socket *owner, rtaa_transport *out, bool (*running)(void), const rtaa_wireless_config *config, uint16_t frequency)
{
    uint64_t deadline = now_ms(NULL) + config->timeout_ms;
    int link = -1;
    while (running() && now_ms(NULL) < deadline)
    {
        uint64_t reply = atomic_exchange(&pairing_reply, 0);
        if (reply >> 1)
            (void)rtcp_bt_lubanlite_pairing_reply((uint32_t)(reply >> 1), reply & 1U);
        int result = rtcp_bt_lubanlite_rfcomm_accept_timeout(1, &link, 100);
        if (result == RTCP_OK)
            break;
        if (result != RTCP_ETIMEDOUT)
            return RTAA_EIO;
    }
    if (link < 0)
        return running() ? RTAA_ETIMEOUT : RTAA_ECANCEL;
    rtaa_transport stream = { .ctx = &link, .read = read_rfcomm, .write = write_rfcomm, .now_ms = now_ms, .cancel = close_rfcomm, .close = close_rfcomm };
    rtaa_wireless wpp = { 0 };
    atomic_store(&phase, AA_WIFI_WPP);
    rt_kprintf("aa_video: Bluetooth RFCOMM connected, exchanging Wi-Fi parameters\n");
    int result = frequency ? rtaa_wireless_begin_versioned(&wpp, &stream, config, frequency, peer_status, NULL)
                           : rtaa_wireless_begin(&wpp, &stream, config, peer_status, NULL);
    if (result)
    {
        close_rfcomm(&link);
        return result;
    }
    bool sent = false, rfcomm_closed = false;
    while (running() && now_ms(NULL) < deadline)
    {
        if (!rfcomm_closed)
        {
            result = rtaa_wireless_poll(&wpp, 20);
            if (!sent && wpp.state == RTAA_WIRELESS_WAIT_TCP)
            {
                sent = true;
                atomic_store(&phase, AA_WIFI_TCP);
                rt_kprintf("aa_video: Wi-Fi credentials sent, awaiting TCP on port %u\n", PROJECTION_PORT);
            }
            if (result < 0)
            {
                if (result != RTAA_EIO || !sent)
                    goto finish;
                rfcomm_closed = true;
            }
        }
        if (sent && (result = accept_projection(listener, owner, out)) != RTAA_AGAIN)
            goto finish;
        rt_thread_mdelay(20);
    }
    result = running() ? RTAA_ETIMEOUT : RTAA_ECANCEL;
finish:
    rtaa_wireless_close(&wpp);
    return result;
}

int androidauto_wireless_open(rtaa_lwip_socket *owner, rtaa_transport *out, bool (*running)(void), uint8_t channel, bool versioned)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t entropy[16];
    if (!rtcp_lubanlite_random(entropy, sizeof(entropy)))
        return RTAA_ESECURITY;
    char key[2 * sizeof(entropy) + 1];
    for (size_t index = 0; index < sizeof(entropy); ++index)
    {
        key[2 * index] = hex[entropy[index] >> 4];
        key[2 * index + 1] = hex[entropy[index] & 15U];
    }
    key[sizeof(key) - 1] = '\0';
    mbedtls_platform_zeroize(entropy, sizeof(entropy));
    int result = RTAA_EIO, listener = -1;
    const char *ssid = "Luban-AA";
    atomic_store(&phase, AA_WIFI_AP);
    int started = rtcp_wifi_lubanlite_aa_start(ssid, key, channel);
    ap_owned = started != RTCP_ESTATE;
    if (started != RTCP_OK)
        goto finish;
    uint8_t ip[4], mac[6];
    for (unsigned attempt = 0; attempt < 20 && running(); ++attempt)
    {
#if !defined(RT_WLAN_PROT_LWIP_ENABLE)
        if (rtcp_wifi_lubanlite_start_dhcpd() != RTCP_OK)
        {
            rt_thread_mdelay(100);
            continue;
        }
#endif
        if (rtcp_wifi_lubanlite_get_ipv4(ip) == RTCP_OK && rtcp_wifi_lubanlite_get_mac(mac) == RTCP_OK)
        {
            result = RTAA_OK;
            break;
        }
        rt_thread_mdelay(100);
    }
    if (!running())
    {
        result = RTAA_ECANCEL;
        goto finish;
    }
    if (result)
        goto finish;
    result = RTAA_EIO;
    char address[16], bssid[18];
    snprintf(address, sizeof(address), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    snprintf(bssid, sizeof(bssid), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    struct sockaddr_in local = { .sin_family = AF_INET, .sin_port = htons(PROJECTION_PORT) };
    if (lwip_inet_pton(AF_INET, address, &local.sin_addr) != 1)
        goto finish;
    unsigned long nonblocking = 1;
    listener = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int reuse = 1;
    if (listener < 0 || lwip_setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) ||
        lwip_ioctl(listener, FIONBIO, &nonblocking) || lwip_bind(listener, (struct sockaddr *)&local, sizeof(local)) ||
        lwip_listen(listener, 1) || rtcp_bt_lubanlite_aa_listen() != RTCP_OK)
        goto finish;
    atomic_store(&phase, AA_WIFI_PAIR);
    rt_kprintf("aa_video: AP ready, pair Bluetooth for Android Auto (channel %u, TCP %s:%u)\n", channel, address, PROJECTION_PORT);
    rtaa_wireless_config config = { .ssid = ssid, .key = key, .address = address, .bssid = bssid, .port = PROJECTION_PORT, .dynamic_ap = true, .timeout_ms = 60000 };
    uint16_t frequency = channel > 14 ? 5000U + channel * 5U : 2407U + channel * 5U;
    result = bootstrap(listener, owner, out, running, &config, versioned ? frequency : 0);
    if (result == RTAA_OK)
        atomic_store(&phase, AA_WIFI_PROJECTION);
finish:
    mbedtls_platform_zeroize(key, sizeof(key));
    if (listener >= 0)
        lwip_close(listener);
    rtcp_bt_lubanlite_aa_stop();
    if (!running() && result != RTAA_OK)
        result = RTAA_ECANCEL;
    return result;
}

void androidauto_wireless_close(void)
{
    atomic_store(&phase, AA_WIFI_IDLE);
    atomic_store(&pairing_reply, 0);
    if (ap_owned)
    {
        while (rtcp_wifi_lubanlite.ap_stop() != RTCP_OK && rt_wlan_ap_is_active())
            rt_thread_mdelay(100);
        ap_owned = false;
    }
}

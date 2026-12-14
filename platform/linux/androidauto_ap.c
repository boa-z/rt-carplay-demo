#define _GNU_SOURCE
#include "androidauto_wireless.h"
#include <errno.h>
#include <glib.h>
#include <mbedtls/platform_util.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

static bool alive(pid_t *child)
{
    if (*child <= 0)
        return false;
    pid_t result = waitpid(*child, NULL, WNOHANG);
    if (!result || (result < 0 && errno == EINTR))
        return true;
    *child = 0;
    return false;
}

bool demo_aa_ap_alive(demo_aa_ap *ap)
{
    if (ap->hfp_required && !alive(&ap->bluealsa))
    {
        fprintf(stderr, "AA HFP BlueALSA exited unexpectedly\n");
        return false;
    }
    return alive(&ap->hostapd) && alive(&ap->dhcp);
}

static void stop_child(pid_t *child)
{
    if (!alive(child))
        return;
    kill(*child, SIGTERM);
    for (unsigned attempt = 0; attempt < 50 && alive(child); ++attempt)
        g_usleep(20000);
    if (alive(child))
    {
        kill(*child, SIGKILL);
        while (waitpid(*child, NULL, 0) < 0 && errno == EINTR)
            ;
        *child = 0;
    }
}

static bool address(demo_aa_ap *ap, char *operation)
{
    char *args[] = { "/usr/sbin/ip", "addr", operation, "192.168.75.1/24", "dev", (char *)ap->interface, NULL };
    int status;
    return g_spawn_sync(NULL, args, NULL, G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status, NULL) && !status;
}

void demo_aa_ap_stop(demo_aa_ap *ap)
{
    stop_child(&ap->bluealsa);
    stop_child(&ap->dhcp);
    if (ap->assigned && !address(ap, "del"))
        fprintf(stderr, "AA could not remove AP address on %s\n", ap->interface);
    stop_child(&ap->hostapd);
    if (*ap->directory)
    {
        const char *files[] = { "ap.conf", "dhcp.conf", "leases", "dhcp.pid", "listening", "discover", ap->interface };
        for (unsigned index = 0; index < G_N_ELEMENTS(files); ++index)
        {
            g_autofree char *path = g_build_filename(ap->directory, files[index], NULL);
            unlink(path);
        }
        rmdir(ap->directory);
    }
    mbedtls_platform_zeroize(ap, sizeof(*ap));
}

static bool ready(demo_aa_ap *ap)
{
    char *args[] = { "/usr/bin/hostapd_cli", "-p", ap->directory, "-i", (char *)ap->interface, "status", NULL };
    g_autofree char *output = NULL;
    int status;
    if (!g_spawn_sync(NULL, args, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &output, NULL, &status, NULL) || status)
        return false;
    bool enabled = false, frequency = false, ssid = false, bssid = false;
    g_auto(GStrv) lines = g_strsplit(output, "\n", -1);
    for (char **line = lines; *line; ++line)
    {
        if (!strcmp(*line, "state=ENABLED"))
            enabled = true;
        if (g_str_has_prefix(*line, "freq="))
            frequency = g_ascii_strtoull(*line + 5, NULL, 10) == ap->frequency;
        if (g_str_has_prefix(*line, "ssid[0]="))
            ssid = !strcmp(*line + 8, ap->ssid);
        if (g_str_has_prefix(*line, "bssid[0]="))
            bssid = g_strlcpy(ap->bssid, *line + 9, sizeof(ap->bssid)) == 17;
    }
    return enabled && frequency && ssid && bssid;
}

int demo_aa_ap_start(demo_aa_ap *ap, const demo_options_t *options)
{
    const char *name = options->interface;
    unsigned channel = options->aa_channel;
    if (!name || !g_ascii_isalnum(*name) || strlen(name) >= IF_NAMESIZE ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") != strlen(name) ||
        (channel != 36 && channel != 6) || !if_nametoindex(name) || !strcmp(name, "lo"))
        return RTAA_EINVAL;
    ap->interface = name;
    ap->frequency = channel == 36 ? 5180 : 2437;
    unsigned char entropy[20];
    if (getrandom(entropy, sizeof(entropy), 0) != sizeof(entropy))
    {
        mbedtls_platform_zeroize(entropy, sizeof(entropy));
        return RTAA_ESECURITY;
    }
    snprintf(ap->ssid, sizeof(ap->ssid), "Luban-AA-%02x%02x%02x%02x", entropy[0], entropy[1], entropy[2], entropy[3]);
    for (unsigned index = 0; index < 16; ++index)
        snprintf(ap->key + 2 * index, 3, "%02x", entropy[index + 4]);
    mbedtls_platform_zeroize(entropy, sizeof(entropy));
    char directory[] = "/run/aa-ap-XXXXXX";
    if (!g_mkdtemp(directory))
        return RTAA_EIO;
    strcpy(ap->directory, directory);
    g_autofree char *host = g_build_filename(directory, "ap.conf", NULL);
    g_autofree char *dhcp = g_build_filename(directory, "dhcp.conf", NULL);
    g_autofree char *leases = g_build_filename(directory, "leases", NULL);
    g_autofree char *settings = g_strdup_printf(
        "interface=%s\ndriver=nl80211\nctrl_interface=%s\nssid=%s\nhw_mode=%c\nchannel=%u\n"
        "wmm_enabled=1\nwpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=%s\n",
        name, directory, ap->ssid, channel == 36 ? 'a' : 'g', channel, ap->key);
    bool written = g_file_set_contents(host, settings, -1, NULL);
    mbedtls_platform_zeroize(settings, strlen(settings));
    g_autofree char *pool = g_strdup_printf(
        "interface %s\nstart 192.168.75.20\nend 192.168.75.39\nmax_leases 20\nopt subnet 255.255.255.0\n"
        "opt lease 3600\nlease_file %s\npidfile %s/dhcp.pid\n", name, leases, directory);
    if (!written || !g_file_set_contents(dhcp, pool, -1, NULL) || !g_file_set_contents(leases, "", 0, NULL))
        return RTAA_EIO;
    GSpawnFlags flags = G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL;
    char *host_args[] = { "/usr/sbin/hostapd", host, NULL };
    char *dhcp_args[] = { "/usr/sbin/udhcpd", "-f", dhcp, NULL };
    fprintf(stderr, "AA starting hostapd interface=%s channel=%u\n", name, channel);
    if (!g_spawn_async(NULL, host_args, NULL, flags, NULL, NULL, &ap->hostapd, NULL))
        return RTAA_EIO;
    gint64 deadline = g_get_monotonic_time() + 10000000;
    while (!demo_stop && alive(&ap->hostapd) && g_get_monotonic_time() < deadline)
    {
        if (ready(ap))
        {
            unlink(host);
            if (!address(ap, "add"))
                return RTAA_EIO;
            ap->assigned = true;
            fprintf(stderr, "AA starting DHCP on %s\n", name);
            if (!g_spawn_async(NULL, dhcp_args, NULL, flags, NULL, NULL, &ap->dhcp, NULL))
                return RTAA_EIO;
            g_usleep(200000);
            if (!demo_aa_ap_alive(ap))
                return RTAA_EIO;
            ap->config = (rtaa_wireless_config){ ap->ssid, ap->key, ap->bssid, "192.168.75.1", 5288, true, 60000 };
            fprintf(stderr, "AA AP enabled frequency=%u MHz DHCP started\n", ap->frequency);
            if (options->aa_hfp)
            {
                ap->hfp_required = true;
                char *args[] = { "/usr/bin/bluealsa", "-i", "hci0", "-p", "hfp-hf", NULL };
                fprintf(stderr, "AA starting BlueALSA HFP HF on hci0\n");
                if (!g_spawn_async(NULL, args, NULL, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &ap->bluealsa, NULL))
                {
                    fprintf(stderr, "AA could not start /usr/bin/bluealsa\n");
                    return RTAA_EIO;
                }
            }
            return RTAA_OK;
        }
        g_usleep(100000);
    }
    return demo_stop ? RTAA_ECANCEL : RTAA_EIO;
}

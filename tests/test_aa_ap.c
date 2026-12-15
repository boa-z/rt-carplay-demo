#include "androidauto_wireless.h"
#include <assert.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

volatile sig_atomic_t demo_stop;
static demo_aa_ap ap;
static bool assigned, fail_dhcp;

unsigned __wrap_if_nametoindex(const char *name)
{
    return !strcmp(name, "wlan0");
}

char *__wrap_g_mkdtemp(char *directory)
{
    assert(!strcmp(directory, "/run/aa-ap-XXXXXX"));
    memcpy(directory, "/tmp", 4);
    return mkdtemp(directory);
}

gboolean __wrap_g_spawn_async(const gchar *cwd, gchar **args, gchar **env, GSpawnFlags flags,
                              GSpawnChildSetupFunc setup, gpointer data, GPid *child, GError **error)
{
    assert(!cwd && !env && !setup && !data && !error);
    assert(flags & G_SPAWN_DO_NOT_REAP_CHILD);
    bool dhcp = !strcmp(args[0], "/usr/sbin/udhcpd");
    bool hfp = !strcmp(args[0], "/usr/bin/bluealsa");
    assert(dhcp || hfp || !strcmp(args[0], "/usr/sbin/hostapd"));
    assert((dhcp || hfp) == assigned);
    struct stat properties;
    assert(!stat(ap.directory, &properties) && !(properties.st_mode & 077));
    g_autofree char *config = NULL;
    if (!hfp)
        assert(g_file_get_contents(args[dhcp ? 2 : 1], &config, NULL, NULL));
    if (hfp)
    {
        assert(!strcmp(args[1], "-i") && !strcmp(args[2], "hci0"));
        assert(!strcmp(args[3], "-p") && !strcmp(args[4], "hfp-hf") && !args[5]);
    }
    else if (dhcp)
    {
        assert(strstr(config, "interface wlan0\nstart 192.168.75.20\nend 192.168.75.39\n"));
        assert(!strstr(config, ap.key));
        if (fail_dhcp)
            return FALSE;
    }
    else
    {
        assert(strstr(config, ap.ssid) && strstr(config, ap.key) && strlen(ap.key) == 32);
        assert(strstr(config, "wpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\n"));
        assert(strstr(config, ap.frequency == 5180 ? "hw_mode=a\nchannel=36\n" : "hw_mode=g\nchannel=6\n"));
    }
    *child = fork();
    assert(*child >= 0);
    if (!*child)
    {
        pause();
        _exit(0);
    }
    return TRUE;
}

gboolean __wrap_g_spawn_sync(const gchar *cwd, gchar **args, gchar **env, GSpawnFlags flags,
                             GSpawnChildSetupFunc setup, gpointer data, gchar **out, gchar **err,
                             gint *status, GError **error)
{
    assert(!cwd && !env && flags && !setup && !data && !err && !error);
    *status = 0;
    if (!strcmp(args[0], "/usr/bin/hostapd_cli"))
    {
        assert(!strcmp(args[2], ap.directory) && !strcmp(args[4], "wlan0"));
        *out = g_strdup_printf("state=ENABLED\nfreq=%u\nbssid[0]=02:00:00:00:00:01\nssid[0]=%s\n", ap.frequency, ap.ssid);
    }
    else
    {
        assert(!strcmp(args[0], "/usr/sbin/ip") && !strcmp(args[3], "192.168.75.1/24"));
        assert(!strcmp(args[2], assigned ? "del" : "add"));
        assigned = !assigned;
    }
    return TRUE;
}

int main(void)
{
    demo_options_t options = { .interface = "wlan0\n", .aa_channel = 36 };
    assert(demo_aa_ap_start(&ap, &options) == RTAA_EINVAL);
    options.interface = "wlan0";
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        fail_dhcp = attempt == 1;
        options.aa_channel = attempt == 2 ? 6 : 36;
        options.aa_hfp = attempt == 2;
        assert(demo_aa_ap_start(&ap, &options) == (fail_dhcp ? RTAA_EIO : RTAA_OK));
        assert(assigned && demo_aa_ap_alive(&ap) == !fail_dhcp);
        if (!fail_dhcp)
        {
            assert(ap.config.port == 5288 && !strcmp(ap.config.bssid, "02:00:00:00:00:01"));
            assert((ap.bluealsa > 0) == options.aa_hfp);
            assert(!kill(options.aa_hfp ? ap.bluealsa : ap.dhcp, SIGTERM));
            for (unsigned retry = 0; retry < 100 && demo_aa_ap_alive(&ap); ++retry)
                g_usleep(1000);
            assert(!demo_aa_ap_alive(&ap));
        }
        g_autofree char *directory = g_strdup(ap.directory);
        demo_aa_ap_stop(&ap);
        assert(!assigned && !ap.key[0] && access(directory, F_OK) != 0);
    }
    return 0;
}

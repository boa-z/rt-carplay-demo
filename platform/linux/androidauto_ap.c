#define _GNU_SOURCE
#include "androidauto_wireless.h"
#include "aa_manager.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <ifaddrs.h>
#include "rtaa/tls.h"
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void child_setup(gpointer data)
{
    pid_t parent = GPOINTER_TO_INT(data);
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0L, 0L, 0L) || getppid() != parent)
        _exit(127);
}

static bool spawn_child(char **args, GSpawnFlags flags, pid_t *child)
{
    g_autoptr(GError) error = NULL;
    if (g_spawn_async(NULL, args, NULL, flags | G_SPAWN_DO_NOT_REAP_CHILD,
                      child_setup, GINT_TO_POINTER(getpid()), child, &error))
        return true;
    fprintf(stderr, "AA cannot start %s: %s\n", args[0], error->message);
    return false;
}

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
        while (waitpid(*child, NULL, 0) < 0 && errno == EINTR);
        *child = 0;
    }
}

static bool address_gone(const char *label)
{
    struct ifaddrs *addresses;
    if (getifaddrs(&addresses))
        return false;
    bool gone = true;
    for (struct ifaddrs *entry = addresses; entry; entry = entry->ifa_next)
    {
        if (entry->ifa_addr && entry->ifa_addr->sa_family == AF_INET && !strcmp(label, entry->ifa_name) &&
            ((struct sockaddr_in *)entry->ifa_addr)->sin_addr.s_addr == inet_addr("192.168.75.1"))
        {
            gone = false;
            break;
        }
    }
    freeifaddrs(addresses);
    return gone;
}

static bool address(demo_aa_ap *ap, char *operation, const char *label)
{
    char *args[] = { "/usr/sbin/ip", "addr", operation, "192.168.75.1/24", "dev", (char *)ap->interface,
                     "label", (char *)label, NULL };
    int status;
    if (g_spawn_sync(NULL, args, NULL, G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, NULL, NULL, &status, NULL) && !status)
        return true;
    return !strcmp(operation, "del") && address_gone(label);
}

static void clean_directory(const char *path, DIR *directory, const char *keep)
{
    struct dirent *entry;
    while ((entry = readdir(directory)))
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..") && g_strcmp0(entry->d_name, keep) &&
            (!keep || !g_str_has_prefix(entry->d_name, ".assigned-")))
            unlinkat(dirfd(directory), entry->d_name, 0);
    if (!keep)
        rmdir(path);
    closedir(directory);
}

static bool own_directory(demo_aa_ap *ap)
{
    ap->directory_lock = opendir(ap->directory);
    if (!ap->directory_lock)
        return false;
    int fd = dirfd(ap->directory_lock);
    if (flock(fd, LOCK_EX | LOCK_NB))
        return false;
    g_autofree char *marker = g_strdup_printf(".androidauto-%s", ap->interface);
    int owner = openat(fd, marker, O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
    if (owner < 0)
        return false;
    close(owner);
    g_autofree char *root = g_path_get_dirname(ap->directory);
    g_autoptr(GDir) entries = g_dir_open(root, 0, NULL);
    if (!entries)
        return false;
    const char *name;
    while ((name = g_dir_read_name(entries)))
    {
        if (!g_str_has_prefix(name, "aa-ap-") || strlen(name) != strlen("aa-ap-XXXXXX"))
            continue;
        g_autofree char *path = g_build_filename(root, name, NULL);
        if (!strcmp(path, ap->directory))
            continue;
        int previous = open(path, O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_RDONLY);
        if (previous < 0)
            continue;
        struct stat info;
        if (!fstat(previous, &info) && info.st_uid == geteuid() && !(info.st_mode & 077) &&
            !fstatat(previous, marker, &info, AT_SYMLINK_NOFOLLOW) && S_ISREG(info.st_mode) && info.st_uid == geteuid())
        {
            if (flock(previous, LOCK_EX | LOCK_NB))
            {
                close(previous);
                return false;
            }
            DIR *stale = fdopendir(previous);
            if (stale)
            {
                bool removed = true;
                g_autofree char *assigned = g_strdup_printf(".assigned-%u", if_nametoindex(ap->interface));
                if (!fstatat(previous, assigned, &info, AT_SYMLINK_NOFOLLOW) && S_ISREG(info.st_mode))
                    removed = address(ap, "del", ap->interface);
                else
                {
                    g_autofree char *alias = g_strdup_printf("%s:%s", ap->interface, name + strlen("aa-ap-"));
                    if (strlen(alias) < IF_NAMESIZE && !address_gone(alias))
                        removed = address(ap, "del", alias);
                }
                clean_directory(path, stale, removed ? NULL : marker);
                if (!removed)
                    return false;
                continue;
            }
        }
        close(previous);
    }
    return true;
}

void demo_aa_ap_stop(demo_aa_ap *ap)
{
    stop_child(&ap->bluealsa);
    stop_child(&ap->dhcp);
    g_autofree char *keep = NULL;
    if (ap->assigned && !address(ap, "del", ap->interface))
    {
        fprintf(stderr, "AA could not remove AP address on %s\n", ap->interface);
        keep = g_strdup_printf(".androidauto-%s", ap->interface);
    }
    stop_child(&ap->hostapd);
    if (ap->directory_lock)
        clean_directory(ap->directory, ap->directory_lock, keep);
    else if (*ap->directory)
        rmdir(ap->directory);
    rtaa_secure_clear(ap, sizeof(*ap));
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
    if (aa_worker_cancelled())
        return RTAA_ECANCEL;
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
        rtaa_secure_clear(entropy, sizeof(entropy));
        return RTAA_ESECURITY;
    }
    snprintf(ap->ssid, sizeof(ap->ssid), "Luban-AA-%02x%02x%02x%02x", entropy[0], entropy[1], entropy[2], entropy[3]);
    for (unsigned index = 0; index < 16; ++index)
        snprintf(ap->key + 2 * index, 3, "%02x", entropy[index + 4]);
    rtaa_secure_clear(entropy, sizeof(entropy));
    char pattern[] = "/run/aa-ap-XXXXXX";
    const char *directory = g_mkdtemp(pattern);
    if (!directory)
        return RTAA_EIO;
    strcpy(ap->directory, directory);
    if (!own_directory(ap))
        return RTAA_EIO;
    g_autofree char *host = g_build_filename(directory, "ap.conf", NULL);
    g_autofree char *dhcp = g_build_filename(directory, "dhcp.conf", NULL);
    g_autofree char *leases = g_build_filename(directory, "leases", NULL);
    g_autofree char *settings = g_strdup_printf(
        "interface=%s\ndriver=nl80211\nctrl_interface=%s\nssid=%s\nhw_mode=%c\nchannel=%u\n"
        "wmm_enabled=1\nwpa=2\nwpa_key_mgmt=WPA-PSK\nrsn_pairwise=CCMP\nwpa_passphrase=%s\n",
        name, directory, ap->ssid, channel == 36 ? 'a' : 'g', channel, ap->key);
    bool written = g_file_set_contents(host, settings, -1, NULL);
    rtaa_secure_clear(settings, strlen(settings));
    g_autofree char *pool = g_strdup_printf(
        "interface %s\nstart 192.168.75.20\nend 192.168.75.39\nmax_leases 20\nopt subnet 255.255.255.0\n"
        "opt lease 3600\nlease_file %s\npidfile %s/dhcp.pid\n",
        name, leases, directory);
    if (!written || !g_file_set_contents(dhcp, pool, -1, NULL) || !g_file_set_contents(leases, "", 0, NULL))
        return RTAA_EIO;
    GSpawnFlags flags = G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL;
    char *host_args[] = { "/usr/sbin/hostapd", host, NULL };
    char *dhcp_args[] = { "/usr/sbin/udhcpd", "-f", dhcp, NULL };
    fprintf(stderr, "AA starting hostapd interface=%s channel=%u\n", name, channel);
    if (!spawn_child(host_args, flags, &ap->hostapd))
        return RTAA_EIO;
    gint64 deadline = g_get_monotonic_time() + 10000000;
    while (!aa_worker_cancelled() && alive(&ap->hostapd) && g_get_monotonic_time() < deadline)
    {
        if (ready(ap) && !aa_worker_cancelled())
        {
            unlink(host);
            if (!address(ap, "add", name))
                return RTAA_EIO;
            ap->assigned = true;
            g_autofree char *assigned = g_strdup_printf(".assigned-%u", if_nametoindex(name));
            int owner = openat(dirfd(ap->directory_lock), assigned, O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
            if (owner < 0)
                return RTAA_EIO;
            close(owner);
            fprintf(stderr, "AA starting DHCP on %s\n", name);
            if (!spawn_child(dhcp_args, G_SPAWN_STDOUT_TO_DEV_NULL, &ap->dhcp))
                return RTAA_EIO;
            g_usleep(200000);
            if (aa_worker_cancelled())
                return RTAA_ECANCEL;
            if (!demo_aa_ap_alive(ap))
            {
                fprintf(stderr, "AA %s exited during DHCP startup on %s\n", ap->hostapd ? "udhcpd" : "hostapd", name);
                return RTAA_EIO;
            }
            ap->config = (rtaa_wireless_config){ ap->ssid, ap->key, ap->bssid, "192.168.75.1", 5288, true, 60000 };
            fprintf(stderr, "AA AP enabled frequency=%u MHz DHCP started\n", ap->frequency);
            if (options->aa_hfp)
            {
                ap->hfp_required = true;
                char *args[] = { "/usr/bin/bluealsa", "-i", "hci0", "-p", "hfp-hf", NULL };
                fprintf(stderr, "AA starting BlueALSA HFP HF on hci0\n");
                if (!spawn_child(args, 0, &ap->bluealsa))
                {
                    fprintf(stderr, "AA could not start /usr/bin/bluealsa\n");
                    return RTAA_EIO;
                }
            }
            return RTAA_OK;
        }
        g_usleep(100000);
    }
    return aa_worker_cancelled() ? RTAA_ECANCEL : RTAA_EIO;
}

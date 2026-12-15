#include "aa_manager.h"
#ifdef AA_HAS_MANAGER
#include "androidauto_client.h"
#include <glib.h>
#include <string.h>
#ifdef ANDROID_AUTO_WIRELESS
#include "androidauto_wireless.h"
#include "rtaa/linux_socket.h"
#include <unistd.h>
#endif

typedef struct
{
    aa_manager *manager;
    GThread *thread;
    bool enabled, cancelled, ready, transferred, alive;
    rtaa_transport transport;
    char device[96];
} aa_worker;

struct aa_manager
{
    GMutex lock;
    GCond changed;
    bool stopping, discover;
    demo_options_t options;
    char *route, *interface;
    aa_worker usb, wireless, *active;
#ifdef ANDROID_AUTO_WIRELESS
    rtaa_linux_socket socket;
#endif
    int recovery, retry;
    char previous[96];
    uint64_t serial, request;
    gint64 expires;
    int decision;
    char prompt[160];
};

static _Thread_local aa_worker *current;

bool aa_worker_cancelled(void)
{
    if (demo_stop)
        return true;
    if (!current)
        return false;
    aa_manager *manager = current->manager;
    g_mutex_lock(&manager->lock);
    bool cancelled = current->cancelled;
    g_mutex_unlock(&manager->lock);
    return cancelled;
}

void aa_worker_device(const char *device)
{
    if (current && device && *device)
        g_strlcpy(current->device, device, sizeof(current->device));
}

int aa_worker_usb_device(const char *device)
{
    aa_worker_device(device);
    if (!current || !device || !*device)
        return -1;
    aa_manager *manager = current->manager;
    return strcmp(manager->previous, device) ? 0 : manager->retry;
}

bool aa_worker_discover(void)
{
    if (!current)
        return false;
    aa_manager *manager = current->manager;
    g_mutex_lock(&manager->lock);
    bool discover = !current->cancelled && manager->discover;
    if (discover)
        manager->discover = false;
    g_mutex_unlock(&manager->lock);
    return discover;
}

void aa_worker_prompt(const char *prompt, int64_t expires)
{
    if (!current)
        return;
    aa_manager *manager = current->manager;
    g_mutex_lock(&manager->lock);
    manager->decision = 0;
    manager->request = 0;
    if (prompt && !current->cancelled)
    {
        g_strlcpy(manager->prompt, prompt, sizeof(manager->prompt));
        manager->expires = expires;
        manager->request = ++manager->serial;
    }
    g_mutex_unlock(&manager->lock);
}

int aa_worker_decision(void)
{
    if (!current)
        return 0;
    aa_manager *manager = current->manager;
    g_mutex_lock(&manager->lock);
    int decision = manager->decision;
    manager->decision = 0;
    g_mutex_unlock(&manager->lock);
    return decision;
}

#ifdef ANDROID_AUTO_WIRELESS
static int open_wireless(aa_worker *worker, demo_aa_ap *ap)
{
    aa_manager *manager = worker->manager;
    aa_worker_device("Wireless");
    int fd = demo_aa_wireless_open(ap, &manager->options);
    if (fd < 0)
        return fd;
    int result = rtaa_linux_socket_adopt(&manager->socket, fd, &worker->transport);
    if (result)
        close(fd);
    return result;
}
#endif

static gpointer run_worker(gpointer data)
{
    current = data;
    aa_manager *manager = current->manager;
    GMainContext *context = NULL;
#ifdef ANDROID_AUTO_WIRELESS
    if (current == &manager->wireless)
    {
        context = g_main_context_new();
        g_main_context_push_thread_default(context);
    }
#endif
    g_mutex_lock(&manager->lock);
    while (!manager->stopping)
    {
        if (!current->enabled)
        {
            g_cond_wait(&manager->changed, &manager->lock);
            continue;
        }
        current->cancelled = false;
        current->transferred = false;
        g_mutex_unlock(&manager->lock);
        int result = RTAA_ENOTSUP;
#ifdef CARPLAY_USB
        if (current == &manager->usb)
        {
            aa_worker_device(manager->route);
            manager->recovery = 0;
            result = demo_androidauto_usb_open(manager->route, &current->transport, &manager->recovery);
        }
#endif
#ifdef ANDROID_AUTO_WIRELESS
        demo_aa_ap ap = { 0 };
        if (context)
            result = open_wireless(current, &ap);
#endif
        g_mutex_lock(&manager->lock);
        current->ready = current->alive = !result && !current->cancelled;
        while (current->ready || manager->active == current)
        {
#ifdef ANDROID_AUTO_WIRELESS
            if (context)
            {
                if (g_cond_wait_until(&manager->changed, &manager->lock, g_get_monotonic_time() + 20000))
                    continue;
                g_mutex_unlock(&manager->lock);
                g_main_context_iteration(context, FALSE);
                bool alive = current->alive && demo_aa_ap_alive(&ap);
                g_mutex_lock(&manager->lock);
                if (!alive)
                    current->ready = current->alive = false;
                continue;
            }
#endif
            g_cond_wait(&manager->changed, &manager->lock);
        }
        g_mutex_unlock(&manager->lock);
        if (!result && !current->transferred)
            current->transport.close(current->transport.ctx);
#ifdef ANDROID_AUTO_WIRELESS
        if (context)
        {
            aa_worker_prompt(NULL, 0);
            demo_aa_wireless_close(&ap);
        }
#endif
        g_mutex_lock(&manager->lock);
        if (result && !current->cancelled)
        {
            gint64 retry = g_get_monotonic_time() + (context ? 2000000 : 500000);
            while (!current->cancelled && g_cond_wait_until(&manager->changed, &manager->lock, retry))
                continue;
        }
    }
    g_mutex_unlock(&manager->lock);
    if (context)
    {
        g_main_context_pop_thread_default(context);
        g_main_context_unref(context);
    }
    return NULL;
}

aa_manager *aa_manager_create(const demo_options_t *options, const char *route)
{
    if (!options)
        return NULL;
    aa_manager *manager = g_new0(aa_manager, 1);
    g_mutex_init(&manager->lock);
    g_cond_init(&manager->changed);
    manager->options = *options;
    manager->options.aa_pair_display = true;
    manager->options.aa_pair = false;
    manager->options.interface = manager->interface = g_strdup(options->interface);
    manager->route = g_strdup(route);
    manager->serial = g_get_monotonic_time();
    manager->usb.manager = manager->wireless.manager = manager;
#ifdef CARPLAY_USB
    if (route)
    {
        manager->usb.thread = g_thread_try_new("aa-usb", run_worker, &manager->usb, NULL);
        if (!manager->usb.thread)
            goto failed;
    }
#endif
#ifdef ANDROID_AUTO_WIRELESS
    manager->socket.fd = -1;
    if (options->aa_channel)
    {
        manager->wireless.thread = g_thread_try_new("aa-bluez", run_worker, &manager->wireless, NULL);
        if (!manager->wireless.thread)
            goto failed;
    }
#endif
    return manager;
failed:
    aa_manager_destroy(manager);
    return NULL;
}

static void enable(aa_worker *worker, bool enabled)
{
    if (worker->enabled == enabled)
        return;
    worker->enabled = enabled;
    if (!enabled)
    {
        aa_manager *manager = worker->manager;
        worker->cancelled = manager->active != worker;
        worker->ready = false;
        if (worker == &manager->wireless)
        {
            manager->request = 0;
            manager->decision = 0;
            manager->discover = false;
        }
    }
    g_cond_broadcast(&worker->manager->changed);
}

void aa_manager_destroy(aa_manager *manager)
{
    if (!manager)
        return;
    g_mutex_lock(&manager->lock);
    manager->stopping = true;
    if (manager->active)
        manager->active->cancelled = true;
    manager->active = NULL;
    enable(&manager->usb, false);
    enable(&manager->wireless, false);
    g_cond_broadcast(&manager->changed);
    g_mutex_unlock(&manager->lock);
    if (manager->usb.thread)
        g_thread_join(manager->usb.thread);
    if (manager->wireless.thread)
        g_thread_join(manager->wireless.thread);
    g_mutex_clear(&manager->lock);
    g_cond_clear(&manager->changed);
    g_free(manager->route);
    g_free(manager->interface);
    g_free(manager);
}

int aa_manager_poll(aa_manager *manager, int policy, rtaa_transport *out, char device[96])
{
    if (!manager || !out || !device || policy < AA_AUTO || policy > AA_DISABLED)
        return RTAA_EINVAL;
    g_mutex_lock(&manager->lock);
    int result = 0;
    if (!manager->active)
    {
        bool usb = manager->usb.thread && policy != AA_DISABLED && policy != AA_WIRELESS;
        bool wireless = manager->wireless.thread && policy != AA_DISABLED && policy != AA_USB;
        enable(&manager->usb, usb);
        enable(&manager->wireless, wireless);
        if (!usb && !wireless && policy != AA_DISABLED)
            result = RTAA_ENOTSUP;
        if (manager->usb.ready || manager->wireless.ready)
        {
            bool wired = manager->usb.ready && (!manager->wireless.ready || policy != AA_WIRELESS_FIRST);
            aa_worker *winner = wired ? &manager->usb : &manager->wireless;
            manager->active = winner;
            winner->transferred = true;
            *out = winner->transport;
            g_strlcpy(device, winner->device, 96);
            enable(&manager->usb, false);
            enable(&manager->wireless, false);
            result = wired ? AA_USB : AA_WIRELESS;
        }
    }
    g_mutex_unlock(&manager->lock);
    return result;
}

bool aa_manager_alive(aa_manager *manager)
{
    g_mutex_lock(&manager->lock);
    bool alive = manager->active && manager->active->alive;
    g_mutex_unlock(&manager->lock);
    return alive;
}

int *aa_manager_recovery(aa_manager *manager)
{
    return manager->active == &manager->usb ? &manager->recovery : NULL;
}

void aa_manager_release(aa_manager *manager, int recovery)
{
    g_mutex_lock(&manager->lock);
    if (manager->active == &manager->usb)
    {
        g_strlcpy(manager->previous, manager->usb.device, sizeof(manager->previous));
        manager->retry = recovery == 3 ? 1 : recovery == 4 ? 2
                                                           : 0;
    }
    if (manager->active)
        manager->active->cancelled = true;
    manager->active = NULL;
    g_cond_broadcast(&manager->changed);
    g_mutex_unlock(&manager->lock);
}

uint64_t aa_manager_prompt(aa_manager *manager, char prompt[160])
{
    g_mutex_lock(&manager->lock);
    uint64_t id = g_get_monotonic_time() < manager->expires ? manager->request : 0;
    g_strlcpy(prompt, id ? manager->prompt : "", 160);
    g_mutex_unlock(&manager->lock);
    return id;
}

int aa_manager_confirm(aa_manager *manager, uint64_t id, bool accept)
{
    g_mutex_lock(&manager->lock);
    bool valid = id && id == manager->request && g_get_monotonic_time() < manager->expires;
    if (valid)
    {
        manager->request = 0;
        manager->decision = accept ? 1 : -1;
    }
    g_mutex_unlock(&manager->lock);
    return valid ? 0 : RTAA_ESTATE;
}

int aa_manager_discover(aa_manager *manager)
{
    g_mutex_lock(&manager->lock);
    bool enabled = manager->wireless.enabled && !manager->wireless.ready;
    manager->discover = enabled;
    g_mutex_unlock(&manager->lock);
    return enabled ? 0 : RTAA_ESTATE;
}
#endif

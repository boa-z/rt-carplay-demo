/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "rtthread.h"
#include <pthread.h>
#include <semaphore.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#define HOST_THREAD_SLOTS 8
typedef struct
{
    pthread_t thread;
    void (*fn)(void *);
    void *arg;
    char name[32];
    unsigned priority, tick;
    int active, started;
} thread_t;
static pthread_mutex_t workers_lock = PTHREAD_MUTEX_INITIALIZER;
static thread_t workers[HOST_THREAD_SLOTS];
static _Thread_local thread_t *current_worker;
int host_rtthread_fail_start;
atomic_bool host_rtthread_hold_entry;
int rt_kprintf(const char *f, ...)
{
    (void)f;
    return 0;
}
rt_tick_t rt_tick_get(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (rt_tick_t)((uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
rt_tick_t rt_tick_from_millisecond(int n)
{
    return (rt_tick_t)n;
}
void rt_thread_mdelay(int ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
rt_mutex_t rt_mutex_create(const char *n, int f)
{
    (void)n;
    (void)f;
    pthread_mutex_t *m = malloc(sizeof(*m));
    assert(!pthread_mutex_init(m, NULL));
    return m;
}
int rt_mutex_take(rt_mutex_t m, int wait)
{
    if (wait == 0)
        return pthread_mutex_trylock(m);
    if (wait < 0)
        return pthread_mutex_lock(m);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)wait * 1000000;
    t.tv_sec += t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    return pthread_mutex_timedlock(m, &t);
}
int rt_mutex_release(rt_mutex_t m)
{
    return pthread_mutex_unlock(m);
}
int rt_mutex_delete(rt_mutex_t m)
{
    assert(!pthread_mutex_destroy(m));
    free(m);
    return 0;
}
rt_sem_t rt_sem_create(const char *n, unsigned v, int f)
{
    (void)n;
    (void)f;
    sem_t *s = malloc(sizeof(*s));
    assert(!sem_init(s, 0, v));
    return s;
}
int rt_sem_take(rt_sem_t s, int wait)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += (long)wait * 1000000;
    t.tv_sec += t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    int rc;
    do
    {
        rc = sem_timedwait(s, &t);
    } while (rc && errno == EINTR);
    return rc;
}
int rt_sem_release(rt_sem_t s)
{
    return sem_post(s);
}
int rt_sem_delete(rt_sem_t s)
{
    assert(!sem_destroy(s));
    free(s);
    return 0;
}
rt_thread_t rt_thread_create(const char *n, void (*fn)(void *), void *a, unsigned st, unsigned p, unsigned tick)
{
    (void)st;
    thread_t *slot = NULL;
    assert(pthread_mutex_lock(&workers_lock) == 0);
    for (unsigned i = 0; i < HOST_THREAD_SLOTS; ++i)
    {
        if (!workers[i].active)
        {
            slot = &workers[i];
            memset(slot, 0, sizeof(*slot));
            slot->active = 1;
            slot->fn = fn;
            slot->arg = a;
            slot->priority = p;
            slot->tick = tick;
            strncpy(slot->name, n ? n : "", sizeof(slot->name) - 1);
            break;
        }
    }
    assert(slot);
    assert(pthread_mutex_unlock(&workers_lock) == 0);
    return slot;
}
static void *entry(void *a)
{
    thread_t *t = a;
    current_worker = t;
    while (atomic_load(&host_rtthread_hold_entry))
        rt_thread_mdelay(1);
    t->fn(t->arg);
    current_worker = NULL;
    return NULL;
}
rt_thread_t rt_thread_self(void)
{
    return current_worker;
}
int rt_thread_startup(rt_thread_t a)
{
    if (host_rtthread_fail_start)
        return -1;
    thread_t *t = a;
    int rc = pthread_create(&t->thread, NULL, entry, t);
    if (!rc)
        t->started = 1;
    return rc;
}
int rt_thread_delete(rt_thread_t a)
{
    thread_t *t = a;
    assert(t >= workers && t < workers + HOST_THREAD_SLOTS);
    assert(!t->started);
    assert(pthread_mutex_lock(&workers_lock) == 0);
    t->active = 0;
    assert(pthread_mutex_unlock(&workers_lock) == 0);
    return 0;
}
int host_rtthread_priority(const char *name)
{
    int priority = -1;
    assert(pthread_mutex_lock(&workers_lock) == 0);
    for (unsigned i = 0; i < HOST_THREAD_SLOTS; ++i)
    {
        if (workers[i].active && !strcmp(workers[i].name, name))
        {
            priority = (int)workers[i].priority;
            break;
        }
    }
    assert(pthread_mutex_unlock(&workers_lock) == 0);
    return priority;
}
void host_rtthread_join(void)
{
    for (;;)
    {
        thread_t *snapshot[HOST_THREAD_SLOTS];
        unsigned count = 0;
        assert(pthread_mutex_lock(&workers_lock) == 0);
        for (unsigned i = 0; i < HOST_THREAD_SLOTS; ++i)
            if (workers[i].active)
                snapshot[count++] = &workers[i];
        assert(pthread_mutex_unlock(&workers_lock) == 0);
        if (!count)
            return;
        for (unsigned i = 0; i < count; ++i)
        {
            if (snapshot[i]->started)
                assert(!pthread_join(snapshot[i]->thread, NULL));
        }
        assert(pthread_mutex_lock(&workers_lock) == 0);
        for (unsigned i = 0; i < count; ++i)
        {
            snapshot[i]->active = 0;
            snapshot[i]->started = 0;
        }
        assert(pthread_mutex_unlock(&workers_lock) == 0);
    }
}

/* Virtual source and receiver arrivals share the port's monotonic epoch. */
#include "rtcp/os.h"
static uint64_t host_now_us(void)
{
    return (uint64_t)rt_tick_get() * 1000;
}
const struct rtcp_os rtcp_os_rtthread = { .now_us = host_now_us };

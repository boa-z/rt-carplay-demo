/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef void *rt_thread_t;
typedef int rt_err_t;
typedef size_t rt_size_t;
typedef uint32_t rt_uint32_t;
#define RT_EOK             0
#define RT_ENOSYS          2
#define RT_ENOMEM          3
#define RT_DEVICE_OFLAG_RDONLY 1
#define INIT_APP_EXPORT(fn) static int (* const test_init_##fn)(void) __attribute__((used)) = fn
uint32_t rt_tick_get_millisecond(void);
int rt_kprintf(const char *, ...);
void rt_thread_mdelay(int);
rt_thread_t rt_thread_create(const char *, void (*)(void *), void *, unsigned, unsigned, unsigned);
int rt_thread_startup(rt_thread_t);
int rt_thread_delete(rt_thread_t);

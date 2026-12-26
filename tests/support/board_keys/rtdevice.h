/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "rtthread.h"
typedef void *rt_device_t;
typedef rt_device_t rt_adc_device_t;
rt_device_t rt_device_find(const char *);
int rt_device_open(rt_device_t, int);
int rt_device_close(rt_device_t);
rt_size_t rt_device_read(rt_device_t, int, void *, rt_size_t);
rt_err_t rt_adc_enable(rt_adc_device_t, int);
rt_err_t rt_adc_disable(rt_adc_device_t, int);

/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "linux_demo.h"
#include "launcher_layout.h"
#include "settings_navigation.h"
#ifndef PROJECTION_AA_ONLY
#include "carplay_client.h"
void linux_phone_details(cp_client *client, const cp_details *details);
void linux_phone_media(carplay_phone_hub_t *hub, carplay_dashboard_t *dashboard);
#endif
void linux_settings_build(const demo_options_t *options, lv_obj_t **pages, lv_obj_t *status, unsigned routes);
void linux_settings_enter(settings_page_t route);
void linux_settings_tick(settings_page_t route);
void linux_clock_display(lv_obj_t *clock, carplay_phone_details_t *phone);

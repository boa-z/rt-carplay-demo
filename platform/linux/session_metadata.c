#include "linux_demo.h"

#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t metadata_lock = PTHREAD_MUTEX_INITIALIZER;
static carplay_phone_track_t current_track;
static demo_phone_status_t current_phone;
static demo_route_t current_route;

void demo_track_update(const rtcp_now_playing_details_t *update, void *context)
{
    (void)context;
    pthread_mutex_lock(&metadata_lock);
    carplay_phone_track_update(&current_track, update, false);
    pthread_mutex_unlock(&metadata_lock);
}

void demo_phone_update(const rtcp_phone_status_t *update, void *context)
{
    (void)context;
    pthread_mutex_lock(&metadata_lock);
    switch (update->kind)
    {
    case RTCP_PHONE_STATUS_INVALIDATED:
        current_phone = (demo_phone_status_t){ 0 };
        break;
    case RTCP_PHONE_STATUS_POWER:
        if (update->data.power.has_battery_level)
        {
            current_phone.battery = update->data.power.battery_level;
            current_phone.has_battery = current_phone.battery <= 100;
        }
        if (update->data.power.has_charging_state)
        {
            current_phone.has_charging = true;
            current_phone.charging = update->data.power.charging_state;
        }
        break;
    case RTCP_PHONE_STATUS_CELLULAR:
        if (update->data.cellular.carrier)
            snprintf(current_phone.carrier, sizeof(current_phone.carrier), "%s", update->data.cellular.carrier);
        if (update->data.cellular.signal_strength)
        {
            current_phone.has_signal = update->data.cellular.signal_strength_count > 0;
            if (current_phone.has_signal)
                current_phone.signal = update->data.cellular.signal_strength[0];
        }
        if (update->data.cellular.has_airplane_mode)
            current_phone.airplane = update->data.cellular.airplane_mode;
        break;
    case RTCP_PHONE_STATUS_CALL:
        if (update->data.call.has_status)
        {
            current_phone.has_call = true;
            current_phone.call = update->data.call.status;
        }
        break;
    }
    pthread_mutex_unlock(&metadata_lock);
}

void demo_route_update(const rtcp_route_details_t *update, void *context)
{
    (void)context;
    pthread_mutex_lock(&metadata_lock);
    if (update->invalidated)
        current_route = (demo_route_t){ 0 };
    else
    {
        const rtcp_route_guidance_t *route = &update->guidance;
        if (route->road)
            snprintf(current_route.road, sizeof(current_route.road), "%s", route->road);
        if (route->destination)
            snprintf(current_route.destination, sizeof(current_route.destination), "%s", route->destination);
        if (route->distance_to_maneuver)
            snprintf(current_route.distance, sizeof(current_route.distance), "%s", route->distance_to_maneuver);
    }
    pthread_mutex_unlock(&metadata_lock);
}

void demo_phone_snapshot(carplay_phone_track_t *track, demo_phone_status_t *phone, demo_route_t *route)
{
    pthread_mutex_lock(&metadata_lock);
    *track = current_track;
    *phone = current_phone;
    *route = current_route;
    pthread_mutex_unlock(&metadata_lock);
}

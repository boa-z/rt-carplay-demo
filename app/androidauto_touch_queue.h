#pragma once

#include "fusion_display.h"
#include "rtcp/input.h"

enum
{
    ANDROIDAUTO_TOUCH_CAPACITY = 16
};

typedef struct
{
    carplay_fusion_touch_t events[ANDROIDAUTO_TOUCH_CAPACITY];
    unsigned count;
    bool cancel;
} androidauto_touch_queue_t;

static inline void androidauto_touch_enqueue(androidauto_touch_queue_t *queue, carplay_fusion_touch_t event)
{
    if (queue->count && event.phase == RTCP_TOUCH_MOVE)
    {
        carplay_fusion_touch_t *last = &queue->events[queue->count - 1];
        if (last->phase == RTCP_TOUCH_MOVE && last->id == event.id)
        {
            *last = event;
            return;
        }
    }
    if (queue->count == ANDROIDAUTO_TOUCH_CAPACITY)
    {
        queue->count = 0;
        queue->cancel = true;
    }
    queue->events[queue->count++] = event;
}

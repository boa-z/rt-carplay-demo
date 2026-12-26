/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CARPLAY_LAUNCHER_PREFERENCES_H
#define CARPLAY_LAUNCHER_PREFERENCES_H

#include "carplay_button_actions.h"

typedef enum
{
    CARPLAY_PREF_LANGUAGE,   /* 0 english, 1 simplified chinese */
    CARPLAY_PREF_THEME,      /* 0 light, 1 dark */
    CARPLAY_PREF_DISPLAY,    /* carplay_display_mode_t */
    CARPLAY_PREF_WIRELESS,   /* 0 disabled, 1 enabled */
    CARPLAY_PREF_MIC_MUTED,  /* 0 enabled, 1 muted */
    CARPLAY_PREF_VOLUME,     /* 0..100 percent of the local mixer */
    CARPLAY_PREF_BRIGHTNESS, /* 5..100 percent of the panel PWM */
    CARPLAY_PREF_HIGH_FPS,   /* 0 = 30 fps, 1 = 60 fps */
    CARPLAY_PREF_BUTTON_UP,    /* carplay_button_action_t */
    CARPLAY_PREF_BUTTON_DOWN,  /* carplay_button_action_t */
    CARPLAY_PREF_BUTTON_LEFT,  /* carplay_button_action_t */
    CARPLAY_PREF_BUTTON_RIGHT, /* carplay_button_action_t */
    CARPLAY_PREF_COUNT
} carplay_preference_t;

/* Per-key accepted maximum; values outside the range are never stored. */
#define CARPLAY_PREF_VOLUME_MAX       100U
#define CARPLAY_PREF_BRIGHTNESS_MAX   100U
#define CARPLAY_PREF_BRIGHTNESS_MIN   5U
#define CARPLAY_PREF_HIGH_FPS_DEFAULT 0U
#define CARPLAY_BT_NAME_MAX           28U
#define CARPLAY_BT_NAME_DEFAULT       "rt-carplay"

#include <string.h>

#if (defined(RT_USING_DFS) && defined(RTCARPLAY_AUTO_CONNECT)) || \
    defined(CARPLAY_PREFERENCES_EXTERNAL_PROVIDER)
/* Initialize on the application startup owner before worker/UI requests. */
int carplay_preferences_init(void);
unsigned carplay_preferences_get(carplay_preference_t key, unsigned fallback);
/* Returns -EINVAL for an out-of-range value, -EIO when the record could not be
 * written. A successful call is the only confirmation that the choice persists. */
int carplay_preferences_set(carplay_preference_t key, unsigned value);
int carplay_preferences_error(void);
void carplay_preferences_bt_name(char name[CARPLAY_BT_NAME_MAX + 1]);
int carplay_preferences_set_bt_name(const char *name);
#else
static inline int carplay_preferences_init(void)
{
    return 0;
}
static inline unsigned carplay_preferences_get(carplay_preference_t key, unsigned fallback)
{
    (void)key;
    return fallback;
}
static inline int carplay_preferences_set(carplay_preference_t key, unsigned value)
{
    (void)key;
    (void)value;
    return 0;
}
static inline int carplay_preferences_error(void)
{
    return 0;
}
static inline void carplay_preferences_bt_name(char name[CARPLAY_BT_NAME_MAX + 1])
{
    memcpy(name, CARPLAY_BT_NAME_DEFAULT, sizeof(CARPLAY_BT_NAME_DEFAULT));
}
#endif

static inline carplay_preference_t carplay_board_key_preference(unsigned key)
{
    return (carplay_preference_t)(CARPLAY_PREF_BUTTON_UP + key);
}

static inline unsigned carplay_board_key_action(unsigned key)
{
    static const carplay_button_action_t defaults[CARPLAY_BOARD_KEY_COUNT] = {
        [CARPLAY_BOARD_KEY_UP] = CARPLAY_BOARD_KEY_UP_DEFAULT,
        [CARPLAY_BOARD_KEY_DOWN] = CARPLAY_BOARD_KEY_DOWN_DEFAULT,
        [CARPLAY_BOARD_KEY_LEFT] = CARPLAY_BOARD_KEY_LEFT_DEFAULT,
        [CARPLAY_BOARD_KEY_RIGHT] = CARPLAY_BOARD_KEY_RIGHT_DEFAULT,
    };
    if (key >= CARPLAY_BOARD_KEY_COUNT)
        return CARPLAY_BUTTON_ACTION_NONE;
    return carplay_preferences_get(carplay_board_key_preference(key), defaults[key]);
}
#endif

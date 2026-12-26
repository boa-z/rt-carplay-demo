/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>

#define CARPLAY_PREFERENCES_DIR "."
#include "../../app/launcher_preferences.c"

rt_mutex_t rt_mutex_create(const char *name, int flags)
{
    assert(name && flags == RT_IPC_FLAG_PRIO);
    return &present;
}

int rt_mutex_take(rt_mutex_t mutex, int ticks)
{
    assert(mutex == &present && ticks == RT_WAITING_FOREVER);
    return RT_EOK;
}

int rt_mutex_release(rt_mutex_t mutex)
{
    assert(mutex == &present);
    return RT_EOK;
}

int rt_kprintf(const char *format, ...)
{
    (void)format;
    return 0;
}

static void reset_state(void)
{
    lock = NULL;
    present = 0;
    memset(values, 0, sizeof(values));
    strcpy(bt_name, CARPLAY_BT_NAME_DEFAULT);
    last_error = 0;
    backup_loaded = false;
}

static size_t file_size(void)
{
    FILE *file = fopen(PREFERENCES_FILE, "rb");
    assert(file);
    uint8_t bytes[PREFERENCE_BYTES + 1U];
    size_t size = fread(bytes, 1U, sizeof(bytes), file);
    assert(feof(file) && !ferror(file));
    assert(fclose(file) == 0);
    return size;
}

int main(void)
{
    char name[CARPLAY_BT_NAME_MAX + 1];
    (void)remove(PREFERENCES_FILE);
    (void)remove(PREFERENCES_BAK);

    assert(carplay_preferences_init() == 0);
    carplay_preferences_bt_name(name);
    assert(!strcmp(name, CARPLAY_BT_NAME_DEFAULT));
    assert(carplay_preferences_set(CARPLAY_PREF_VOLUME, 25) == 0);
    assert(carplay_preferences_get(CARPLAY_PREF_HIGH_FPS, CARPLAY_PREF_HIGH_FPS_DEFAULT) == 0);
    assert(carplay_preferences_get(CARPLAY_PREF_BUTTON_UP, CARPLAY_BOARD_KEY_UP_DEFAULT) ==
           CARPLAY_BUTTON_ACTION_BACK);
    assert(carplay_preferences_set(CARPLAY_PREF_HIGH_FPS, 2) == -EINVAL);
    assert(carplay_preferences_set(CARPLAY_PREF_BUTTON_UP, CARPLAY_BUTTON_ACTION_COUNT) == -EINVAL);
    assert(carplay_preferences_set(CARPLAY_PREF_HIGH_FPS, 0) == 0);
    assert(file_size() == PREFERENCE_BYTES);
    assert(carplay_preferences_set_bt_name("") == -EINVAL);
    assert(carplay_preferences_set_bt_name(" D213") == -EINVAL);
    assert(carplay_preferences_set_bt_name("D213\n") == -EINVAL);
    assert(carplay_preferences_set_bt_name("12345678901234567890123456789") == -EINVAL);
    assert(carplay_preferences_set_bt_name("D213 CarPlay") == 0);
    assert(carplay_preferences_set(CARPLAY_PREF_BUTTON_UP, CARPLAY_BUTTON_ACTION_PREVIOUS) == 0);
    assert(carplay_preferences_set(CARPLAY_PREF_BUTTON_DOWN, CARPLAY_BUTTON_ACTION_NEXT) == 0);
    assert(carplay_preferences_set(CARPLAY_PREF_BUTTON_LEFT, CARPLAY_BUTTON_ACTION_BACK) == 0);
    assert(carplay_preferences_set(CARPLAY_PREF_BUTTON_RIGHT, CARPLAY_BUTTON_ACTION_NONE) == 0);

    reset_state();
    assert(carplay_preferences_init() == 0);
    carplay_preferences_bt_name(name);
    assert(!strcmp(name, "D213 CarPlay"));
    assert(carplay_preferences_get(CARPLAY_PREF_HIGH_FPS, CARPLAY_PREF_HIGH_FPS_DEFAULT) == 0);
    assert(carplay_preferences_get(CARPLAY_PREF_VOLUME, 60) == 25);
    assert(carplay_preferences_get(CARPLAY_PREF_BRIGHTNESS, 72) == 72);
    /* Stored zero is distinct from an absent preference (mask bit set). */
    assert(carplay_preferences_get(CARPLAY_PREF_BUTTON_LEFT, CARPLAY_BOARD_KEY_LEFT_DEFAULT) ==
           CARPLAY_BUTTON_ACTION_BACK);
    assert(carplay_preferences_get(CARPLAY_PREF_BUTTON_UP, CARPLAY_BOARD_KEY_UP_DEFAULT) ==
           CARPLAY_BUTTON_ACTION_PREVIOUS);
    assert(carplay_preferences_get(CARPLAY_PREF_BUTTON_DOWN, CARPLAY_BOARD_KEY_DOWN_DEFAULT) ==
           CARPLAY_BUTTON_ACTION_NEXT);
    assert(carplay_preferences_get(CARPLAY_PREF_BUTTON_RIGHT, CARPLAY_BOARD_KEY_RIGHT_DEFAULT) ==
           CARPLAY_BUTTON_ACTION_NONE);

    puts("Launcher preferences: board-key bindings, name validation and persisted frame rate passed");
    return 0;
}

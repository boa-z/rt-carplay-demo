/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Actual D213 KEYADC decode/debounce/dispatch with modeled phone and prefs. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define CARPLAY_PREFERENCES_EXTERNAL_PROVIDER
#include "../../platform/board_keys_lubanlite.c"

static unsigned stored[CARPLAY_PREF_COUNT];
static bool stored_present[CARPLAY_PREF_COUNT];
static unsigned phone_calls, siri_calls;
static carplay_phone_action_t last_action;

unsigned carplay_preferences_get(carplay_preference_t key, unsigned fallback)
{
    assert((unsigned)key < CARPLAY_PREF_COUNT);
    return stored_present[key] ? stored[key] : fallback;
}

int carplay_preferences_set(carplay_preference_t key, unsigned value)
{
    assert((unsigned)key < CARPLAY_PREF_COUNT);
    stored[key] = value;
    stored_present[key] = true;
    return 0;
}

int carplay_app_phone_action(carplay_phone_action_t action)
{
    assert(action >= CARPLAY_PHONE_BACK && action <= CARPLAY_PHONE_NEXT);
    last_action = action;
    ++phone_calls;
    return 0;
}

int carplay_app_request_siri(void)
{
    ++siri_calls;
    return 0;
}

bool carplay_app_is_running(void)
{
    return false;
}

void rt_thread_mdelay(int ms)
{
    (void)ms;
}

rt_thread_t rt_thread_create(const char *name, void (*entry)(void *), void *arg,
                             unsigned stack, unsigned priority, unsigned tick)
{
    (void)name;
    (void)entry;
    (void)arg;
    (void)stack;
    (void)priority;
    (void)tick;
    return NULL;
}

int rt_thread_startup(rt_thread_t thread)
{
    (void)thread;
    return RT_EOK;
}

int rt_thread_delete(rt_thread_t thread)
{
    (void)thread;
    return RT_EOK;
}

rt_device_t rt_device_find(const char *name)
{
    (void)name;
    return NULL;
}

int rt_device_open(rt_device_t device, int flags)
{
    (void)device;
    (void)flags;
    return -RT_ENOSYS;
}

int rt_device_close(rt_device_t device)
{
    (void)device;
    return -RT_ENOSYS;
}

rt_size_t rt_device_read(rt_device_t device, int channel, void *buffer, rt_size_t size)
{
    (void)device;
    (void)channel;
    (void)buffer;
    (void)size;
    return 0;
}

rt_err_t rt_adc_enable(rt_adc_device_t device, int channel)
{
    (void)device;
    (void)channel;
    return -RT_ENOSYS;
}

rt_err_t rt_adc_disable(rt_adc_device_t device, int channel)
{
    (void)device;
    (void)channel;
    return -RT_ENOSYS;
}

int rt_kprintf(const char *format, ...)
{
    (void)format;
    return 0;
}

static void expect_phone(board_key_t key, carplay_phone_action_t expected)
{
    unsigned before = phone_calls, siri = siri_calls;
    board_key_dispatch(key);
    assert(phone_calls == before + 1U && siri_calls == siri && last_action == expected);
}

static void expect_siri(board_key_t key)
{
    unsigned before = phone_calls, siri = siri_calls;
    board_key_dispatch(key);
    assert(phone_calls == before && siri_calls == siri + 1U);
}

static void expect_none(board_key_t key)
{
    unsigned before = phone_calls, siri = siri_calls;
    board_key_dispatch(key);
    assert(phone_calls == before && siri_calls == siri);
}

int main(void)
{
    /* ADC windows and stable-read arming: one action per press, no repeats. */
    assert(board_key_decode(4095) == BOARD_KEY_RELEASED);
    assert(board_key_decode(3600) == BOARD_KEY_RELEASED);
    assert(board_key_decode(3599) == BOARD_KEY_UNKNOWN);
    assert(board_key_decode(590) == BOARD_KEY_UP);
    assert(board_key_decode(230) == BOARD_KEY_UP);
    assert(board_key_decode(229) == BOARD_KEY_UNKNOWN);
    assert(board_key_decode(900) == BOARD_KEY_DOWN);
    assert(board_key_decode(1280) == BOARD_KEY_DOWN);
    assert(board_key_decode(1281) == BOARD_KEY_UNKNOWN);
    assert(board_key_decode(1770) == BOARD_KEY_LEFT);
    assert(board_key_decode(2200) == BOARD_KEY_LEFT);
    assert(board_key_decode(2460) == BOARD_KEY_RIGHT);
    assert(board_key_decode(2910) == BOARD_KEY_RIGHT);
    assert(board_key_decode(2911) == BOARD_KEY_UNKNOWN);
    key_debounce_t debounce = { 0 };
    for (unsigned i = 0; i < 3U; ++i)
        assert(board_key_update(&debounce, 4000) == BOARD_KEY_UNKNOWN);
    assert(debounce.armed);
    assert(board_key_update(&debounce, 400) == BOARD_KEY_UNKNOWN);
    assert(board_key_update(&debounce, 400) == BOARD_KEY_UNKNOWN);
    assert(board_key_update(&debounce, 400) == BOARD_KEY_UP);
    assert(!debounce.armed);
    for (unsigned i = 0; i < 5U; ++i)
        assert(board_key_update(&debounce, 400) == BOARD_KEY_UNKNOWN);
    assert(!debounce.armed);

    /* Factory mapping. */
    expect_phone(BOARD_KEY_UP, CARPLAY_PHONE_BACK);
    expect_phone(BOARD_KEY_DOWN, CARPLAY_PHONE_HOME);
    expect_siri(BOARD_KEY_LEFT);
    expect_phone(BOARD_KEY_RIGHT, CARPLAY_PHONE_PLAY_PAUSE);
    expect_none(BOARD_KEY_UNKNOWN);
    expect_none(BOARD_KEY_RELEASED);

    /* Settings overrides, including a configured no-op and an explicit Back
     * whose numeric action value is zero. */
    stored_present[CARPLAY_PREF_BUTTON_UP] = true;
    stored[CARPLAY_PREF_BUTTON_UP] = CARPLAY_BUTTON_ACTION_PREVIOUS;
    stored_present[CARPLAY_PREF_BUTTON_DOWN] = true;
    stored[CARPLAY_PREF_BUTTON_DOWN] = CARPLAY_BUTTON_ACTION_NEXT;
    stored_present[CARPLAY_PREF_BUTTON_LEFT] = true;
    stored[CARPLAY_PREF_BUTTON_LEFT] = CARPLAY_BUTTON_ACTION_BACK;
    stored_present[CARPLAY_PREF_BUTTON_RIGHT] = true;
    stored[CARPLAY_PREF_BUTTON_RIGHT] = CARPLAY_BUTTON_ACTION_NONE;
    expect_phone(BOARD_KEY_UP, CARPLAY_PHONE_PREVIOUS);
    expect_phone(BOARD_KEY_DOWN, CARPLAY_PHONE_NEXT);
    expect_phone(BOARD_KEY_LEFT, CARPLAY_PHONE_BACK);
    expect_none(BOARD_KEY_RIGHT);

    stored[CARPLAY_PREF_BUTTON_RIGHT] = CARPLAY_BUTTON_ACTION_SIRI;
    expect_siri(BOARD_KEY_RIGHT);
    stored[CARPLAY_PREF_BUTTON_UP] = CARPLAY_BUTTON_ACTION_NONE;
    expect_none(BOARD_KEY_UP);
    stored[CARPLAY_PREF_BUTTON_DOWN] = CARPLAY_BUTTON_ACTION_PLAY_PAUSE;
    expect_phone(BOARD_KEY_DOWN, CARPLAY_PHONE_PLAY_PAUSE);

    puts("D213 board keys: ADC windows, one-shot debounce, defaults and custom bindings passed");
    return 0;
}

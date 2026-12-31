/* SPDX-License-Identifier: MIT */
/* The settings page: values first, then the pages behind it. */
#include <stdio.h>

#include "app.h"
#include "battery.h"
#include "plat.h"
#include "screen.h"
#include "settings.h"
#include "sound.h"
#include "text.h"
#include "ui_int.h"

/* a row is a setting_t or one of these */
enum { ROW_OWN = SET_COUNT, ROW_FORGET, ROW_WIFI, ROW_TEST, ROW_UPDATE, ROW_FORMAT, ROW_RECOVERY, ROW_ABOUT, ROW_IDS };

static const uint8_t rows[] = {
    SET_BRIGHTNESS, SET_DIM, SET_OFF, SET_SOUND, SET_BATTERY, SET_PASSWORD, ROW_OWN, SET_KEYMEM,
    ROW_FORGET, SET_MLOCK, ROW_WIFI, ROW_TEST, ROW_UPDATE, ROW_FORMAT, ROW_RECOVERY, ROW_ABOUT};

TEXTS static const char names[ROW_IDS][TEXT_ROW(18)] = {
    "Brightness", "Dim after", "Switch off after", "Sound", "Battery", "T5577 lock", "Key memory", "M+ lock",
    "Own password", "Forget key memory", "WiFi", "Hardware test",
    "Update", "Format drive", "Recovery drive", "About"};

static ui_list_pos_t pos;

static uint32_t count(void)
{
    return sizeof rows;
}

static void time_text(uint32_t s, char *out, size_t size)
{
    if (!s)
        ok_snprintf(out, size, T("never"));
    else if (s < 60)
        ok_snprintf(out, size, "%u s", (unsigned)s);
    else
        ok_snprintf(out, size, T("%u min"), (unsigned)(s / 60));
}

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    i = rows[i];
    const char *name = i == ROW_FORMAT && !app_layout() ? "Set up drive" : names[i];

    ok_snprintf(text, text_size, "%s", name);
    if (i == SET_BRIGHTNESS) {
        ok_snprintf(value, value_size, "%u %%", (unsigned)settings_get(SET_BRIGHTNESS));
    } else if (i == SET_DIM || i == SET_OFF) {
        time_text(settings_get((setting_t)i), value, value_size);
    } else if (i == SET_SOUND) {
        TEXTS static const char sounds[SOUND_SETS][TEXT_ROW(14)] = {"all", "no key clicks", "off"};
        ok_snprintf(value, value_size, "%s", sounds[settings_get(SET_SOUND)]);
    } else if (i == SET_KEYMEM) {
        ok_snprintf(value, value_size, "%s", settings_get(SET_KEYMEM) ? "on" : T("off"));
    } else if (i == SET_BATTERY) {
        ok_snprintf(value, value_size, "%s%s", battery_types[settings_get(SET_BATTERY)].label,
                 screen_battery_odd() ? T(" check") : "");
    } else if (i == SET_PASSWORD) {
        ok_snprintf(value, value_size, "%s", settings_password_names[settings_get(SET_PASSWORD)]);
    } else if (i == ROW_OWN) {
        uint32_t own; /* the digits: on the page */
        ok_snprintf(value, value_size, "%s", settings_own(&own) ? T("set") : T("not set"));
    } else if (i == SET_MLOCK) {
        TEXTS static const char locks[MLOCKS][TEXT_ROW(9)] = {"nothing", "own keys", "all"};
        ok_snprintf(value, value_size, "%s", locks[settings_get(SET_MLOCK)]);
    }
}

const ui_list_t ui_settings_list = {.count = count, .row = row, .pos = &pos};

void ui_settings_init(void)
{
    pos = (ui_list_pos_t){0, 0};
}

void ui_settings_key(ok_key_t k)
{
    static const char *const page[] = {"password", "forget_keys", "wifi", "test", "update", "format", "recovery", "about"};
    uint32_t i = rows[pos.focus];

    if (k == K_BACK) {
        ui_go("home");
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_settings_list, k);
    } else if (i < SET_COUNT) {
        uint32_t before = settings_get((setting_t)i);
        if (k == K_LEFT || k == K_RIGHT)
            settings_turn((setting_t)i, k == K_LEFT ? -1 : 1, false, plat_millis());
        else if (k == K_OK)
            settings_turn((setting_t)i, 1, true, plat_millis());
        if (i == SET_SOUND && settings_get(SET_SOUND) != before)
            sound_chosen();
    } else if (k == K_OK) {
        ui_go(i == ROW_FORMAT && !app_layout() ? "setup" : page[i - ROW_OWN]);
    }
}

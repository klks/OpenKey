/* SPDX-License-Identifier: MIT */
/* The commands about the unit: info, update, memory, settings, sound, tests. */
#include "cmd_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "assets.h"
#include "battery.h"
#include "card.h"
#include "hwreport.h"
#include "hwtest.h"
#include "ok_layout.h"
#include "plat.h"
#include "screen.h"
#include "settings.h"
#include "sound.h"
#include "state.h"
#include "text.h"
#include "ui.h"
#include "update.h"

static const char *version_text(uint32_t v, char out[16])
{
    ok_snprintf(out, 16, "%u.%u.%u", (unsigned)(v >> 24), (unsigned)((v >> 16) & 0xFF), (unsigned)(v & 0xFFFF));
    return out;
}

/* Unix seconds to "YYYY-MM-DD HH:MM" (civil from days, H. Hinnant's method) */
static void date_text(uint32_t t, char out[20])
{
    uint32_t z = t / 86400u + 719468u, secs = t % 86400u;
    uint32_t era = z / 146097u, doe = z - era * 146097u;
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u), mp = (5u * doy + 2u) / 153u;
    uint32_t d = doy - (153u * mp + 2u) / 5u + 1u, m = mp < 10 ? mp + 3 : mp - 9;
    uint32_t y = yoe + era * 400u + (m <= 2);

    ok_snprintf(out, 20, "%04u-%02u-%02u %02u:%02u", (unsigned)y % 10000u, (unsigned)m % 100u, (unsigned)d % 100u,
             (unsigned)(secs / 3600u), (unsigned)(secs / 60u % 60u));
}

static const char *state_name(uint8_t s)
{
    static const char *const names[] = {"none", "waiting", "installing", "trial", "good", "returned"};

    return s < sizeof names / sizeof names[0] ? names[s] : "unknown";
}

void cmd_info(void)
{
    char v[16], d[20];
    uint32_t free_kb;
    ok_state_t st = ok_state_read();

    cmd_printfl("version %s", version_text(plat_version(), v));
    date_text(plat_build_time(), d);
    cmd_printfl("built %s UTC", d);
    cmd_printfl("board %s", OK_BOARD_NAME);
    cmd_printfl("chip %08lx serial %s", (unsigned long)plat_chip_id(), plat_serial());
    cmd_printfl("reset %s", plat_reset_reason());
    cmd_printfl("layout %s", app_layout() ? "yes" : "no");
    if (assets_ok())
        cmd_printfl("assets ok slot %d", assets_slot());
    else
        cmd_print("assets missing");
    switch (app_drive(&free_kb)) {
    case DRIVE_READY:
        cmd_printfl("drive %lu KB free", (unsigned long)free_kb);
        break;
    case DRIVE_UNREADABLE:
        cmd_print("drive unreadable");
        break;
    default:
        cmd_print("drive none");
    }
    cmd_printfl("state %s attempts %u", state_name(st.state), st.attempts);
    if (plat_usb_power())
        cmd_print("battery usb");
    else
        cmd_printfl("battery %lu mV", (unsigned long)plat_battery_mv());
    cmd_printfl("uptime %lu s", (unsigned long)(plat_millis() / 1000u));
    cmd_printfl("screen %s", screen_dim() ? "dim" : "on");
}

void cmd_update_status(void)
{
    char v[16];

    cmd_printfl("present %s", version_text(plat_version(), v));
    switch (update_state()) {
    case UPDATE_RECEIVING:
        cmd_printfl("receiving %lu%%", (unsigned long)update_percent());
        break;
    case UPDATE_READY:
        cmd_printfl("ready %s", version_text(update_version(), v));
        break;
    case UPDATE_BAD:
        cmd_printfl("bad %s", update_reason());
        break;
    case UPDATE_PACK:
        cmd_print("assets installed");
        break;
    default:
        cmd_print("idle");
    }
    if (app_report() == REPORT_INSTALLED)
        cmd_print("report installed");
    else if (app_report() == REPORT_RETURNED)
        cmd_print("report returned");
    cmd_printfl("state %s", state_name(ok_state_read().state));
}

void cmd_mem(void)
{
    uint32_t used, peak, size, now, worst;

    ui_heap(&used, &peak, &size);
    cmd_printfl("heap %lu now, %lu peak, %lu size", (unsigned long)used, (unsigned long)peak, (unsigned long)size);
    plat_stack(&now, &worst);
    cmd_printfl("stack %lu now, %lu worst", (unsigned long)now, (unsigned long)worst);
}

void cmd_settings_list(void)
{
    for (int i = 0; i < SET_COUNT; i++) {
        uint32_t v = settings_get((setting_t)i);
        if (i == SET_SOUND)
            cmd_printfl("%s %s", settings_name((setting_t)i), settings_sound_names[v]);
        else if (i == SET_BATTERY)
            cmd_printfl("%s %s", settings_name((setting_t)i), battery_types[v].name);
        else if (i == SET_PASSWORD)
            cmd_printfl("%s %s", settings_name((setting_t)i), settings_password_names[v]);
        else if (i == SET_KEYMEM)
            cmd_printfl("%s %s", settings_name((setting_t)i), v ? "on" : T("off"));
        else if (i == SET_MLOCK)
            cmd_printfl("%s %s", settings_name((setting_t)i), settings_mlock_names[v]);
        else
            cmd_printfl("%s %lu", settings_name((setting_t)i), (unsigned long)v);
    }
    uint32_t own;
    if (settings_own(&own))
        cmd_printfl(T("own %08lX"), (unsigned long)own);
}

const char *cmd_set(const char *name, const char *value)
{
    uint32_t v = 0;
    bool ok = false;

    int s = settings_find(name);
    if (!strcmp(name, "own")) { /* 8 hex digits, and chooses it */
        if (!value || strlen(value) != 8 || strspn(value, "0123456789abcdefABCDEF") != 8)
            return T("bad value");
        settings_set_own((uint32_t)strtoul(value, NULL, 16), plat_millis());
        cmd_acted();
        return NULL;
    }
    if (s < 0)
        return T("unknown setting");
    if (!value)
        return T("which value");
    if (s == SET_BATTERY) {
        while (v < battery_type_count && strcmp(value, battery_types[v].name) != 0)
            v++;
        ok = v < battery_type_count;
    } else if (s == SET_SOUND) {
        while (v < SOUND_SETS && strcmp(value, settings_sound_names[v]) != 0)
            v++;
        ok = v < SOUND_SETS;
    } else if (s == SET_PASSWORD) {
        while (v < PASSWORDS && strcmp(value, settings_password_names[v]) != 0)
            v++;
        ok = v < PASSWORDS;
    } else if (s == SET_KEYMEM) {
        v = !strcmp(value, "on");
        ok = v || !strcmp(value, "off");
    } else if (s == SET_MLOCK) {
        while (v < MLOCKS && strcmp(value, settings_mlock_names[v]) != 0)
            v++;
        ok = v < MLOCKS;
    } else {
        ok = cmd_number(value, 100000, &v);
    }
    uint32_t before = settings_get((setting_t)s);
    if (!ok || !settings_set((setting_t)s, v, plat_millis()))
        return T("bad value");
    if (s == SET_SOUND && v != before)
        sound_chosen();
    cmd_acted();
    return NULL;
}

void cmd_sound_command(const char *name)
{
    if (name) {
        int s = sound_find(name);
        if (s < 0) {
            cmd_done(T("key, good, bad or ask"));
            return;
        }
        cmd_acted();
        sound_play((sound_t)s);
    } else {
        uint32_t n;
        bool played;
        const char *last = sound_last(&n, &played);
        if (last)
            cmd_printfl("%s %lu %s", last, (unsigned long)n, played ? T("played") : T("muted"));
        else
            cmd_print(T("none 0"));
    }
    cmd_done(NULL);
}

static void test_list(void)
{
    char line[128];

    for (int t = 0; t < T_COUNT; t++) {
        hwtest_line((hwtest_t)t, line, sizeof line);
        cmd_print(line);
    }
    if (report_text())
        cmd_printfl(T("report %s"), report_text());
    cmd_done(NULL);
}

/* a: all, report or a test's name, which may be two words */
void cmd_test_command(const char *a, const char *b)
{
    char name[24];
    const char *why;

    if (!a) {
        test_list();
        return;
    }
    ok_snprintf(name, sizeof name, "%s%s%s", a, b ? " " : "", b ? b : "");
    int t = hwtest_find(name);
    if (!strcmp(name, "report")) {
        why = report_start();
    } else if (!strcmp(name, "all") || (t >= 0 && t < T_AUTO)) {
        if (app_running(RUN_TEST | RUN_REPORT)) {
            why = T("busy");
        } else {
            const char *before = ui_page();
            ui_open("test"); /* first: leaving a page stops what it runs, opening this one a test */
            why = t < 0 ? hwtest_all() : hwtest_start((hwtest_t)t);
            if (why)
                ui_open(before);
        }
    } else if (t >= 0) {
        why = app_running(RUN_TEST | RUN_REPORT) ? T("busy") : ui_test((uint32_t)t);
    } else {
        why = T("unknown test");
    }
    if (!why)
        cmd_acted();
    cmd_done(why);
}

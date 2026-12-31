/* SPDX-License-Identifier: MIT */
#include "app.h"

#include <stddef.h>

#include "assets.h"
#include "battery.h"
#include "capture_save.h"
#include "cards.h"
#include "freq.h"
#include "hwreport.h"
#include "hwtest.h"
#include "journal.h"
#include "keylist.h"
#include "keymem.h"
#include "pcraw.h"
#include "sectors.h"
#include "session.h"
#include "ok_layout.h"
#include "plat.h"
#include "reading.h"
#include "screen.h"
#include "settings.h"
#include "sim.h"
#include "sim_save.h"
#include "sound.h"
#include "state.h"
#include "text.h"
#include "update.h"
#include "erase.h"
#include "write.h"
#include "volume.h"
#include "wifi.h"

#define ACTION_DELAY_MS 400u
#define QUIET_MS        2000u

static bool layout, changed, mark_good, wrote, empty;
static drive_state_t drive;
static uint32_t free_space, last_write, writes, action_at, action_delay;
#define HELD_MS 2000u /* at most for a frame, a session or a lock to be undone */
#define JOB_MS  10000u /* at most for a job or captured logins to end; a cut setup runs again */
static report_t report;
static action_t action;
static read_where_t where;

static void look(void)
{
    if (!layout)
        drive = DRIVE_NONE;
    else
        drive = volume_free(&free_space) ? DRIVE_READY : DRIVE_UNREADABLE;
}

void app_init(void)
{
    changed = wrote = empty = false;
    action = ACTION_NONE;
    free_space = 0;
    writes = 0;
    where = WHERE_ALL;
    update_init();
    ok_image_header_t me;
    plat_app_header(&me);
    assets_init(me.magic == OK_HDR_MAGIC ? me.assets : 0);
    job_reset();
    reading_init();
    hwtest_init();
    report_init();
    capture_save_init();
    wifi_init();
    settings_init();
    sound_init();
    freq_init();
    sim_init();
    screen_init(plat_millis());
    session_init();
    cards_init();
    layout = ok_layout_present();
    if (layout)
        journal_recover(); /* a change that the power cut short */
    uint8_t st = ok_state_read().state;
    report = st == OK_STATE_TRIAL ? REPORT_INSTALLED : st == OK_STATE_RETURNED ? REPORT_RETURNED : REPORT_NONE;
    mark_good = report != REPORT_NONE; /* "returned" becomes "good" too, so it is told once */
    look();
    keylist_init();
    keymem_init();
    pcraw_init();
}

bool app_running(uint32_t what)
{
    return ((what & RUN_ACTION) && action != ACTION_NONE) || ((what & RUN_JOB) && job_running() != JOB_NONE) ||
           ((what & RUN_UPDATE) && update_state() == UPDATE_RECEIVING) || ((what & RUN_CARDS) && cards_busy()) ||
           ((what & RUN_SCAN) && cards_scanning()) ||
           ((what & RUN_REPORT) && (report_busy() || capture_save_busy())) ||
           ((what & RUN_READ) && reading_active()) || ((what & RUN_CHECK) && reading_checking()) ||
           ((what & RUN_WRITE) && write_busy()) || ((what & RUN_SIM) && sim_busy()) ||
           ((what & RUN_FREQ) && freq_busy()) || ((what & RUN_TEST) && hwtest_busy()) ||
           ((what & RUN_WIFI) && wifi_busy());
}

/* nothing else has the drive or is trying keys; a check may: keymem waits for it; a simulation may */
static bool drive_idle(void)
{
    return layout && !app_running((RUN_ALONE | RUN_SCAN) & ~(RUN_CHECK | RUN_SIM)) &&
           (!plat_usb_power() || app_pc_quiet(QUIET_MS));
}

static void screen(uint32_t now)
{
    if (action != ACTION_NONE)
        return; /* on the way out: the screen stays as it is */

    screen_in_t in = {
        .now = now,
        .usb = plat_usb_power(),
        .busy = app_running((RUN_ALONE & ~(RUN_ACTION | RUN_CHECK)) | RUN_WIFI),
        .dim_s = settings_get(SET_DIM),
        .off_s = settings_get(SET_OFF),
        .type = settings_get(SET_BATTERY),
        .battery_mv = plat_battery_mv,
    };

    screen_step(&in);
    if (!in.busy && !in.usb && screen_battery() == BATTERY_EMPTY) {
        screen_wake();
        app_later(ACTION_OFF);
        action_delay = APP_EMPTY_MS;
        empty = true;
    } else if (screen_take_off()) {
        app_later(ACTION_OFF);
    }
}

void app_step(uint32_t now, bool works)
{
    report_step(now);
    capture_save_step(now);
    if (job_running() != JOB_NONE && job_running() != JOB_REPORT) {
        job_step();
        if (job_running() == JOB_NONE) {
            layout = ok_layout_present();
            changed = true;
            look();
            settings_touch(now);
            keylist_dirty();
        }
    }
    update_step(now);
    reading_step(now);
    if (hwtest_busy() || freq_busy())
        pcraw_stop(); /* a kept field gives way */
    pcraw_step(now);
    write_step(now);
    hwtest_step(now);
    wifi_step(now);
    freq_step(now);
    sim_step(now);
    cards_step(now);
    keymem_step(now, drive_idle() && !pcraw_busy());
    session_step(now);
    if (keylist_stale() && drive_idle() && !keymem_writing())
        keylist_step();
    sound_step(now);
    screen(now);
    if (!app_running(RUN_JOB | RUN_READ | RUN_TEST | RUN_WRITE) && !cards_writing()) /* one erase a round */
        settings_step(now);
    if (mark_good && works && now >= APP_GOOD_AFTER_MS && !plat_lf_held()) { /* flash stops the CPU */
        ok_state_write(OK_STATE_GOOD, 0);
        mark_good = false;
    }
    int32_t waited = (int32_t)(now - action_at) - (int32_t)action_delay;
    /* not while a page of a blank may be in the programming; it ends by itself */
    if (action != ACTION_NONE && !cards_writing() && !sim_save_last() && !keymem_writing() && waited >= 0 &&
        ((!plat_lf_held() && !write_busy()) || waited >= (int32_t)HELD_MS) &&
        ((job_running() == JOB_NONE && !capture_save_busy()) || waited >= (int32_t)JOB_MS)) {
        action_t a = action;
        action = ACTION_NONE;
        if (plat_lf_held())
            plat_lf_kill();
        write_kill();
        reading_stop();
        hwtest_stop();
        wifi_abort();
        freq_stop();
        sim_stop();
        sound_stop();
        settings_flush();
        if (a == ACTION_REBOOT)
            plat_reboot();
        else if (a == ACTION_RECOVERY)
            plat_recovery();
        else
            plat_off();
    }
}

bool app_layout(void)
{
    return layout;
}

drive_state_t app_drive(uint32_t *free_kb)
{
    if (free_kb)
        *free_kb = free_space;
    return drive;
}

void app_drive_look(void)
{
    if (!app_running(RUN_JOB | RUN_CARDS) && !keymem_writing() && app_pc_quiet(QUIET_MS))
        look();
}

bool app_pc_quiet(uint32_t ms)
{
    return !wrote || plat_millis() - last_write >= ms;
}

uint32_t app_write_count(void)
{
    return writes;
}

void app_drive_written(void)
{
    changed = true;
    look();
}

bool app_medium_present(void)
{
    return layout && job_running() == JOB_NONE && !session_hidden();
}

bool app_medium_changed(void)
{
    bool c = changed;
    changed = false;
    return c;
}

bool app_medium_stale(void)
{
    return changed;
}

void app_medium_refused(void)
{
    session_refused();
}

bool app_usb_write(uint32_t lba, const uint8_t *sector)
{
    if (!app_medium_present())
        return false;
    while (journal_pending()) { /* a failed change: it must not land on the PC's writes later */
        if (!journal_apply_step())
            return false;
    }
    if (!drive_write(lba, sector))
        return false;
    wrote = true;
    writes++;
    last_write = plat_millis();
    for (uint32_t i = 0; i < DRIVE_SECTOR_SIZE; i += 512)
        update_block(sector + i, last_write);
    return true;
}

const char *app_setup(void)
{
    if (app_running(RUN_ACTION | RUN_DRIVE | RUN_WRITE))
        return "busy";
    if (layout)
        return "already set up";
    reading_stop();
    hwtest_stop();
    freq_stop();
    keymem_drop();
    job_start(JOB_SETUP);
    sim_stop(); /* now, so that what it saves waits for the job */
    return NULL;
}

const char *app_format(void)
{
    if (app_running(RUN_ACTION | RUN_DRIVE | RUN_WRITE))
        return "busy";
    if (!layout)
        return "not set up";
    reading_stop();
    hwtest_stop();
    freq_stop();
    keymem_drop();
    job_start(JOB_FORMAT);
    sim_stop();
    return NULL;
}

bool app_busy(void)
{
    /* a pass or a check gives way */
    return app_running(RUN_ACTION | RUN_JOB | RUN_TEST | RUN_FREQ | RUN_WRITE | RUN_SIM);
}

static const char *no_pass(void)
{
    return app_busy() ? T("busy") : NULL;
}

const char *app_detect(read_where_t at)
{
    const char *why = no_pass();

    if (!why)
        reading_detect(plat_millis(), at);
    return why;
}

const char *app_read(read_where_t at)
{
    const char *why = no_pass();

    if (!why)
        reading_read(plat_millis(), at);
    return why;
}

const char *app_erase_look(void)
{
    const char *why = cards_busy() ? T("busy") : no_pass();

    return why ? why : erase_look(plat_millis());
}

const char *app_write_look(void)
{
    /* a write under way is not a reason to start over */
    const char *why = no_pass();

    return why ? why : write_look(plat_millis());
}

const char *app_write_look_phone(uint32_t which)
{
    const char *why = no_pass();

    return why ? why : write_look_phone(which, plat_millis());
}

const char *app_mf_magic(void)
{
    const char *why = no_pass();

    return why ? why : write_magic(plat_millis());
}

const char *app_write_seal(void)
{
    const char *why = no_pass();

    return why ? why : write_seal(plat_millis(), NULL);
}

const char *app_write_look_at(uint32_t khz)
{
    const char *why = no_pass();

    return why ? why : write_look_at(khz, plat_millis());
}

const char *app_read_found(uint32_t i)
{
    const char *why = no_pass();
    const read_found_t *f = reading_found(i);

    if (why)
        return why;
    if (!f)
        return T("no such card");
    if (!reading_read_found(plat_millis(), i))
        return T("more than one card: take one away");
    return NULL;
}

read_where_t app_where(void)
{
    return where;
}

void app_set_where(read_where_t at)
{
    where = at;
}

const char *app_update_confirm(void)
{
    if (action != ACTION_NONE || cards_writing() || write_busy())
        return "busy";
    if (update_state() != UPDATE_READY)
        return "no update";
    if (!plat_usb_power() && plat_battery_mv() < battery_types[settings_get(SET_BATTERY)].update_mv)
        return "battery too low";
    const char *why = update_confirm();
    if (!why)
        app_later(ACTION_REBOOT);
    return why;
}

report_t app_report(void)
{
    return report;
}

void app_report_done(void)
{
    report = REPORT_NONE;
}

void app_later(action_t a)
{
    if (empty)
        return; /* nothing else comes in between */
    write_abort();  /* a 125 kHz frame is finished first */
    reading_stop(); /* fields off before anything else happens */
    hwtest_stop();
    freq_stop();
    sim_stop();
    sim_save_end(); /* the last chance, also for a run that ended before */
    if (cards_waiting())
        cards_cancel();
    action = a;
    action_at = plat_millis();
    action_delay = ACTION_DELAY_MS;
}

action_t app_pending(void)
{
    return action;
}

bool app_battery_empty(void)
{
    return empty;
}

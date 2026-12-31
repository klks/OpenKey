/* SPDX-License-Identifier: MIT */
/* The pages of text. Each one only describes what it shows. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "icons.h"
#include "keylist.h"
#include "keymem.h"
#include "ok_layout.h"
#include "plat.h"
#include "text.h"
#include "ui_int.h"
#include "update.h"
#include "volume.h"

#define LOGO_Y (HEADER + 32)

static const char *refused; /* why the last OK on the update page did nothing */
static bool forget_asked;
static const char *forget_refused;
static uint32_t asked_at;

static lv_obj_t *title_label, *text_label, *bar, *percent_label, *hint_label;
static lv_obj_t *red_label, *guide_label;

#ifdef __GNUC__
static void add(char *to, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#endif

static void add(char *to, size_t size, const char *fmt, ...)
{
    size_t n = strlen(to);
    va_list ap;

    va_start(ap, fmt);
    ok_vsnprintf(to + n, size - n, fmt, ap);
    va_end(ap);
}

#define TEXTF(v, ...)  add((v)->text, sizeof (v)->text, __VA_ARGS__)
#define TITLE(v, s)    add((v)->title, sizeof (v)->title, "%s", s)
#define HINT(v, s)     add((v)->hint, sizeof (v)->hint, "%s", s)

static const char *version_text(uint32_t v)
{
    static char s[2][16];
    static uint32_t i;
    char *out = s[i++ & 1];

    ok_snprintf(out, sizeof s[0], "%u.%u.%u", (unsigned)(v >> 24), (unsigned)((v >> 16) & 0xFF),
             (unsigned)(v & 0xFFFF));
    return out;
}

void ui_ask_now(void)
{
    asked_at = plat_millis();
}

bool ui_may_confirm(uint32_t wait)
{
    return plat_millis() - asked_at >= wait;
}

void ui_pages_reset(void)
{
    ui_ask_now();
    forget_asked = false;
    forget_refused = NULL;
    refused = NULL;
}

/* ---- setup and format: plain texts, as they come before the pack ---- */

static void job_fill(view_t *v, job_t kind, const char *working)
{
    if (job_running() == kind) {
        TEXTF(v, "%s\nKeep the unit switched on.", working);
        v->percent = (int)job_percent();
    } else if (job_error()) {
        TEXTF(v, "Failed: %s.", job_error());
        HINT(v, "OK try again    BACK");
    }
}

void ui_setup_fill(view_t *v)
{
    TITLE(v, "First start");
    job_fill(v, JOB_SETUP, "Erasing. This takes up to\n2 minutes.");
    if (v->text[0])
        return;
    if (app_layout()) {
        TEXTF(v, "The drive is already set up.");
        HINT(v, "BACK");
    } else {
        TEXTF(v, "Everything saved by the old firmware will be erased.\n\n"
                 "Cards, settings and passwords cannot be brought back.");
        HINT(v, "OK erase    BACK not now");
    }
}

void ui_setup_key(ok_key_t k)
{
    if (job_running() != JOB_NONE)
        return;
    if (k == K_OK && ui_may_confirm(ASK_WAIT_MS))
        app_setup();
    else if (k == K_BACK)
        ui_back();
}

void ui_format_fill(view_t *v)
{
    TITLE(v, "Format drive");
    job_fill(v, JOB_FORMAT, "Formatting.");
    if (v->text[0])
        return;
    if (!app_layout()) {
        TEXTF(v, "No drive yet.");
        HINT(v, "BACK");
    } else {
        TEXTF(v, "All files on the OPENKEY drive will be erased.");
        HINT(v, "OK format    BACK cancel");
    }
}

void ui_format_key(ok_key_t k)
{
    if (job_running() != JOB_NONE)
        return;
    if (k == K_OK && ui_may_confirm(ASK_WAIT_MS))
        app_format();
    else if (k == K_BACK)
        ui_back();
}

/* ---- update ---- */

void ui_update_fill(view_t *v)
{
    TITLE(v, "Update");
    if (app_pending() == ACTION_REBOOT) {
        TEXTF(v, "Restarting to install.");
        return;
    }
    switch (update_state()) {
    case UPDATE_RECEIVING:
        TEXTF(v, "Receiving the file.");
        v->percent = (int)update_percent();
        HINT(v, "BACK cancel");
        break;
    case UPDATE_READY:
        TEXTF(v, "Present:  %s\nNew:  %s", version_text(plat_version()), version_text(update_version()));
        if (refused)
            TEXTF(v, "\n\nNot installed: %s.", refused);
        HINT(v, "OK install    BACK cancel");
        break;
    case UPDATE_BAD:
        TEXTF(v, "Cannot install:\n%s.", update_reason());
        HINT(v, "BACK");
        break;
    case UPDATE_PACK:
        TEXTF(v, "Fonts installed.\n\nVersion %s runs already.", version_text(plat_version()));
        HINT(v, "OK");
        break;
    default:
        if (app_report() == REPORT_INSTALLED) {
            TEXTF(v, "Installed version %s.", version_text(plat_version()));
            HINT(v, "OK");
        } else if (app_report() == REPORT_RETURNED) {
            TEXTF(v, "The update did not run.\nBack to version %s.", version_text(plat_version()));
            HINT(v, "OK");
        } else if (app_layout()) {
            TEXTF(v, "No update yet.\n\nCopy openkey.uf2 onto the OPENKEY drive.");
            HINT(v, "BACK");
        } else {
            TEXTF(v, "No drive yet: set it up first.");
            HINT(v, "BACK");
        }
    }
}

void ui_update_key(ok_key_t k)
{
    if (app_pending() != ACTION_NONE)
        return;
    if (k == K_OK) {
        if (update_state() == UPDATE_READY) {
            if (ui_may_confirm(ASK_WAIT_MS))
                refused = app_update_confirm();
        } else if (update_state() == UPDATE_PACK) {
            update_drop();
            ui_back();
        } else if (update_state() == UPDATE_IDLE && app_report() != REPORT_NONE) {
            app_report_done();
            ui_back();
        }
    } else if (k == K_BACK) {
        update_drop();
        app_report_done();
        ui_back();
    }
}

/* ---- forgetting the remembered keys ---- */

void ui_forget_fill(view_t *v)
{
    const char *why = forget_refused ? forget_refused : forget_asked ? keymem_error() : NULL;

    TITLE(v, T("Forget keys"));
    if (why) {
        TEXTF(v, T("Not forgotten:\n%s."), why);
    } else if (!forget_asked) {
        if (keylist_info()->memory) /* not known while the memory is off */
            TEXTF(v, T("Forget the %u remembered keys?"), (unsigned)keylist_info()->memory);
        else
            TEXTF(v, T("Forget the remembered keys?"));
        TEXTF(v, T("\n\nThe key lists stay."));
        HINT(v, T("OK forget    BACK keep"));
        return;
    } else if (keymem_forgetting()) {
        TEXTF(v, "%s", keymem_writing() ? T("Forgetting...") : T("Waiting for the PC."));
    } else {
        TEXTF(v, T("Forgotten."));
    }
    HINT(v, T("BACK"));
}

void ui_forget_key(ok_key_t k)
{
    if (k == K_BACK) {
        ui_back();
    } else if (k == K_OK && !forget_asked && ui_may_confirm(ASK_WAIT_MS)) {
        forget_refused = keymem_forget();
        forget_asked = !forget_refused;
    }
}

/* ---- the rest ---- */

void ui_about_fill(view_t *v)
{
    const char *serial = plat_serial();
    uint32_t kb;

    TITLE(v, T("About"));
    TEXTF(v, T("OpenKey %s\nBoard %s\nChip %08lx\nSerial\n%.12s\n%s\n\n"), version_text(plat_version()),
          OK_BOARD_NAME, (unsigned long)plat_chip_id(), serial, strlen(serial) > 12 ? serial + 12 : "");
    switch (app_drive(&kb)) {
    case DRIVE_READY:
        TEXTF(v, T("Drive: %lu.%lu MB free"), (unsigned long)(kb / 1024), (unsigned long)(kb % 1024 * 10 / 1024));
        break;
    case DRIVE_UNREADABLE:
        TEXTF(v, T("Drive: not readable"));
        break;
    default:
        TEXTF(v, T("No drive yet"));
    }
    TEXTF(v, T("\nOpen firmware, MIT."));
    HINT(v, T("BACK"));
}

void ui_recovery_fill(view_t *v)
{
    TITLE(v, "Recovery drive");
    if (app_pending() == ACTION_RECOVERY) {
        TEXTF(v, "Restarting.");
        return;
    }
    TEXTF(v, "Restarts as a drive that takes a firmware file.\n\nThe app is not running meanwhile.");
    HINT(v, "OK restart    BACK cancel");
}

void ui_recovery_key(ok_key_t k)
{
    if (app_pending() != ACTION_NONE)
        return;
    if (k == K_OK && ui_may_confirm(ASK_WAIT_MS))
        app_later(ACTION_RECOVERY);
    else if (k == K_BACK)
        ui_back();
}

void ui_power_fill(view_t *v)
{
    if (app_battery_empty())
        TEXTF(v, "Battery empty");
    else if (app_pending() == ACTION_REBOOT || app_pending() == ACTION_RECOVERY)
        TEXTF(v, "Restarting.");
    else
        TEXTF(v, "Switching off.");
}

void ui_back_key(ok_key_t k)
{
    if (k == K_BACK)
        ui_back();
}

/* ---- widgets ---- */

static void build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_MODE_CLIP); /* one line: card names */
    lv_obj_set_height(title_label, lv_font_get_line_height(&font_16));
    text_label = ui_label(box, &font_16, TEXT, MARGIN, HEADER + 40, WIDE, LV_TEXT_ALIGN_LEFT);

    guide_label = ui_label(box, &font_14, BRASS, MARGIN, HEADER + 2, WIDE, LV_TEXT_ALIGN_LEFT);
    red_label = ui_label(box, &font_16, RED, MARGIN, HEADER + 40, WIDE, LV_TEXT_ALIGN_LEFT);
    bar = lv_bar_create(box);
    ui_bare(bar);
    lv_obj_set_size(bar, WIDE, 12);
    lv_obj_set_pos(bar, MARGIN, 232);
    lv_obj_set_style_bg_color(bar, lv_color_hex(TILE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(BRASS), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    percent_label = ui_label(box, &font_14, TEXT, MARGIN, 250, WIDE, LV_TEXT_ALIGN_CENTER);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 296, WIDE, LV_TEXT_ALIGN_CENTER);
}

static void refresh(const page_t *p)
{
    view_t v = {.percent = -1};

    p->fill(&v);
    ui_set_text(title_label, v.title);
    ui_set_text(guide_label, v.guide);
    ui_show(title_label, !v.guide[0]);
    ui_show(guide_label, v.guide[0]);
    ui_set_text(text_label, v.text);
    ui_set_text(hint_label, v.hint);
    ui_set_text(red_label, v.red);
    ui_show(red_label, v.red[0]);
    if (v.red[0]) {
        lv_obj_update_layout(text_label);
        lv_obj_set_y(red_label, HEADER + 40 + lv_obj_get_height(text_label) + (v.text[0] ? 4 : 0));
    }
    lv_obj_set_y(hint_label, strchr(v.hint, '\n') ? 280 : 296); /* two lines end at the same height */
    ui_show(bar, v.percent >= 0);
    ui_show(percent_label, v.percent >= 0);
    if (v.percent >= 0) {
        char s[8];
        if (lv_bar_get_value(bar) != v.percent)
            lv_bar_set_value(bar, v.percent, LV_ANIM_OFF);
        ok_snprintf(s, sizeof s, "%d %%", v.percent);
        ui_set_text(percent_label, s);
    }
}

static void texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(lv_obj_is_hidden(title_label) ? guide_label : title_label));
    ui_say(print, "  ", lv_label_get_text(text_label));
    if (!lv_obj_is_hidden(red_label))
        ui_say(print, "! ", lv_label_get_text(red_label));
    if (!lv_obj_is_hidden(percent_label))
        ui_say(print, "  ", lv_label_get_text(percent_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_view_kind = {build, refresh, texts};

/* a page of text with the logo between title and text */
static void about_build(lv_obj_t *box)
{
    build(box);
    lv_obj_t *logo = lv_image_create(box);
    lv_image_set_src(logo, &logo_about); /* drawn from the asset pack */
    lv_obj_set_style_image_recolor(logo, lv_color_hex(BRASS), 0);
    lv_obj_set_pos(logo, ((int32_t)UI_WIDTH - LOGO_W) / 2, LOGO_Y);
    lv_obj_set_y(text_label, LOGO_Y + LOGO_H + 6);
}

const ui_kind_t ui_about_kind = {about_build, refresh, texts};

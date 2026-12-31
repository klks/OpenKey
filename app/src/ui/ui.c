/* SPDX-License-Identifier: MIT */
/* The page table, the header and what every page shares. */
#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "assets.h"
#include "cardmode.h"
#include "cards.h"
#include "images.h"
#include "keyfind.h"
#include "lcd.h"
#include "plat.h"
#include "reading.h"
#include "screen.h"
#include "sound.h"
#include "text.h"
#include "ui_int.h"
#include "update.h"
#include "volume.h"
#include "write.h"

#define REFRESH_MS  100u

static const page_t pages[] = {
    {"home", "Home", &ui_menu_kind, ui_menu_key, NULL, NULL},
    {"card", "Card", &ui_view_kind, ui_card_key, ui_card_fill, NULL},
    {"card_menu", "Card menu", &ui_list_kind, ui_card_menu_key, NULL, &ui_card_menu_list},
    {"detect", "Detect", &ui_list_kind, ui_detect_key, NULL, &ui_found_list},
    {"edit", "Edit", &ui_list_kind, ui_edit_key, NULL, &ui_edit_list},
    {"edit_value", "Edit value", &ui_value_kind, ui_value_key, NULL, NULL},
    {"password", "Own password", &ui_value_kind, ui_value_key, NULL, NULL},
    {"edit_access", "Access", &ui_access_kind, ui_access_key, NULL, NULL},
    {"write", "Write", &ui_view_kind, ui_write_key, ui_write_fill, NULL},
    {"phone", "Phone/wristband", &ui_view_kind, ui_phone_key, ui_phone_fill, NULL},
    {"phone_card", "Phone step 1", &ui_view_kind, ui_phone_write_key, ui_phone_write_fill, NULL},
    {"phone_add", "Phone step 2", &ui_view_kind, ui_phone_add_key, ui_phone_add_fill, NULL},
    {"phone_write", "Phone step 3", &ui_view_kind, ui_phone_write_key, ui_phone_write_fill, NULL},
    {"card_keys", "Card keys", &ui_list_kind, ui_keys_key, NULL, &ui_keys_list},
    {"clone", "Clone card", &ui_view_kind, ui_card_key, ui_card_fill, NULL}, /* "card" with the guide */
    {"saved", "Saved cards", &ui_list_kind, ui_saved_key, NULL, &ui_saved_list},
    {"card_name", "Card name", &ui_name_kind, ui_name_key, NULL, NULL},
    {"card_delete", "Delete card", &ui_view_kind, ui_delete_key, ui_delete_fill, NULL},
    {"simulate", "Simulate", &ui_sim_kind, ui_sim_key, NULL, NULL},
    {"capture", "Capture keys", &ui_view_kind, ui_capture_key, ui_capture_fill, NULL},
    {"wifi", "WiFi", &ui_view_kind, ui_wifi_key, ui_wifi_fill, NULL},
    {"wifi_scan", "Networks", &ui_list_kind, ui_scan_key, NULL, &ui_scan_list},
    {"wifi_join", "Password", &ui_join_kind, ui_join_key, NULL, NULL},
    {"wifi_info", "Network", &ui_view_kind, ui_net_key, ui_net_fill, NULL},
    {"frequency", "Frequency", &ui_freq_kind, ui_freq_key, NULL, NULL},
    {"erase", "Erase card", &ui_view_kind, ui_erase_key, ui_erase_fill, NULL},
    {"settings", "Settings", &ui_list_kind, ui_settings_key, NULL, &ui_settings_list},
    {"forget_keys", "Forget keys", &ui_view_kind, ui_forget_key, ui_forget_fill, NULL},
    {"test", "Hardware test", &ui_list_kind, ui_test_key, NULL, &ui_test_list},
    {"test_keys", "Key test", &ui_keytest_kind, ui_keytest_key, NULL, NULL},
    {"test_screen", "Screen test", &ui_screentest_kind, ui_screentest_key, NULL, NULL},
    {"test_sound", "Buzzer test", &ui_view_kind, ui_soundtest_key, ui_soundtest_fill, NULL},
    {"test_card", "Card test", &ui_view_kind, ui_cardtest_key, ui_cardtest_fill, NULL},
    {"setup", "First start", &ui_view_kind, ui_setup_key, ui_setup_fill, NULL},
    {"update", "Update", &ui_view_kind, ui_update_key, ui_update_fill, NULL},
    {"format", "Format drive", &ui_view_kind, ui_format_key, ui_format_fill, NULL},
    {"recovery", "Recovery drive", &ui_view_kind, ui_recovery_key, ui_recovery_fill, NULL},
    {"about", "About", &ui_about_kind, ui_back_key, ui_about_fill, NULL},
    {"power", "Switching off", &ui_view_kind, ui_back_key, ui_power_fill, NULL},
};
#define PAGES (sizeof pages / sizeof pages[0])

static uint32_t current, from; /* from: the menu or the settings */
static const ui_kind_t *built;
static uint32_t seen_changes, seen_assets, refreshed;
static bool update_due;
static job_t was_running;
static lv_obj_t *box, *name_label, *battery_label;

/* ---- what the pages share ---- */

void ui_bare(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t colour, int32_t x, int32_t y, int32_t w,
                   lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);

    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_set_width(l, w);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, "");
    return l;
}

void ui_set_text(lv_obj_t *l, const char *s)
{
    s = text_get(s);
    if (strcmp(lv_label_get_text(l), s) != 0)
        lv_label_set_text(l, s);
}

void ui_show(lv_obj_t *o, bool yes)
{
    if (yes == lv_obj_is_hidden(o))
        lv_obj_set_hidden(o, !yes);
}

/* one line of output per line of text */
void ui_say(ui_print_t print, const char *mark, const char *s)
{
    char line[80];

    s = text_get(s); /* print() must not call text_get() for a moved text */
    while (*s) {
        size_t n = strcspn(s, "\n");
        if (n) {
            ok_snprintf(line, sizeof line, "%s%.*s", mark, (int)n, s);
            print(line);
        }
        s += n + (s[n] == '\n');
    }
}

void ui_go(const char *id)
{
    ui_open(id);
}

void ui_back(void)
{
    ui_open(pages[from].id);
}

/* ---- the screen ---- */

/* the antenna coil of app/assets/background.svg */
static void draw_coil(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t d;

    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = lv_color_hex(COIL);
    d.border_width = 3;
    for (int i = 0; i < 8; i++) {
        lv_area_t a = {83 + 13 * i, 199 + 13 * i, 385 - 13 * i, 501 - 13 * i};
        d.radius = 35 - 4 * i;
        lv_draw_rect(layer, &d, &a);
    }
}

static void build(void)
{
    lv_obj_t *s = lv_screen_active();

    ui_bare(s);
    lv_obj_set_style_bg_color(s, lv_color_hex(GROUND), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(s, draw_coil, LV_EVENT_DRAW_MAIN_END, NULL);

    name_label = ui_label(s, &font_16, BRASS, MARGIN, 5, 100, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(name_label, "OPENKEY");
    battery_label = ui_label(s, &font_14, TEXT, (int32_t)UI_WIDTH - MARGIN - 110, 6, 110,
                             LV_TEXT_ALIGN_RIGHT);
    box = NULL;
    built = NULL;
}

/* plain texts: on every page, the first start's too */
static void header(void)
{
    char s[20] = "";
    uint32_t mv;

    if (plat_usb_power()) {
        ok_snprintf(s, sizeof s, "USB");
    } else {
        bool low = screen_battery() != BATTERY_OK;
        mv = low ? screen_battery_mv() : plat_battery_mv();
        if (mv)
            ok_snprintf(s, sizeof s, "%s%lu.%02lu V", low ? "Low " : "", (unsigned long)(mv / 1000),
                     (unsigned long)(mv % 1000 / 10));
    }
    ui_set_text(battery_label, s);
}

static void refresh(void)
{
    const page_t *p = &pages[current];

    if (p->kind != built) {
        if (box)
            lv_obj_delete(box);
        box = lv_obj_create(lv_screen_active());
        ui_bare(box);
        lv_obj_set_size(box, UI_WIDTH, UI_HEIGHT);
        p->kind->build(box);
        built = p->kind;
    }
    header();
    p->kind->refresh(p);
}

/* ---- sounds ---- */

static uint32_t seen; /* FNV-1a of what is on screen */

static void sum(const char *s)
{
    do
        seen = (seen ^ (uint8_t)*s) * 16777619u;
    while (*s++);
}

static uint32_t screen_sum(void)
{
    seen = 2166136261u;
    sum(ui_page());
    ui_texts(sum);
    return seen;
}

/* the pages that ask before erasing */
static bool asks(const char *id)
{
    if (job_running() != JOB_NONE)
        return false;
    return (!strcmp(id, "setup") && !app_layout()) || (!strcmp(id, "format") && app_layout()) ||
           (!strcmp(id, "card_delete") && cards_file()) || !strcmp(id, "forget_keys");
}

/* ---- ui.h ---- */

void ui_init(void)
{
    fonts_update(); /* LVGL's default font is one of them */
    lcd_init();
    images_init();
    build();
    ui_menu_init();
    ui_settings_init();
    ui_saved_init();
    ui_card_init();
    ui_edit_init();
    ui_test_init();
    ui_sim_init();
    ui_capture_init();
    ui_clone_end();
    ui_pages_reset();
    current = from = 0;
    seen_changes = update_changes();
    seen_assets = assets_changes();
    update_due = false;
    was_running = JOB_NONE;
    refresh();
    if (!app_layout())
        ui_go("setup");
    else if (app_report() != REPORT_NONE)
        ui_go("update");
}

void ui_step(uint32_t now)
{
    job_t running = job_running();
    action_t pending = app_pending();

    if (was_running != JOB_NONE && was_running != JOB_REPORT && running == JOB_NONE && !job_error() &&
        (!strcmp(ui_page(), "setup") || !strcmp(ui_page(), "format")))
        ui_go("home");
    was_running = running;

    if (assets_changes() != seen_assets) {
        seen_assets = assets_changes();
        bool fonts = fonts_update(), images = images_update();
        if (fonts || images) { /* the pack came: every text again, the page built anew */
            lv_obj_report_style_change(NULL);
            built = NULL;
            refresh();
            lv_obj_invalidate(lv_screen_active());
        }
    }
    if (update_changes() != seen_changes) {
        seen_changes = update_changes();
        ui_pages_reset();
        update_due = update_state() != UPDATE_IDLE;
        if (update_due)
            screen_wake();
    }
    if (update_due && !write_busy()) { /* a write or erase keeps its page to the end */
        update_due = false;
        if (running == JOB_NONE && strcmp(ui_page(), "update") != 0)
            ui_go("update");
    }
    /* the menu has no line to say it is restarting */
    bool leaving = pending == ACTION_OFF || (pending != ACTION_NONE && current == 0);
    if (leaving && strcmp(ui_page(), "power") != 0) {
        ui_go("power");
        lv_refr_now(NULL); /* seen before the panel goes dark */
    }
    ui_saved_step(now);
    ui_card_step();
    ui_clone_step();
    ui_test_step(now);
    if (now - refreshed >= REFRESH_MS) {
        refreshed = now;
        refresh();
        images_step();
    }
    cm_card_aside(true); /* it draws from its own copies */
    lv_timer_handler();
    cm_card_aside(false);
}

void ui_key(ok_key_t k)
{
    if (k == K_HELD_OFF) {
        if (app_pending() != ACTION_OFF)
            app_later(ACTION_OFF);
        return;
    }
    if (screen_touch(plat_millis()))
        return; /* it only woke the screen */
    if (app_pending() == ACTION_OFF)
        return;
    refresh();
    uint32_t was = screen_sum(), sounds, now;
    bool played;
    sound_last(&sounds, &played);
    if (k == K_BACK && keys_busy())
        keys_stop(); /* on any page */
    else
        pages[current].key(k);
    refresh();
    sound_last(&now, &played);
    if (now == sounds && screen_sum() != was)
        sound_play(SOUND_KEY); /* only for a key that did something and has no sound of its own */
}

bool ui_works(void)
{
    return lcd_drawn();
}

uint32_t ui_pages(void)
{
    return PAGES;
}

const char *ui_page_id(uint32_t i)
{
    return pages[i].id;
}

const char *ui_page_title(uint32_t i)
{
    return pages[i].title;
}

const char *ui_page(void)
{
    return pages[current].id;
}

bool ui_open(const char *id)
{
    if (!strcmp(id, "clone")) {
        ui_clone_start();
        id = "card";
    } else if (!strcmp(id, "home")) {
        ui_clone_end();
    }
    for (uint32_t i = 0; i < PAGES; i++) {
        if (strcmp(pages[i].id, id) == 0) {
            const char *before = ui_page();
            bool other = i != current;
            if (other) {
                if (!strcmp(ui_page(), "home") || !strcmp(ui_page(), "settings"))
                    from = current;
                if (!strcmp(id, "home") || !strcmp(id, "about"))
                    app_drive_look();
            }
            current = i;
            /* before the pages' own: they start what they show */
            ui_wifi_opened(before, pages[i].id);
            if (strcmp(id, "card") != 0 && strcmp(id, "detect") != 0)
                reading_cancel(); /* a pass only runs on its own pages */
            ui_pages_reset();
            if (other) {
                ui_saved_opened(before, pages[i].id);
                ui_card_opened(before, pages[i].id);
                ui_edit_opened(before, pages[i].id);
                ui_test_opened(before, pages[i].id);
                ui_freq_opened(before, pages[i].id);
                ui_sim_opened(before, pages[i].id);
                ui_capture_opened(before, pages[i].id);
            }
            refresh();
            if (other && asks(pages[i].id))
                sound_play(SOUND_ASK);
            return true;
        }
    }
    return false;
}

void ui_texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(name_label));
    ui_say(print, "  ", lv_label_get_text(battery_label));
    built->texts(print);
}

void ui_heap(uint32_t *used, uint32_t *peak, uint32_t *size)
{
    lv_mem_monitor_t m;

    lv_mem_monitor(&m);
    *size = (uint32_t)m.total_size;
    *used = (uint32_t)(m.total_size - m.free_size);
    *peak = (uint32_t)m.max_used;
}

const uint16_t *ui_shot(uint32_t y, uint32_t lines)
{
    lv_area_t a = {0, (int32_t)y, (int32_t)UI_WIDTH - 1, (int32_t)(y + lines) - 1};

    lv_refr_now(NULL); /* what is pending first */
    lcd_capture((int32_t)y);
    lv_obj_invalidate_area(lv_screen_active(), &a);
    lv_refr_now(NULL);
    lcd_capture(-1);
    return lcd_captured();
}

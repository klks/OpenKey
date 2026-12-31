/* SPDX-License-Identifier: MIT */
/* The hardware test (docs/TEST.md): the list, and the tests with a person. */
#include <stdio.h>
#include <string.h>

#include "hwreport.h"
#include "hwtest.h"
#include "plat.h"
#include "sound.h"
#include "text.h"
#include "ui_int.h"

#define ROWS      (T_COUNT + 2) /* "Test all", the tests, "Save report" */
#define ROW_SAVE  (T_COUNT + 1)

#define ALL_KEYS  ((1u << HWTEST_KEYS) - 1)
#define HOLD_MS   2000u
#define SEEN_MS   1500u /* "All keys seen." is read this long */
#define GAP_MS    500u  /* between two sounds */
#define RAMP_MS   500u  /* a step of the brightness */

enum { C_RED, C_GREEN, C_BLUE, C_WHITE, C_BLACK, C_GREY, C_RAMP, C_ASK };

static ui_list_pos_t pos;
static int offer;     /* the test with a person offered, -1 none */
static bool all_run;  /* "Test all" from the page is running */
static const char *refused;
static uint32_t card_test = T_CARD_BACK;

static struct {
    uint32_t seen, back_at, done_at;
    bool holding, done;
} keys;

static struct {
    uint32_t step, since;
} scr;

static struct {
    uint32_t next, at;
} buzz;

/* ---- the list ---- */

static uint32_t count(void)
{
    return ROWS;
}

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    if (i == 0) {
        ok_snprintf(text, text_size, T("Test all"));
    } else if (i == ROW_SAVE) {
        ok_snprintf(text, text_size, T("Save report"));
    } else {
        hwtest_t t = (hwtest_t)(i - 1);
        ok_snprintf(text, text_size, "%s", hwtest_label(t));
        ok_snprintf(value, value_size, "%s", hwtest_running() == (int)t ? "..." : hwtest_result_text(t));
    }
}

/* the title says more about the row in focus */
static const char *title(void)
{
    static char s[32];
    uint32_t i = pos.focus;

    if (hwtest_busy())
        return T("Running...");
    if (offer >= 0)
        return T("OK test, RIGHT skip");
    if (refused)
        return refused;
    if (i == ROW_SAVE && report_text())
        return report_text();
    if (i && i < ROW_SAVE) {
        hwtest_t t = (hwtest_t)(i - 1);
        hwresult_t r = hwtest_result(t);
        if (hwtest_why(t))
            return hwtest_why(t);
        if (r == R_OK && t == T_BATTERY) {
            uint32_t mv = hwtest_value(t, 0), supply = hwtest_value(t, 1);
            if (mv)
                ok_snprintf(s, sizeof s, T("%u.%02u V, supply %u.%02u V"), (unsigned)(mv / 1000),
                         (unsigned)(mv % 1000 / 10), (unsigned)(supply / 1000), (unsigned)(supply % 1000 / 10));
            else
                ok_snprintf(s, sizeof s, T("USB, supply %u.%02u V"), (unsigned)(supply / 1000),
                         (unsigned)(supply % 1000 / 10));
            return s;
        }
        if (r == R_FAILED || (r == R_OK && t == T_USB)) {
            hwtest_values(t, s, sizeof s);
            return s;
        }
    }
    return T("Hardware test");
}

const ui_list_t ui_test_list = {.count = count, .row = row, .pos = &pos, .value_w = 90, .title = title};

static void offer_next(void)
{
    offer = offer + 1 < T_COUNT ? offer + 1 : -1;
    if (offer >= 0)
        pos.focus = (uint32_t)offer + 1;
}

static void run_row(uint32_t i)
{
    if (hwtest_busy())
        return;
    if (i == 0) {
        refused = hwtest_all();
        all_run = !refused;
        offer = -1;
    } else if (i == ROW_SAVE) {
        refused = report_start();
    } else if (i - 1 < T_AUTO) {
        refused = hwtest_start((hwtest_t)(i - 1));
    } else {
        refused = report_busy() ? T("busy") : ui_test(i - 1);
    }
}

void ui_test_key(ok_key_t k)
{
    refused = NULL;
    if (k == K_BACK) {
        hwtest_stop();
        all_run = false;
        if (offer >= 0)
            offer = -1;
        else
            ui_back();
    } else if (k == K_UP || k == K_DOWN) {
        offer = -1;
        ui_list_move(&ui_test_list, k);
    } else if (k == K_RIGHT && offer >= 0) {
        offer_next();
    } else if (k == K_OK) {
        run_row(pos.focus);
    }
}

/* ---- tests with a person: what they share ---- */

static void leave(void)
{
    hwtest_stop();
    ui_go("test");
}

static void answer(hwtest_t t, bool ok, const char *why)
{
    hwtest_answer(t, ok ? R_OK : R_FAILED, ok ? NULL : why, 0);
    leave();
}

const char *ui_test(uint32_t t)
{
    static const char *const page[] = {"test_keys", "test_screen", "test_sound",
                                       "test_card", "test_card",   "test_card"};

    if (t < T_AUTO || t >= T_COUNT)
        return T("unknown test");
    if (t >= T_CARD_BACK)
        card_test = t;
    ui_open(page[t - T_AUTO]);
    return t >= T_CARD_BACK ? hwtest_start((hwtest_t)t) : NULL;
}

uint32_t ui_test_brightness(uint32_t set)
{
    if (strcmp(ui_page(), "test_screen") != 0 || scr.step != C_RAMP)
        return set;
    return 10 + (plat_millis() - scr.since) / RAMP_MS % 10 * 10;
}

void ui_test_init(void)
{
    pos = (ui_list_pos_t){0, 0};
    offer = -1;
    all_run = false;
    refused = NULL;
    card_test = T_CARD_BACK;
}

void ui_test_opened(const char *from, const char *id)
{
    hwtest_stop(); /* a test only runs on its page */
    all_run = false;
    refused = NULL;
    if (!strcmp(id, "test")) {
        if (!strncmp(from, "test_", 5) && offer >= 0 && pos.focus == (uint32_t)offer + 1)
            offer_next();
    } else if (strncmp(id, "test_", 5) != 0) {
        offer = -1;
    } else if (!strcmp(id, "test_keys")) {
        memset(&keys, 0, sizeof keys);
    } else if (!strcmp(id, "test_screen")) {
        scr.step = C_RED;
    } else if (!strcmp(id, "test_sound")) {
        buzz.next = 0;
        buzz.at = plat_millis() + GAP_MS;
    }
}

static uint32_t seen_count(void)
{
    uint32_t n = 0;

    for (uint32_t i = 0; i < HWTEST_KEYS; i++)
        n += keys.seen >> i & 1;
    return n;
}

void ui_test_step(uint32_t now)
{
    const char *page = ui_page();

    if (!strcmp(page, "test")) {
        if (all_run && !hwtest_busy()) {
            all_run = false;
            offer = T_AUTO;
            pos.focus = (uint32_t)offer + 1;
        }
    } else if (!strcmp(page, "test_keys")) {
        if (keys.done) {
            if (now - keys.done_at >= SEEN_MS)
                leave();
        } else if (keys.holding && !input_held(K_BACK)) {
            keys.holding = false;
        } else if (keys.holding && (int32_t)(now - keys.back_at) >= (int32_t)HOLD_MS) {
            if (keys.seen != 1u << K_BACK) /* more than the way out was tried */
                hwtest_answer(T_KEYS, R_FAILED, NULL, seen_count());
            leave();
        }
    } else if (!strcmp(page, "test_sound") && buzz.next < SOUND_COUNT) {
        if (plat_tone_running()) {
            buzz.at = now + GAP_MS;
        } else if ((int32_t)(now - buzz.at) >= 0) {
            sound_force((sound_t)buzz.next++);
            buzz.at = now + GAP_MS;
        }
    }
}

/* ---- keys ---- */

#define KEY_W 76
#define KEY_H 34
#define KEY_Y 66

static const struct {
    uint8_t key, col, row;
    const char *name;
} keypad[HWTEST_KEYS] = {
    {K_READ, 0, 0, "READ"},     {K_SIMULATE, 1, 0, "SIMULATE"}, {K_WRITE, 2, 0, "WRITE"},
    {K_DETECT, 0, 1, "DETECT"}, {K_OTHER, 1, 1, "OTHER"},       {K_EDIT, 2, 1, "EDIT"},
    {K_UP, 1, 2, "UP"},         {K_LEFT, 0, 3, "LEFT"},         {K_OK, 1, 3, "OK"},
    {K_RIGHT, 2, 3, "RIGHT"},   {K_BACK, 0, 4, "BACK"},         {K_DOWN, 1, 4, "DOWN"},
    {K_C, 2, 4, "C"},
};

static lv_obj_t *count_label, *key_label[HWTEST_KEYS];
static uint32_t lit_keys;

static void key_colours(uint32_t i, bool on)
{
    lv_obj_set_style_bg_color(key_label[i], lv_color_hex(on ? BRASS : TILE), 0);
    lv_obj_set_style_text_color(key_label[i], lv_color_hex(on ? GROUND : TEXT), 0);
}

static void keytest_build(lv_obj_t *box)
{
    lv_obj_t *t = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, 110, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(t, "Key test");
    count_label = ui_label(box, &font_16, TEXT, 120, HEADER + 10, 112, LV_TEXT_ALIGN_RIGHT);
    for (uint32_t i = 0; i < HWTEST_KEYS; i++) {
        lv_obj_t *l = ui_label(box, &font_14, TEXT, 3 + (KEY_W + 3) * keypad[i].col,
                               KEY_Y + (KEY_H + 6) * keypad[i].row, KEY_W, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_height(l, KEY_H);
        lv_obj_set_style_pad_top(l, 9, 0);
        lv_obj_set_style_radius(l, 6, 0);
        lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
        lv_label_set_text_static(l, keypad[i].name);
        key_label[i] = l;
        key_colours(i, false);
    }
    lit_keys = 0;
    t = ui_label(box, &font_14, BRASS, MARGIN, 278, WIDE, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text_static(t, "Red button: not included\nHold BACK 2 s to leave");
}

static void keytest_refresh(const page_t *p)
{
    char s[24];

    (void)p;
    if (keys.done)
        ok_snprintf(s, sizeof s, T("All keys seen"));
    else
        ok_snprintf(s, sizeof s, "%u of %u", (unsigned)seen_count(), HWTEST_KEYS);
    ui_set_text(count_label, s);
    for (uint32_t i = 0; i < HWTEST_KEYS; i++) {
        bool on = keys.seen >> keypad[i].key & 1;
        if (on != (bool)(lit_keys >> i & 1)) {
            key_colours(i, on);
            lit_keys ^= 1u << i;
        }
    }
}

static void keytest_texts(ui_print_t print)
{
    ui_say(print, "  ", T("Key test"));
    ui_say(print, "  ", lv_label_get_text(count_label));
    for (uint32_t i = 0; i < HWTEST_KEYS; i++)
        ui_say(print, lit_keys >> i & 1 ? "* " : "  ", keypad[i].name);
    ui_say(print, "  ", T("Red button: not included\nHold BACK 2 s to leave"));
}

const ui_kind_t ui_keytest_kind = {keytest_build, keytest_refresh, keytest_texts};

void ui_keytest_key(ok_key_t k)
{
    if ((uint32_t)k >= HWTEST_KEYS || keys.done)
        return;
    keys.seen |= 1u << k;
    if (k == K_BACK) {
        keys.holding = true;
        keys.back_at = plat_millis();
    }
    if (keys.seen == ALL_KEYS) {
        hwtest_answer(T_KEYS, R_OK, NULL, HWTEST_KEYS);
        keys.done = true;
        keys.done_at = plat_millis();
    }
}

/* ---- screen ---- */

static const struct {
    const char *name;
    uint32_t colour, ink;
} steps[C_ASK] = {
    {"Red", 0xFF0000, 0xFFFFFF},   {"Green", 0x00FF00, 0x000000}, {"Blue", 0x0000FF, 0xFFFFFF},
    {"White", 0xFFFFFF, 0x000000}, {"Black", 0x000000, 0xFFFFFF}, {"Grey scale", 0x000000, 0x000000},
    {"Brightness", 0xFFFFFF, 0x000000},
};

static lv_obj_t *screen_box, *screen_title, *screen_text, *screen_hint;
static uint32_t shown;

static void draw_grey(lv_event_t *e)
{
    lv_draw_rect_dsc_t d;

    if (scr.step != C_GREY)
        return;
    lv_draw_rect_dsc_init(&d);
    for (int32_t i = 0; i < 16; i++) {
        lv_area_t a = {0, 20 * i, (int32_t)UI_WIDTH - 1, 20 * i + 19};
        d.bg_color = lv_color_hex(0x111111u * (uint32_t)i);
        lv_draw_rect(lv_event_get_layer(e), &d, &a);
    }
}

static void screen_build(lv_obj_t *box)
{
    screen_box = box;
    lv_obj_add_event_cb(box, draw_grey, LV_EVENT_DRAW_MAIN_END, NULL);
    screen_title = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    screen_text = ui_label(box, &font_16, TEXT, MARGIN, HEADER + 40, WIDE, LV_TEXT_ALIGN_LEFT);
    screen_hint = ui_label(box, &font_14, TEXT, MARGIN, 296, WIDE, LV_TEXT_ALIGN_CENTER);
    shown = ~0u;
}

static void screen_refresh(const page_t *p)
{
    char s[32] = "OK next";
    bool ask = scr.step == C_ASK;

    (void)p;
    if (scr.step == C_RAMP)
        ok_snprintf(s, sizeof s, T("%u %%    OK next"), (unsigned)ui_test_brightness(100));
    if (shown != scr.step) {
        shown = scr.step;
        lv_obj_set_style_bg_opa(screen_box, ask ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
        if (!ask)
            lv_obj_set_style_bg_color(screen_box, lv_color_hex(steps[scr.step].colour), 0);
        lv_obj_set_style_text_color(screen_hint, lv_color_hex(ask ? BRASS : steps[scr.step].ink), 0);
        ui_set_text(screen_title, ask ? T("Screen test") : "");
        ui_set_text(screen_text, ask ? T("Was everything right?") : "");
        lv_obj_invalidate(screen_box);
    }
    ui_set_text(screen_hint, ask ? T("OK yes    LEFT no    BACK") : s);
}

static void screen_texts(ui_print_t print)
{
    if (scr.step != C_ASK)
        ui_say(print, "  ", steps[scr.step].name);
    ui_say(print, "  ", lv_label_get_text(screen_title));
    ui_say(print, "  ", lv_label_get_text(screen_text));
    ui_say(print, "  ", lv_label_get_text(screen_hint));
}

const ui_kind_t ui_screentest_kind = {screen_build, screen_refresh, screen_texts};

void ui_screentest_key(ok_key_t k)
{
    if (k == K_BACK) {
        leave();
    } else if (scr.step == C_ASK) {
        if (k == K_OK || k == K_LEFT)
            answer(T_SCREEN, k == K_OK, "not right");
    } else if (k == K_OK) {
        scr.step++;
        scr.since = plat_millis();
    }
}

/* ---- buzzer ---- */

static bool heard_all(void)
{
    return buzz.next >= SOUND_COUNT && !plat_tone_running();
}

void ui_soundtest_fill(view_t *v)
{
    ok_snprintf(v->title, sizeof v->title, T("Buzzer test"));
    if (heard_all()) {
        ok_snprintf(v->text, sizeof v->text, T("Did you hear all four\nsounds?"));
        ok_snprintf(v->hint, sizeof v->hint, T("OK yes    LEFT no\nUP again    BACK"));
    } else {
        if (buzz.next)
            ok_snprintf(v->text, sizeof v->text, T("Playing %u of %u: %s"), (unsigned)buzz.next, SOUND_COUNT,
                     sound_name((sound_t)(buzz.next - 1)));
        else
            ok_snprintf(v->text, sizeof v->text, T("Playing..."));
        ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    }
}

void ui_soundtest_key(ok_key_t k)
{
    if (k == K_BACK) {
        leave();
    } else if (!heard_all()) {
        return;
    } else if (k == K_UP) {
        buzz.next = 0;
        buzz.at = plat_millis() + GAP_MS;
    } else if (k == K_OK || k == K_LEFT) {
        answer(T_SOUND, k == K_OK, "not heard");
    }
}

/* ---- cards and the tag ---- */

void ui_cardtest_fill(view_t *v)
{
    hwtest_t t = (hwtest_t)card_test;
    bool tag = t == T_TAG;
    char values[32];

    ok_snprintf(v->title, sizeof v->title, "%s", hwtest_label(t));
    if (hwtest_running() == (int)t) {
        uint32_t done, of;
        hwtest_progress(&done, &of);
        ok_snprintf(v->text, sizeof v->text, "%s\n\n%u of %u", tag ? T("Reading...") : T("Detecting..."), (unsigned)done,
                 (unsigned)of);
        v->percent = (int)(done * 100 / of);
        ok_snprintf(v->hint, sizeof v->hint, T("BACK cancel"));
        return;
    }
    ok_snprintf(v->hint, sizeof v->hint, T("READ start    BACK"));
    size_t n = (size_t)ok_snprintf(v->text, sizeof v->text, T("Hold %s to the\n%s and press READ."),
                                tag ? T("an EM4100 tag") : T("a Mifare card"), t == T_CARD_FRONT ? T("front") : T("back"));
    hwtest_values(t, values, sizeof values);
    const char *why = hwtest_why(t);
    switch (hwtest_result(t)) {
    case R_OK:
        ok_snprintf(v->text + n, sizeof v->text - n, T("\n\nAnswered %s.\nOK"), values);
        break;
    case R_FAILED:
        ok_snprintf(v->text + n, sizeof v->text - n, T("\n\nFailed: %s"), why ? why : values);
        break;
    case R_MISSING:
        ok_snprintf(v->text + n, sizeof v->text - n, T("\n\nNot found: %s"), why);
        break;
    default:
        break;
    }
}

void ui_cardtest_key(ok_key_t k)
{
    if (k == K_BACK)
        leave();
    else if (k == K_READ && !hwtest_busy())
        hwtest_start((hwtest_t)card_test);
}

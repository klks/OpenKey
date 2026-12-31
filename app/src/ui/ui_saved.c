/* SPDX-License-Identifier: MIT */
/* Saved cards: the list, a card's name and deleting it (docs/SAVE.md). */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "keymem.h"
#include "reading.h"
#include "text.h"
#include "ui_int.h"

#define DONE_MS   1500u /* "Saved." is read this long */
#define RESCAN_MS 1000u /* the PC has been quiet */
#define SHOWN     40u   /* of a name in a row or a title */
#define NAME_Y    86
#define CURSOR_H  3

static const char charset[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_()abcdefghijklmnopqrstuvwxyz";

static ui_list_pos_t pos;
static char focus_file[CARDS_FILE_MAX + 1]; /* of the list */
static char target[CARDS_FILE_MAX + 1];     /* to rename or delete */
static const char *refused;                 /* why the last action did not start */
static uint32_t now_ms;

/* card_name */
static struct {
    bool rename, replace, prepared, filled, sent, done;
    const char *from; /* NULL: the menu or the settings */
    uint32_t done_at, cursor;
    char text[CARDS_NAME_MAX + 1];
} name;

static const char *delete_from;
static bool deleting;

/* a file name as shown: without its extension, ASCII only */
void ui_stem(const char *file, char *out, size_t size)
{
    const char *dot = strrchr(file, '.');
    size_t n = dot ? (size_t)(dot - file) : strlen(file), o = 0;

    for (size_t i = 0; i < n && o + 1 < size; i++) {
        uint8_t c = (uint8_t)file[i];
        out[o++] = c >= 0x20 && c < 0x7F ? (char)c : '?';
    }
    out[o] = 0;
}

/* "Not saved: the PC is using the drive." */
static void failed(view_t *v, const char *what, const char *why)
{
    ok_snprintf(v->text, sizeof v->text, "%s:\n%s.", what, why);
}

void ui_saved_init(void)
{
    pos = (ui_list_pos_t){0, 0};
    focus_file[0] = target[0] = 0;
    memset(&name, 0, sizeof name);
    deleting = false;
    refused = NULL;
    delete_from = NULL;
}

/* ---- the list ---- */

static struct {
    uint32_t row, stamp;
    char text[SHOWN];
} cache[UI_LIST_ROWS];

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    uint32_t c = i % UI_LIST_ROWS;

    if (cache[c].row != i || cache[c].stamp != cards_stamp() || !cache[c].text[0]) {
        char file[CARDS_FILE_MAX + 1];
        cache[c].row = i;
        cache[c].stamp = cards_stamp();
        cache[c].text[0] = 0;
        if (cards_name(i, file, sizeof file))
            ui_stem(file, cache[c].text, sizeof cache[c].text);
    }
    ok_snprintf(text, text_size, "%s", cache[c].text);
    ok_snprintf(value, value_size, "%s", cardfile_kind_name(cards_kind(i)));
}

static const char *note(void)
{
    if (!app_layout())
        return T("No drive yet.");
    if (cards_listed())
        return T("No saved cards.");
    if (cards_scanning())
        return T("Looking...");
    return cards_list_error() ? T("Drive not readable.") : T("The PC is using the drive.");
}

static const char *title(void)
{
    return cards_more() ? T("First 500 cards") : T("Saved cards");
}

const ui_list_t ui_saved_list = {.count = cards_count, .row = row, .pos = &pos, .value_w = 72,
                                 .note = note, .title = title};

/* the file in focus, also kept to come back to */
static bool take_focus(void)
{
    return cards_name(pos.focus, focus_file, sizeof focus_file);
}

void ui_saved_rename(const char *file)
{
    ok_snprintf(target, sizeof target, "%s", file);
    name.rename = name.prepared = true;
    name.replace = false;
    ui_go("card_name");
}

void ui_saved_key(ok_key_t k)
{
    if (k == K_BACK) {
        ui_back();
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_saved_list, k);
    } else if (k == K_OK) {
        if (take_focus())
            ui_card_open(focus_file);
    } else if (k == K_EDIT && take_focus()) {
        ui_saved_rename(focus_file);
    }
}

/* ---- deleting ---- */

void ui_delete_fill(view_t *v)
{
    char s[SHOWN];

    ok_snprintf(v->title, sizeof v->title, T("Delete card"));
    ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    ui_stem(target, s, sizeof s);
    if (deleting && cards_busy()) {
        ok_snprintf(v->text, sizeof v->text, "%s", cards_waiting() ? T("Waiting for the PC.") : T("Deleting..."));
        if (!cards_waiting())
            v->hint[0] = 0;
    } else if (refused) {
        failed(v, T("Not deleted"), refused);
    } else if (deleting && cards_error()) {
        failed(v, T("Not deleted"), cards_error());
    } else if (target[0]) {
        ok_snprintf(v->text, sizeof v->text, T("Delete\n%s?"), s);
        ok_snprintf(v->hint, sizeof v->hint, T("OK delete    BACK keep"));
    } else {
        ok_snprintf(v->text, sizeof v->text, T("No saved card open."));
    }
}

void ui_delete_key(ok_key_t k)
{
    if (k == K_BACK) {
        if (cards_writing())
            return;
        cards_cancel();
        if (delete_from)
            ui_go(delete_from);
        else
            ui_back();
    } else if (k == K_OK && target[0] && !deleting && ui_may_confirm(ASK_WAIT_MS)) {
        refused = cards_delete(target);
        deleting = !refused;
    }
}

/* ---- the name ---- */

void ui_saved_save(void)
{
    name.rename = name.replace = false;
    name.prepared = true;
    ui_go("card_name");
}

void ui_saved_replace(void)
{
    name.rename = false;
    name.replace = name.prepared = true;
    ui_go("card_name");
}

static void set_name(const char *s)
{
    cards_clean_name(s, name.text);
    name.cursor = (uint32_t)strlen(name.text);
    name.filled = true;
}

static void name_opened(const char *from)
{
    if (!name.prepared)
        name.rename = name.replace = false;
    name.prepared = name.filled = name.sent = name.done = false;
    name.from = !strcmp(from, "card_menu") || !strcmp(from, "card") ? "card"
                : !strcmp(from, "saved")                                     ? "saved"
                                                                             : NULL;
    name.text[0] = 0;
    name.cursor = 0;
    if (name.rename) {
        char s[CARDS_FILE_MAX + 1];
        ui_stem(target, s, sizeof s);
        set_name(s);
    } else if (name.replace) { /* nothing to ask */
        refused = cards_replace();
        name.sent = true;
    } else {
        refused = cards_suggest();
    }
}

static void leave_name(void)
{
    if (name.from)
        ui_go(name.from);
    else
        ui_back();
}

/* the change that was asked for is running, or done, or failed */
static bool sent(void)
{
    return name.sent && !refused;
}

static void accept(void)
{
    char s[CARDS_NAME_MAX + 1], was[CARDS_FILE_MAX + 1];

    ok_snprintf(s, sizeof s, "%s", name.text);
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = 0;
    char *first = s + strspn(s, " ");
    if (!*first)
        return;
    if (name.rename) {
        ui_stem(target, was, sizeof was);
        if (!strcmp(was, first)) {
            leave_name();
            return;
        }
        refused = cards_rename(target, first);
    } else {
        refused = cards_save(first);
    }
    name.sent = true;
}

static void change(int by)
{
    uint32_t len = (uint32_t)strlen(name.text), n = sizeof charset - 1;

    if (name.cursor == len) {
        if (len >= CARDS_NAME_MAX)
            return;
        name.text[len] = ' ';
        name.text[len + 1] = 0;
    }
    const char *at = strchr(charset, name.text[name.cursor]);
    uint32_t i = at ? (uint32_t)(at - charset) : 0;
    name.text[name.cursor] = charset[(i + n + (uint32_t)by) % n];
}

static void edit(ok_key_t k)
{
    uint32_t len = (uint32_t)strlen(name.text);

    if (k == K_UP) {
        change(1);
    } else if (k == K_DOWN) {
        change(-1);
    } else if (k == K_LEFT && name.cursor) {
        name.cursor--;
    } else if (k == K_RIGHT) {
        if (name.cursor == len && len < CARDS_NAME_MAX) { /* at the end: a new one */
            name.text[len] = ' ';
            name.text[++len] = 0;
        }
        if (name.cursor < len)
            name.cursor++;
    } else if (k == K_EDIT && name.cursor) {
        memmove(name.text + name.cursor - 1, name.text + name.cursor, len - name.cursor + 1);
        name.cursor--;
    } else if (k == K_OK) {
        accept();
    }
}

void ui_name_key(ok_key_t k)
{
    if (name.done) {
        if (k == K_OK || k == K_BACK)
            leave_name();
    } else if (sent() && cards_busy()) {
        if (k == K_BACK && !cards_writing()) {
            cards_cancel();
            leave_name();
        }
    } else if (k == K_BACK) {
        cards_cancel();
        leave_name();
    } else if (name.sent) { /* it did not work: back to the name */
        if (k == K_OK && name.replace) {
            leave_name();
        } else if (k == K_OK) {
            name.sent = false;
            refused = NULL;
        }
    } else if (name.filled) {
        edit(k);
    }
}

/* ---- every round ---- */

void ui_saved_opened(const char *from, const char *id)
{
    refused = NULL;
    input_repeat(!strcmp(id, "card_name") || !strcmp(id, "edit_value"));
    if (!strcmp(id, "saved")) {
        cards_scan(focus_file);
    } else if (!strcmp(id, "card_name")) {
        name_opened(from);
    } else if (!strcmp(id, "card_delete")) {
        const char *file = cards_file();
        ok_snprintf(target, sizeof target, "%s", file ? file : "");
        delete_from = !strcmp(from, "card_menu") || !strcmp(from, "card") ? "card" : NULL;
        deleting = false;
    }
}

void ui_saved_step(uint32_t now)
{
    const char *page = ui_page();

    now_ms = now;
    if (!strcmp(page, "saved")) {
        int32_t found = cards_found();
        if (found >= 0)
            pos.focus = (uint32_t)found;
        if (!cards_listed() && !cards_scanning() && !cards_busy() && !cards_list_error() &&
            !keymem_writing() && app_pc_quiet(RESCAN_MS))
            cards_scan(focus_file);
    } else if (!strcmp(page, "card_name")) {
        if (!name.rename && !name.replace && !name.filled && !refused && !cards_busy())
            set_name(cards_result());
        if (sent() && !name.done && !cards_busy() && !cards_error()) {
            name.done = true;
            name.done_at = now;
            if (name.rename)
                ok_snprintf(focus_file, sizeof focus_file, "%s", cards_result());
        } else if (name.done && now - name.done_at >= DONE_MS) {
            leave_name();
        }
    } else if (!strcmp(page, "card_delete") && deleting && !cards_busy() && !cards_error()) {
        deleting = false;
        ui_go(ui_card_from_saved() || !delete_from ? "saved" : delete_from);
    }
}

/* ---- the widgets of card_name ---- */

static lv_obj_t *title_label, *name_label, *cursor, *text_label, *hint_label;

static void build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 10, WIDE, LV_TEXT_ALIGN_LEFT);
    cursor = lv_obj_create(box);
    ui_bare(cursor);
    lv_obj_set_style_bg_color(cursor, lv_color_hex(BRASS), 0);
    lv_obj_set_style_bg_opa(cursor, LV_OPA_COVER, 0);
    name_label = ui_label(box, &font_16, TEXT, MARGIN, NAME_Y, WIDE, LV_TEXT_ALIGN_LEFT);
    text_label = ui_label(box, &font_16, TEXT, MARGIN, 156, WIDE, LV_TEXT_ALIGN_LEFT);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 296, WIDE, LV_TEXT_ALIGN_CENTER);
}

static void refresh(const page_t *p)
{
    char text[128] = "", hint[40] = "BACK", s[CARDS_FILE_MAX + 1];
    const char *why = refused ? refused : name.sent && !cards_busy() ? cards_error() : NULL;
    bool editing = false;

    (void)p;
    ui_set_text(title_label, name.rename ? T("Rename card") : T("Save card"));
    if (name.done) {
        ui_stem(cards_result(), s, sizeof s);
        ok_snprintf(text, sizeof text, "%s\n%s", name.rename ? T("Renamed.") : T("Saved."), s);
        ok_snprintf(hint, sizeof hint, "OK");
    } else if (why) {
        ok_snprintf(text, sizeof text, "%s:\n%s.", name.rename ? T("Not renamed") : T("Not saved"), why);
        if (name.sent)
            ok_snprintf(hint, sizeof hint, name.replace ? T("OK    BACK") : T("OK the name    BACK"));
    } else if (sent() && cards_busy()) {
        ok_snprintf(text, sizeof text, "%s", cards_waiting() ? T("Waiting for the PC.")
                 : name.rename ? T("Renaming...") : T("Saving..."));
        if (!cards_waiting())
            hint[0] = 0;
    } else if (name.filled) {
        editing = true;
        ok_snprintf(text, sizeof text, T("UP DOWN: letter\nLEFT RIGHT: move\nEDIT: delete"));
        ok_snprintf(hint, sizeof hint, T("OK %s    BACK cancel"), name.rename ? T("rename") : T("save"));
    } else {
        ok_snprintf(text, sizeof text, T("Looking..."));
    }
    ui_show(name_label, editing);
    ui_show(cursor, editing);
    ui_set_text(text_label, text);
    lv_obj_set_y(text_label, editing ? 156 : HEADER + 40);
    ui_set_text(hint_label, hint);
    if (!editing)
        return;
    ui_set_text(name_label, name.text);
    lv_obj_update_layout(name_label);

    lv_point_t at;
    char under = name.text[name.cursor];
    int32_t w = lv_font_get_glyph_width(&font_16, under ? (uint32_t)under : ' ', 0);
    lv_label_get_letter_pos(name_label, name.cursor, &at);
    lv_obj_set_size(cursor, w < 8 ? 8 : w, CURSOR_H);
    lv_obj_set_pos(cursor, MARGIN + at.x, NAME_Y + at.y + lv_font_get_line_height(&font_16));
}

static void texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(title_label));
    if (!lv_obj_is_hidden(name_label)) {
        char line[CARDS_NAME_MAX + 4];
        const char *s = lv_label_get_text(name_label);
        char under = s[name.cursor];
        ok_snprintf(line, sizeof line, "%.*s[%c]%s", (int)name.cursor, s, under ? under : ' ',
                 under ? s + name.cursor + 1 : "");
        ui_say(print, "* ", line);
    }
    ui_say(print, "  ", lv_label_get_text(text_label));
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_name_kind = {build, refresh, texts};

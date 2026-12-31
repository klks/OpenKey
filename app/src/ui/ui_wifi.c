/* SPDX-License-Identifier: MIT */
/* The WiFi pages (docs/WIFI.md): the module, the networks, the password, the joined network. */
#include <stdio.h>
#include <string.h>

#include "ui_int.h"
#include "text.h"
#include "wifi.h"

#define SETS    3u
#define COLUMNS 10u
#define CELL_W  22
#define CELL_H  26
#define GRID_X  ((int32_t)UI_WIDTH / 2 - (int32_t)COLUMNS * CELL_W / 2)
#define GRID_Y  150

static const char *const sets[SETS] = {"abcdefghijklmnopqrstuvwxyz0123456789",
                                       "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
                                       " !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"};

static const char *refusal; /* why the last key did nothing */
static bool joining;        /* what wifi_info tells of */
static ui_list_pos_t pos;
static struct {
    uint32_t set, at;
    bool hidden;
    const char *why;
} entry;

static void printable(char *to, size_t size, const char *s)
{
    ok_snprintf(to, size, "%s", s);
    for (; *to; to++) {
        if ((unsigned char)*to < 0x20 || (unsigned char)*to >= 0x7F)
            *to = '?';
    }
}

void ui_wifi_opened(const char *from, const char *id)
{
    if (strncmp(id, "wifi", 4)) {
        wifi_hold(false);
        return;
    }
    wifi_hold(true);
    if (!strcmp(from, id))
        return;
    refusal = NULL;
    if (!wifi_take()) {
        refusal = T("busy");
    } else if (!strcmp(id, "wifi")) {
        joining = false;
        wifi_open(); /* refused while something runs: that goes on */
    } else if (!strcmp(id, "wifi_scan")) {
        if (strcmp(from, "wifi_join") || !wifi_data()->scanned) {
            pos = (ui_list_pos_t){0, 0};
            refusal = wifi_scan();
        }
    } else if (!strcmp(id, "wifi_info")) {
        if (wifi_op() != WOP_JOIN) {
            joining = false;
            wifi_info();
        }
    } else {
        entry.set = entry.at = 0;
        entry.hidden = false;
        entry.why = strchr(wifi_data()->target, '"') ? T("This name holds a \" and\ncannot be sent.") : NULL;
    }
}

/* ---- the module ---- */

static void absent(view_t *v)
{
    ok_snprintf(v->text, sizeof v->text, T("No WiFi module.\n\nAn X100 has none unless\none was added: see\nUPGRADES.md, section 3."));
}

void ui_wifi_fill(view_t *v)
{
    const wifi_t *w = wifi_data();

    ok_snprintf(v->title, sizeof v->title, T("WiFi"));
    ok_snprintf(v->hint, sizeof v->hint, T("OK try again    BACK"));
    if (wifi_op() == WOP_OPEN) {
        ok_snprintf(v->text, sizeof v->text, T("Looking for the module..."));
        ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    } else if (wifi_module() == WIFI_ABSENT) {
        absent(v);
    } else if (wifi_error()) {
        ok_snprintf(v->text, sizeof v->text, T("Failed: %s."), wifi_error());
    } else if (!w || wifi_module() != WIFI_FOUND) {
        ok_snprintf(v->text, sizeof v->text, "%s", refusal ? refusal : T("Not asked yet."));
    } else {
        char name[WIFI_SSID_MAX + 1];
        printable(name, sizeof name, w->known && w->status == 3 ? w->ssid : "none");
        ok_snprintf(v->text, sizeof v->text, T("Module found.\nAT %s\nFirmware %s\n\nNetwork: %s"), w->at, w->firmware,
                 name);
        ok_snprintf(v->hint, sizeof v->hint, T("OK networks    RIGHT joined\nBACK"));
    }
}

void ui_wifi_key(ok_key_t k)
{
    bool found = wifi_module() == WIFI_FOUND && !wifi_error();

    if (k == K_BACK)
        ui_back();
    else if (k == K_OK && (found || wifi_op() == WOP_OPEN))
        ui_go("wifi_scan");
    else if (k == K_OK)
        wifi_open();
    else if (k == K_RIGHT && found)
        ui_go("wifi_info");
}

/* ---- the networks ---- */

static uint32_t count(void)
{
    const wifi_t *w = wifi_data();

    return w && w->scanned ? w->count : 0;
}

static void row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    const wifi_net_t *n = &wifi_data()->net[i];

    printable(text, text_size, n->ssid);
    if (n->rssi == -127)
        ok_snprintf(value, value_size, "%s?", n->open ? "" : T("lock "));
    else
        ok_snprintf(value, value_size, "%s%d", n->open ? "" : T("lock "), n->rssi);
}

static const char *note(void)
{
    static char s[80];

    if (wifi_op() == WOP_SCAN)
        return T("Looking for networks...");
    if (wifi_module() == WIFI_ABSENT)
        return T("No WiFi module.");
    if (wifi_error() || refusal) {
        ok_snprintf(s, sizeof s, T("Failed: %s.\nC tries again."), wifi_error() ? wifi_error() : refusal);
        return s;
    }
    return wifi_data() && wifi_data()->scanned ? T("No network found.") : T("C looks for networks.");
}

const ui_list_t ui_scan_list = {.count = count, .row = row, .pos = &pos, .value_w = 80,
                                .note = note};

void ui_scan_key(ok_key_t k)
{
    wifi_t *w = wifi_data();

    if (k == K_BACK) {
        ui_go("wifi");
    } else if (k == K_UP || k == K_DOWN) {
        ui_list_move(&ui_scan_list, k);
    } else if (k == K_C) {
        refusal = wifi_scan();
    } else if (k == K_OK && pos.focus < count()) {
        const wifi_net_t *n = &w->net[pos.focus];
        if (strcmp(w->target, n->ssid))
            memset(w->password, 0, sizeof w->password);
        ok_snprintf(w->target, sizeof w->target, "%s", n->ssid);
        if (!n->open) {
            ui_go("wifi_join");
            return;
        }
        const char *why = wifi_join(w->target, "");
        joining = true;
        ui_go("wifi_info");
        refusal = why;
    }
}

/* ---- the password ---- */

static lv_obj_t *title_label, *typed_label, *count_label, *grid, *hint_label;
static uint32_t drawn;

static void draw_grid(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const char *s = sets[entry.set];
    lv_draw_label_dsc_t text;
    lv_draw_rect_dsc_t mark;

    lv_draw_label_dsc_init(&text);
    text.font = &font_16;
    text.align = LV_TEXT_ALIGN_CENTER;
    text.text_local = 1;
    lv_draw_rect_dsc_init(&mark);
    mark.bg_color = lv_color_hex(BRASS);
    mark.radius = 4;
    for (uint32_t i = 0; s[i]; i++) {
        int32_t x = GRID_X + (int32_t)(i % COLUMNS) * CELL_W, y = GRID_Y + (int32_t)(i / COLUMNS) * CELL_H;
        lv_area_t cell = {x, y, x + CELL_W - 2, y + CELL_H - 2};
        lv_area_t at = {x, y + 3, x + CELL_W - 2, y + CELL_H - 2};
        char ch[3] = {s[i], 0, 0};

        if (s[i] == ' ')
            ok_snprintf(ch, sizeof ch, "sp");
        if (i == entry.at)
            lv_draw_rect(layer, &mark, &cell);
        text.color = lv_color_hex(i == entry.at ? GROUND : TEXT);
        text.text = ch;
        lv_draw_label(layer, &text, &at);
    }
}

static void build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 6, WIDE, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_height(title_label, lv_font_get_line_height(&font_16));
    typed_label = ui_label(box, &font_14, TEXT, MARGIN, HEADER + 30, WIDE, LV_TEXT_ALIGN_LEFT);
    count_label = ui_label(box, &font_14, TEXT, MARGIN, 130, WIDE, LV_TEXT_ALIGN_RIGHT);
    grid = lv_obj_create(box);
    ui_bare(grid);
    lv_obj_set_size(grid, UI_WIDTH, 4 * CELL_H);
    lv_obj_set_pos(grid, 0, GRID_Y);
    lv_obj_add_event_cb(grid, draw_grid, LV_EVENT_DRAW_MAIN, NULL);
    hint_label = ui_label(box, &font_14, BRASS, MARGIN, 264, WIDE, LV_TEXT_ALIGN_CENTER);
    drawn = UINT32_MAX;
}

static void join_refresh(const page_t *p)
{
    const wifi_t *w = wifi_data();
    bool open = w && w->target[0];
    char name[WIFI_SSID_MAX + 1] = "", title[48], typed[WIFI_PWD_MAX + 1] = "", n[80] = "";

    (void)p;
    if (open) {
        size_t len = strlen(w->password);
        printable(name, sizeof name, w->target);
        ok_snprintf(title, sizeof title, "%s", name);
        if (entry.hidden) {
            memset(typed, '*', len);
            typed[len] = 0;
        } else {
            ok_snprintf(typed, sizeof typed, "%s", w->password);
        }
        if (entry.why)
            ok_snprintf(n, sizeof n, "%s", entry.why);
        else
            ok_snprintf(n, sizeof n, "%u of %u", (unsigned)len, WIFI_PWD_MAX);
    } else {
        ok_snprintf(title, sizeof title, T("Password"));
        ok_snprintf(typed, sizeof typed, T("Choose a network on the list first."));
    }
    ui_set_text(title_label, title);
    ui_set_text(typed_label, typed);
    ui_set_text(count_label, n);
    lv_obj_set_y(count_label, entry.why && open ? 116 : 130); /* two lines end at the grid */
    ui_set_text(hint_label, open ? T("OK type    C delete\nOTHER abc/ABC/#    EDIT show\nWRITE join    BACK") : T("BACK"));
    ui_show(grid, open);
    if (drawn != entry.set * 64 + entry.at) {
        drawn = entry.set * 64 + entry.at;
        lv_obj_invalidate(grid);
    }
}

static void join_texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(title_label));
    ui_say(print, "  ", lv_label_get_text(typed_label));
    ui_say(print, "  ", lv_label_get_text(count_label));
    if (!lv_obj_is_hidden(grid)) {
        char line[48];
        char c = sets[entry.set][entry.at];
        if (c == ' ')
            ok_snprintf(line, sizeof line, T("[space]"));
        else
            ok_snprintf(line, sizeof line, "[%c]", c);
        ui_say(print, "* ", line);
        ok_snprintf(line, sizeof line, T("keys %s"), sets[entry.set]);
        ui_say(print, "  ", line);
    }
    ui_say(print, "  ", lv_label_get_text(hint_label));
}

const ui_kind_t ui_join_kind = {build, join_refresh, join_texts};

void ui_join_key(ok_key_t k)
{
    wifi_t *w = wifi_data();

    if (k == K_BACK) {
        ui_go("wifi_scan");
        return;
    }
    if (!w || !w->target[0])
        return;
    uint32_t n = (uint32_t)strlen(sets[entry.set]), len = (uint32_t)strlen(w->password);
    if (k == K_LEFT) {
        entry.at = (entry.at + n - 1) % n;
    } else if (k == K_RIGHT) {
        entry.at = (entry.at + 1) % n;
    } else if (k == K_UP) { /* within the column, around */
        if (entry.at >= COLUMNS)
            entry.at -= COLUMNS;
        else
            while (entry.at + COLUMNS < n)
                entry.at += COLUMNS;
    } else if (k == K_DOWN) {
        entry.at = entry.at + COLUMNS < n ? entry.at + COLUMNS : entry.at % COLUMNS;
    } else if (k == K_OTHER) {
        entry.set = (entry.set + 1) % SETS;
        n = (uint32_t)strlen(sets[entry.set]);
        if (entry.at >= n)
            entry.at = n - 1;
    } else if (k == K_EDIT) {
        entry.hidden = !entry.hidden;
    } else if (k == K_OK && len < WIFI_PWD_MAX) {
        w->password[len] = sets[entry.set][entry.at];
        w->password[len + 1] = 0;
        entry.why = NULL;
    } else if (k == K_C && len) {
        w->password[len - 1] = 0;
        entry.why = NULL;
    } else if (k == K_WRITE) {
        if (!len) {
            entry.why = T("Type the password first.");
            return;
        }
        const char *why = wifi_join(w->target, w->password);
        if (why) {
            static char s[64];
            ok_snprintf(s, sizeof s, T("Not sent:\n%s."), why);
            entry.why = s;
            return;
        }
        joining = true;
        ui_go("wifi_info");
    }
}

/* ---- the joined network ---- */

void ui_net_fill(view_t *v)
{
    const wifi_t *w = wifi_data();
    wifi_op_t op = wifi_op();
    const char *why = wifi_error() ? wifi_error() : refusal;
    char name[WIFI_SSID_MAX + 1] = "";

    if (op == WOP_JOIN)
        joining = true;
    else if (op == WOP_LEAVE || op == WOP_AUTO)
        joining = false;
    ok_snprintf(v->title, sizeof v->title, T("Network"));
    ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
    if (op == WOP_JOIN && w) {
        printable(name, sizeof name, w->target);
        ok_snprintf(v->text, sizeof v->text, T("Joining\n%s\n\nThis can take a minute."), name);
    } else if (op != WOP_NONE && op != WOP_OFF) {
        ok_snprintf(v->text, sizeof v->text, T("Asking the module..."));
    } else if (wifi_module() == WIFI_ABSENT) {
        absent(v);
    } else if (why) {
        ok_snprintf(v->text, sizeof v->text, "%s: %s.", joining ? T("Not joined") : T("Failed"), why);
        ok_snprintf(v->hint, sizeof v->hint, T("OK try again    BACK"));
    } else if (!w || !w->known) {
        ok_snprintf(v->text, sizeof v->text, T("Not asked yet."));
        ok_snprintf(v->hint, sizeof v->hint, T("OK ask    BACK"));
    } else {
        const char *start = w->autojoin < 0 ? "?" : w->autojoin ? T("yes") : "no";
        if (w->status == 3) {
            printable(name, sizeof name, w->ssid);
            ok_snprintf(v->text, sizeof v->text, T("%s\n\nAddress: %s\nChannel: %u\n%s\nSignal: %d dBm\n\nJoin at start: %s"),
                     name, w->ip, w->channel, w->security, w->rssi, start);
            ok_snprintf(v->hint, sizeof v->hint, T("OK %s    C leave\nBACK"), w->autojoin == 1 ? T("forget") : T("join at start"));
        } else {
            ok_snprintf(v->text, sizeof v->text, T("%s.\n\nJoin at start: %s"),
                     w->status == 0 ? T("Not joined") : wifi_status_text(w->status), start);
            if (w->autojoin == 1)
                ok_snprintf(v->hint, sizeof v->hint, T("OK forget    BACK"));
        }
    }
}

void ui_net_key(ok_key_t k)
{
    wifi_t *w = wifi_data();

    if (k == K_BACK) {
        ui_go("wifi");
        return;
    }
    if (wifi_busy() && wifi_op() != WOP_OFF)
        return;
    if (!w) {
        return;
    } else if (wifi_error() || refusal || !w->known) {
        if (k != K_OK)
            return;
        refusal = NULL;
        if (!joining)
            wifi_info();
        else if (w->password[0])
            ui_go("wifi_join");
        else
            refusal = wifi_join(w->target, "");
    } else if (k == K_OK && w->autojoin == 1) {
        wifi_auto(false);
    } else if (k == K_OK && w->status == 3) {
        wifi_auto(true);
    } else if (k == K_C && w->status == 3) {
        wifi_leave();
    }
}

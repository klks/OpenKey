/* SPDX-License-Identifier: MIT */
#include "ui_int.h"

#include "text.h"

#define LIST_TOP  58
#define ROW_H     30
#define PITCH     32
#define TALL      (PITCH * (int32_t)UI_LIST_ROWS - (PITCH - ROW_H))
#define MARK_W    3
#define MARK_ROOM 7 /* the rows are this much narrower beside the mark */
#define THUMB_MIN 12
#define VALUE_W   150

static lv_obj_t *title_label, *guide_label, *note_label, *track, *thumb;
static lv_obj_t *row_box[UI_LIST_ROWS], *text_label[UI_LIST_ROWS], *value_label[UI_LIST_ROWS];
static uint32_t lit;

static lv_obj_t *block(lv_obj_t *parent, uint32_t colour)
{
    lv_obj_t *o = lv_obj_create(parent);

    ui_bare(o);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

/* one line, cut off at the end */
static lv_obj_t *line(lv_obj_t *parent, int32_t x, int32_t w, lv_text_align_t align)
{
    lv_obj_t *l = ui_label(parent, &font_16, TEXT, x, (ROW_H - 18) / 2, w, align);

    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_height(l, lv_font_get_line_height(&font_16));
    return l;
}

static void highlight(uint32_t i, bool on)
{
    lv_color_t c = lv_color_hex(on ? GROUND : TEXT);

    lv_obj_set_style_bg_color(row_box[i], lv_color_hex(on ? BRASS : TILE), 0);
    lv_obj_set_style_text_color(text_label[i], c, 0);
    lv_obj_set_style_text_color(value_label[i], c, 0);
}

/* the value takes its own width, up to most; the name ends before it. LVGL redraws only what changes */
static void widths(uint32_t i, int32_t w, const char *value, int32_t most)
{
    int32_t v = 0;

    for (const char *s = value; *s; s++) /* values are ASCII */
        v += lv_font_get_glyph_width(&font_16, (uint8_t)s[0], (uint8_t)s[1]);
    if (v > most)
        v = most;
    lv_obj_set_width(row_box[i], w);
    lv_obj_set_width(text_label[i], w - 20 - (v ? v + 6 : 0));
    lv_obj_set_width(value_label[i], v);
    lv_obj_set_x(value_label[i], w - 10 - v);
}

void ui_list_build(lv_obj_t *box)
{
    title_label = ui_label(box, &font_16, BRASS, MARGIN, HEADER + 8, WIDE, LV_TEXT_ALIGN_LEFT);
    guide_label = ui_label(box, &font_14, BRASS, MARGIN, HEADER, WIDE, LV_TEXT_ALIGN_LEFT);
    for (uint32_t i = 0; i < UI_LIST_ROWS; i++) {
        row_box[i] = block(box, TILE);
        lv_obj_set_size(row_box[i], WIDE, ROW_H);
        lv_obj_set_pos(row_box[i], MARGIN, LIST_TOP + PITCH * (int32_t)i);
        lv_obj_set_style_radius(row_box[i], 6, 0);
        text_label[i] = line(row_box[i], 10, WIDE - 20, LV_TEXT_ALIGN_LEFT);
        value_label[i] = line(row_box[i], WIDE - 10 - VALUE_W, VALUE_W, LV_TEXT_ALIGN_RIGHT);
    }
    note_label = ui_label(box, &font_16, TEXT, MARGIN, LIST_TOP + 8, WIDE, LV_TEXT_ALIGN_LEFT);
    track = block(box, TILE);
    lv_obj_set_size(track, MARK_W, TALL);
    lv_obj_set_pos(track, (int32_t)UI_WIDTH - MARGIN - MARK_W, LIST_TOP);
    thumb = block(box, BRASS);
    lit = UI_LIST_ROWS;
}

/* the focus stays on a row and in view, also when the list got shorter */
static void settle(ui_list_pos_t *p, uint32_t n)
{
    if (!n)
        return; /* a list that is being read again keeps its place */
    if (p->focus >= n)
        p->focus = n - 1;
    if (p->top > p->focus)
        p->top = p->focus;
    if (p->focus >= p->top + UI_LIST_ROWS)
        p->top = p->focus - UI_LIST_ROWS + 1;
    if (p->top + UI_LIST_ROWS > n)
        p->top = n > UI_LIST_ROWS ? n - UI_LIST_ROWS : 0;
}

void ui_list_show(const char *title, const ui_list_t *l)
{
    uint32_t n = l->count();
    ui_list_pos_t *p = l->pos;
    bool longer = n > UI_LIST_ROWS;

    settle(p, n);
    const char *guide = l->guide ? l->guide() : NULL;
    ui_set_text(title_label, l->title ? l->title() : title);
    ui_set_text(guide_label, guide ? guide : "");
    ui_show(title_label, !guide);
    ui_show(guide_label, guide != NULL);
    ui_set_text(note_label, !n && l->note ? l->note() : "");
    int32_t w = longer ? WIDE - MARK_ROOM : WIDE;
    for (uint32_t i = 0; i < UI_LIST_ROWS; i++) {
        bool used = p->top + i < n;

        ui_show(row_box[i], used);
        if (used) {
            char text[48] = "", value[24] = "";
            l->row(p->top + i, text, sizeof text, value, sizeof value);
            ui_set_text(text_label[i], text);
            ui_set_text(value_label[i], value);
            widths(i, w, value, l->value_w ? l->value_w : VALUE_W);
        }
    }
    uint32_t now_lit = n ? p->focus - p->top : UI_LIST_ROWS;
    if (now_lit != lit) { /* only the two rows that change are drawn again */
        if (lit < UI_LIST_ROWS)
            highlight(lit, false);
        if (now_lit < UI_LIST_ROWS)
            highlight(now_lit, true);
        lit = now_lit;
    }
    ui_show(track, longer);
    ui_show(thumb, longer);
    if (longer) {
        int32_t h = (int32_t)((uint32_t)TALL * UI_LIST_ROWS / n);
        if (h < THUMB_MIN)
            h = THUMB_MIN;
        int32_t y = LIST_TOP + (int32_t)((uint32_t)(TALL - h) * p->top / (n - UI_LIST_ROWS));
        lv_obj_set_size(thumb, MARK_W, h); /* LVGL redraws only on a change */
        lv_obj_set_pos(thumb, (int32_t)UI_WIDTH - MARGIN - MARK_W, y);
    }
}

void ui_list_move(const ui_list_t *l, ok_key_t k)
{
    uint32_t n = l->count();

    if (!n)
        return;
    if (k == K_UP)
        l->pos->focus = (l->pos->focus + n - 1) % n;
    else if (k == K_DOWN)
        l->pos->focus = (l->pos->focus + 1) % n;
    settle(l->pos, n);
}

void ui_list_texts(ui_print_t print)
{
    ui_say(print, "  ", lv_label_get_text(lv_obj_is_hidden(title_label) ? guide_label : title_label));
    ui_say(print, "  ", lv_label_get_text(note_label));
    for (uint32_t i = 0; i < UI_LIST_ROWS; i++) {
        if (lv_obj_is_hidden(row_box[i]))
            continue;
        const char *value = lv_label_get_text(value_label[i]);
        char s[80];
        ok_snprintf(s, sizeof s, "%s%s%s", lv_label_get_text(text_label[i]), *value ? ": " : "", value);
        ui_say(print, i == lit ? "* " : "  ", s);
    }
}

static void refresh(const page_t *p)
{
    ui_list_show(p->title, p->list);
}

const ui_kind_t ui_list_kind = {ui_list_build, refresh, ui_list_texts};

/* SPDX-License-Identifier: MIT */
/* The main menu: eight tiles, 2 x 4 (docs/DESIGN.md). */
#include <string.h>

#include "icons.h"
#include "ui_int.h"

#define TILES   8u
#define COLUMNS 2u
#define ROWS    (TILES / COLUMNS)
#define TILE_W  109
#define TILE_H  67
#define SHORT_H 59 /* with the line about missing fonts */
#define GAP     6
#define TOP     7 /* above the icon */

static const struct {
    const char *label, *page;
    const lv_image_dsc_t *icon;
    ok_key_t direct; /* K_COUNT: none */
} tiles[TILES] = {
    {"Read card", "card", &icon_read_card, K_COUNT},
    {"Clone card", "clone", &icon_clone_card, K_WRITE},
    {"Saved cards", "saved", &icon_saved_cards, K_EDIT},
    {"Simulate", "simulate", &icon_simulate, K_SIMULATE},
    {"Capture keys", "capture", &icon_capture_keys, K_COUNT},
    {"Frequency", "frequency", &icon_find_frequency, K_COUNT},
    {"Erase card", "erase", &icon_erase_card, K_COUNT},
    {"Settings", "settings", &icon_settings, K_OTHER},
};

static uint32_t focus, lit;
static lv_obj_t *tile[TILES], *icon[TILES], *label[TILES], *missing;

static void highlight(uint32_t i, bool on)
{
    lv_color_t ink = lv_color_hex(on ? GROUND : BRASS);

    lv_obj_set_style_bg_color(tile[i], lv_color_hex(on ? BRASS : TILE), 0);
    lv_obj_set_style_image_recolor(icon[i], ink, 0);
    lv_obj_set_style_text_color(label[i], lv_color_hex(on ? GROUND : TEXT), 0);
}

static void build(lv_obj_t *box)
{
    int32_t h = fonts_from_pack() ? TILE_H : SHORT_H;

    for (uint32_t i = 0; i < TILES; i++) {
        lv_obj_t *t = lv_obj_create(box);

        ui_bare(t);
        lv_obj_set_size(t, TILE_W, h);
        lv_obj_set_pos(t, MARGIN + (TILE_W + GAP) * (int32_t)(i % COLUMNS),
                       HEADER + (h + GAP) * (int32_t)(i / COLUMNS));
        lv_obj_set_style_radius(t, 6, 0);
        lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
        tile[i] = t;
        icon[i] = lv_image_create(t);
        lv_image_set_src(icon[i], tiles[i].icon);
        lv_obj_set_pos(icon[i], (TILE_W - ICON_SIZE) / 2, TOP);
        label[i] = ui_label(t, &font_14, TEXT, 4, TOP + ICON_SIZE + 4, TILE_W - 8,
                            LV_TEXT_ALIGN_CENTER);
        lv_label_set_text_static(label[i], tiles[i].label);
        highlight(i, false);
    }
    lit = TILES;
    missing = NULL;
    if (h != TILE_H) {
        missing = ui_label(box, &font_14, RED, MARGIN, HEADER + (h + GAP) * (int32_t)ROWS, WIDE, LV_TEXT_ALIGN_CENTER);
        lv_label_set_text_static(missing, "Fonts missing:\ncopy openkey.uf2 again");
    }
}

static void refresh(const page_t *p)
{
    (void)p;
    if (focus == lit)
        return;
    if (lit < TILES)
        highlight(lit, false);
    highlight(focus, true); /* only these two tiles are drawn again */
    lit = focus;
}

static void texts(ui_print_t print)
{
    for (uint32_t i = 0; i < TILES; i++)
        ui_say(print, i == lit ? "* " : "  ", lv_label_get_text(label[i]));
    if (missing)
        ui_say(print, "  ", lv_label_get_text(missing));
}

const ui_kind_t ui_menu_kind = {build, refresh, texts};

void ui_menu_init(void)
{
    focus = 0;
}

static void open_tile(uint32_t i)
{
    ui_go(tiles[i].page);
}

void ui_menu_key(ok_key_t k)
{
    uint32_t row = focus / COLUMNS, col = focus % COLUMNS;

    if (k == K_UP)
        row = (row + ROWS - 1) % ROWS;
    else if (k == K_DOWN)
        row = (row + 1) % ROWS;
    else if (k == K_LEFT)
        col = (col + COLUMNS - 1) % COLUMNS;
    else if (k == K_RIGHT)
        col = (col + 1) % COLUMNS;
    else if (k == K_OK) {
        open_tile(focus);
        return;
    } else if (k == K_READ) { /* the card page, and start at once */
        ui_read();
        return;
    } else if (k == K_DETECT) {
        ui_detect();
        return;
    } else {
        for (uint32_t i = 0; i < TILES; i++) {
            if (tiles[i].direct == k)
                open_tile(i);
        }
        return;
    }
    focus = row * COLUMNS + col;
}

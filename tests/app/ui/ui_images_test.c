/* SPDX-License-Identifier: MIT */
/* The icons and the logo from the asset pack: the pixels of icons.c in both colours and cut anywhere, the pack
 * missing, damaged, without them or with too few, a busy flash, the pack arriving. */
#include "ui_test.h"

#include <stddef.h>

#include "assets.h"
#include "crc32.h"

/* icons.c as LVGL would draw it from the app's flash */
#define icon_capture_keys   want_capture_keys
#define icon_clone_card     want_clone_card
#define icon_erase_card     want_erase_card
#define icon_find_frequency want_find_frequency
#define icon_read_card      want_read_card
#define icon_saved_cards    want_saved_cards
#define icon_settings       want_settings
#define icon_simulate       want_simulate
#define logo_about          want_logo
#include "icons.c"
#undef icon_capture_keys
#undef icon_clone_card
#undef icon_erase_card
#undef icon_find_frequency
#undef icon_read_card
#undef icon_saved_cards
#undef icon_settings
#undef icon_simulate
#undef logo_about

#define IMAGES 9
#define BRASS  0xEFB64A
#define GROUND 0x101418
#define TILE   0x212429

/* in the order of the section */
static const lv_image_dsc_t *const pack[IMAGES] = {
    &icon_capture_keys, &icon_clone_card, &icon_erase_card, &icon_find_frequency, &icon_read_card,
    &icon_saved_cards, &icon_settings, &icon_simulate, &logo_about};
static const lv_image_dsc_t *const want[IMAGES] = {
    &want_capture_keys, &want_clone_card, &want_erase_card, &want_find_frequency, &want_read_card,
    &want_saved_cards, &want_settings, &want_simulate, &want_logo};

static uint16_t before[UI_HEIGHT][UI_WIDTH];

static bool panel_is(const void *p)
{
    return !memcmp(fake_panel, p, sizeof fake_panel);
}

static void redraw(void)
{
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
}

/* ---- reads of the images section ---- */

static uint32_t sec_at, sec_len, reads, bytes, longest;
static bool past;
static long busy_after; /* the flash is busy from this read on, -1: never */

static void on_read(uint32_t off, uint32_t len)
{
    if (off + len <= sec_at || off >= OK_ASSETS_OFF + OK_ASSET_SLOT_SIZE)
        return;
    past |= off < sec_at || off + len > sec_at + sec_len;
    reads++;
    bytes += len;
    longest = len > longest ? len : longest;
    if (busy_after == (long)reads)
        fake_spi_busy_us = 0xFFFFFFFFu;
}

static void count(void)
{
    reads = bytes = longest = 0;
    past = false;
    busy_after = -1;
    fake_on_read = on_read;
}

/* ---- the image objects on screen ---- */

typedef struct {
    lv_obj_t *o[IMAGES];
    uint32_t n;
} found_t;

static lv_obj_tree_walk_res_t collect(lv_obj_t *o, void *p)
{
    found_t *f = p;

    if (lv_obj_check_type(o, &lv_image_class) && f->n < IMAGES)
        f->o[f->n++] = o;
    return LV_OBJ_TREE_WALK_NEXT;
}

static found_t on_screen(void)
{
    found_t f = {.n = 0};

    lv_obj_tree_walk(lv_screen_active(), collect, &f);
    return f;
}

static int which(lv_obj_t *o)
{
    for (int i = 0; i < IMAGES; i++) {
        if (lv_image_get_src(o) == pack[i] || lv_image_get_src(o) == want[i])
            return i;
    }
    CHECK(0, "an unknown image");
    return 0;
}

static void use(const lv_image_dsc_t *const *from)
{
    found_t f = on_screen();

    for (uint32_t i = 0; i < f.n; i++)
        lv_image_set_src(f.o[i], from[which(f.o[i])]);
}

/* rows of the image's place as in before / all of one colour */
static bool rows_as_before(const lv_obj_t *o, int32_t from, int32_t to)
{
    lv_area_t a;

    lv_obj_get_coords(o, &a);
    for (int32_t y = a.y1 + from; y < a.y1 + to; y++) {
        if (memcmp(&fake_panel[y][a.x1], &before[y][a.x1], 2 * (size_t)(a.x2 - a.x1 + 1)) != 0)
            return false;
    }
    return true;
}

static bool rows_empty(const lv_obj_t *o, int32_t from, int32_t to, uint32_t colour)
{
    uint16_t c = lv_color_to_u16(lv_color_hex(colour));
    lv_area_t a;

    lv_obj_get_coords(o, &a);
    for (int32_t y = a.y1 + from; y < a.y1 + to; y++) {
        for (int32_t x = a.x1; x <= a.x2; x++) {
            if (fake_panel[y][x] != c)
                return false;
        }
    }
    return true;
}

static bool right_size(lv_obj_t *o)
{
    const lv_image_dsc_t *i = want[which(o)];

    return lv_obj_get_width(o) == i->header.w && lv_obj_get_height(o) == i->header.h;
}

/* ---- the same picture ---- */

static void page_same(const char *what, uint32_t images)
{
    CHECK(on_screen().n == images, "%s: %u images", what, on_screen().n);
    redraw();
    memcpy(before, fake_panel, sizeof before);
    use(want);
    redraw();
    CHECK(panel_is(before), "%s: pixels differ from icons.c", what);
    use(pack);
}

static void same(void)
{
    unit(true, true, 3900);
    count();
    open_page("home");
    for (int i = 0; i < 8; i++) { /* so each icon in both colours */
        char s[16];
        snprintf(s, sizeof s, "tile %d", i);
        CHECK(focused_tile() == i, "at %s", s);
        page_same(s, 8);
        press("RIGHT");
        if (i % 2)
            press("DOWN");
    }
    open_page("about");
    page_same("about", 1);
    CHECK(reads && !past, "%u reads, inside the section: %d", reads, !past);
}

/* one image, brass or dark, in a window that cuts it at every edge; then parts of it drawn again */
static void cut(void)
{
    static uint16_t first[UI_HEIGHT][UI_WIDTH];
    uint32_t drawn = 0, empty = 0, parts = 0, rnd = 1;

    unit(true, true, 3900);
    count();
    lv_obj_t *all = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(all);
    lv_obj_set_size(all, UI_WIDTH, UI_HEIGHT);
    lv_obj_set_style_bg_opa(all, LV_OPA_COVER, 0);
    lv_obj_t *win = lv_obj_create(all);
    lv_obj_remove_style_all(win);
    lv_obj_set_pos(win, 61, 87);
    lv_obj_t *o = lv_image_create(win);

    for (int i = 0; i < IMAGES; i++) {
        int32_t w = want[i]->header.w, h = want[i]->header.h, ww = w * 2 / 3, wh = h * 2 / 3;
        const int32_t xs[] = {1 - w, -w / 2, -5, 0, ww / 3, ww / 2}, ys[] = {1 - h, -h / 2, -5, 0, wh / 3, wh / 2};
        for (int lit = 0; lit < 2; lit++) {
            lv_obj_set_style_bg_color(all, lv_color_hex(lit ? BRASS : TILE), 0);
            lv_obj_set_style_image_recolor(o, lv_color_hex(lit ? GROUND : BRASS), 0);
            lv_obj_set_size(win, ww, wh);
            for (int k = 0; k < 36; k++) {
                lv_obj_set_pos(o, xs[k % 6], ys[k / 6]);
                lv_image_set_src(o, pack[i]);
                redraw();
                memcpy(first, fake_panel, sizeof first);
                lv_image_set_src(o, want[i]);
                redraw();
                CHECK(panel_is(first), "image %d cut at %d,%d: pixels differ", i, xs[k % 6], ys[k / 6]);
                bool any = false;
                for (uint32_t p = 1; p < UI_HEIGHT * UI_WIDTH; p++)
                    any |= first[p / UI_WIDTH][p % UI_WIDTH] != first[0][0];
                *(any ? &drawn : &empty) += 1;
            }
            lv_obj_set_size(win, w, h);
            lv_obj_set_pos(o, 0, 0);
            for (int k = 0; k < 100; k++, parts++) {
                int32_t v[4];
                for (int j = 0; j < 4; j++) {
                    rnd = rnd * 1103515245u + 12345u;
                    v[j] = (int32_t)(rnd >> 16) % ((j & 1 ? h : w) + 20) - 10;
                }
                lv_area_t a = {61 + LV_MIN(v[0], v[2]), 87 + LV_MIN(v[1], v[3]), 61 + LV_MAX(v[0], v[2]),
                               87 + LV_MAX(v[1], v[3])};
                lv_image_set_src(o, pack[i]);
                lv_refr_now(NULL);
                memset(fake_panel, 0x5A, sizeof fake_panel);
                lv_obj_invalidate_area(all, &a);
                lv_refr_now(NULL);
                memcpy(first, fake_panel, sizeof first);
                lv_image_set_src(o, want[i]);
                lv_refr_now(NULL);
                memset(fake_panel, 0x5A, sizeof fake_panel);
                lv_obj_invalidate_area(all, &a);
                lv_refr_now(NULL);
                CHECK(panel_is(first), "image %d, part %d,%d..%d,%d: pixels differ", i, a.x1, a.y1, a.x2, a.y2);
            }
        }
    }
    CHECK(drawn > 400 && reads > drawn && !past, "%u of %u drawn, %u reads", drawn, drawn + empty, reads);
    lv_obj_delete(all);
    printf("  images: 9 as icons.c in two colours, %u cut and %u in part\n", drawn + empty, parts);
}

/* as many rows at once as the buffer takes */
static void numbers(void)
{
    uint32_t move, home;

    unit(true, true, 3900);
    open_page("home");
    lv_refr_now(NULL);
    count();
    press("DOWN");
    CHECK(reads == 4 && bytes == 2 * 1024 && longest == 512, "focus move: %u reads, %u bytes", reads, bytes);
    move = reads;
    count();
    run_ms(1000);
    CHECK(!reads, "at rest: %u reads", reads);
    redraw(); /* strips of 24 lines cut every icon once */
    CHECK(reads == 24 && bytes == 8 * 1024, "home: %u reads, %u bytes", reads, bytes);
    home = reads;
    open_page("about");
    count();
    redraw();
    CHECK(reads == 16 && bytes == LOGO_W * LOGO_H && longest == 4 * LOGO_W, "about: %u reads, %u bytes", reads, bytes);
    printf("  images: SPI reads: focus move %u, home %u, about %u\n", move, home, reads);
}

/* ---- the pack missing, damaged, without images or with too few ---- */

/* the pack with its images section under another number or shorter */
static void pack_with(uint32_t id, uint32_t len)
{
    ok_asset_header_t h;

    unit(true, true, 3900);
    memcpy(&h, spi + OK_ASSETS_OFF, sizeof h);
    for (uint32_t i = 0; i < h.count; i++) {
        if (h.section[i].id == OK_SECTION_IMAGES) {
            h.section[i].id = id;
            h.section[i].length = len;
        }
    }
    h.hcrc = ok_crc32(0, &h, offsetof(ok_asset_header_t, hcrc));
    memcpy(spi + OK_ASSETS_OFF, &h, sizeof h);
    power_on();
    sec_len = len;
    count();
}

/* on both pages the first n images of the section are there, the others left out in their room */
static void first_ones(int n, const char *what)
{
    static uint16_t with[2][UI_HEIGHT][UI_WIDTH];
    static bool have;

    if (!have) { /* the first call: a whole pack */
        for (int p = 0; p < 2; p++) {
            open_page(p ? "about" : "home");
            redraw();
            memcpy(with[p], fake_panel, sizeof with[p]);
        }
        have = true;
    }
    for (int p = 0; p < 2; p++) {
        open_page(p ? "about" : "home");
        redraw();
        memcpy(before, with[p], sizeof before);
        found_t f = on_screen();
        CHECK(f.n == (p ? 1u : 8u), "%s: %u images", what, f.n);
        for (uint32_t i = 0; i < f.n; i++) {
            int w = which(f.o[i]);
            int32_t h = want[w]->header.h;
            uint32_t under = p ? GROUND : i ? TILE : BRASS;
            CHECK(right_size(f.o[i]), "%s: size of image %d", what, w);
            CHECK(w < n ? rows_as_before(f.o[i], 0, h) : rows_empty(f.o[i], 0, h, under), "%s: image %d", what, w);
        }
    }
    CHECK(!past, "%s: read past the section", what);
    open_page("home");
    press("RIGHT");
    CHECK(focused_tile() == 1, "%s: the focus moves", what);
    press("OK");
    CHECK(page_is("card"), "%s: opens: %s", what, ui_page());
}

static void lacking(void)
{
    uint32_t whole = sec_len;

    pack_with(OK_SECTION_IMAGES, whole);
    first_ones(IMAGES, "whole");
    pack_with(9, whole);
    CHECK(assets_ok() && fonts_from_pack(), "the rest of the pack in use");
    first_ones(0, "no section");
    CHECK(!reads, "no section: %u reads", reads);
    pack_with(OK_SECTION_IMAGES, 0);
    first_ones(0, "empty");
    CHECK(!reads, "empty: %u reads", reads);
    pack_with(OK_SECTION_IMAGES, 4 * 1024 - 1);
    first_ones(3, "short by a byte in the fourth");
    pack_with(OK_SECTION_IMAGES, 4 * 1024);
    first_ones(4, "four");
    pack_with(OK_SECTION_IMAGES, whole - 1);
    first_ones(IMAGES - 1, "the logo short by a byte");
    sec_len = whole;

    for (int k = 0; k < 2; k++) { /* no pack; one with a wrong byte in an icon */
        unit(true, true, 3900);
        if (k)
            spi[sec_at + 1500] ^= 1;
        else
            memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
        power_on();
        count();
        CHECK(!assets_ok(), "no usable pack");
        open_page("home");
        redraw();
        found_t f = on_screen();
        CHECK(f.n == 8 && shows("Fonts missing:") && shows("Read card") && shows("Settings"), "home: %s", out);
        for (uint32_t i = 0; i < f.n; i++)
            CHECK(right_size(f.o[i]) && rows_empty(f.o[i], 0, ICON_SIZE, i ? TILE : BRASS), "icon %u", i);
        press("DOWN");
        CHECK(focused_tile() == 2 && rows_empty(f.o[2], 0, ICON_SIZE, BRASS), "the focus moves");
        open_page("about");
        redraw();
        f = on_screen();
        CHECK(f.n == 1 && right_size(f.o[0]) && rows_empty(f.o[0], 0, LOGO_H, GROUND), "logo");
        CHECK(!reads, "without a pack: %u reads", reads);
    }
}

/* ---- a busy flash ---- */

/* the flash busy from read n on: the rows before it are there, no others, and all once it is ready */
static void busy_at_each(const char *page, uint32_t nth, uint32_t under, uint32_t most)
{
    unit(true, true, 3900);
    open_page(page);
    redraw();
    memcpy(before, fake_panel, sizeof before);
    lv_obj_t *o = on_screen().o[nth];
    int32_t h = want[which(o)]->header.h;
    count();
    lv_obj_invalidate(o);
    lv_refr_now(NULL);
    uint32_t all = reads;
    CHECK(all == most, "%s: %u reads for one image", page, all);

    for (uint32_t n = 0; n < all; n++) {
        count();
        busy_after = (long)n;
        fake_spi_busy_us = n ? 0 : 0xFFFFFFFFu;
        fake_spi_waited_us = 0;
        lv_obj_invalidate(o);
        lv_refr_now(NULL);
        int32_t have = (int32_t)bytes / want[which(o)]->header.w;
        CHECK(reads == n && have < h && rows_as_before(o, 0, have) && rows_empty(o, have, h, under), "%s: busy at read %u: %u reads",
              page, n, reads);
        CHECK(fake_spi_waited_us <= 1000, "%s: waited %u us", page, fake_spi_waited_us);
        run_ms(500);
        CHECK(reads == n && page_is(page) && ok_answer(say("page")), "%s: still answers", page);
        fake_spi_busy_us = 0;
        busy_after = -1;
        run_ms(200);
        CHECK(panel_is(before), "%s: busy at read %u: not all back", page, n);
        count();
        run_ms(500);
        CHECK(!reads, "%s: drawn again and again: %u reads", page, reads);
    }
}

/* opened while the flash is busy; it answers once the page is there */
static void busy_open(const char *page)
{
    unit(true, true, 3900);
    open_page(page);
    redraw();
    memcpy(before, fake_panel, sizeof before);
    open_page("settings");
    fake_spi_busy_us = 0xFFFFFFFFu;
    open_page(page);
    found_t f = on_screen();
    CHECK(f.n && !rows_as_before(f.o[0], 0, ICON_SIZE), "%s: busy", page);
    fake_spi_busy_us = 0;
    run_ms(200);
    for (uint32_t i = 0; i < f.n; i++)
        CHECK(rows_as_before(f.o[i], 0, want[which(f.o[i])]->header.h), "%s: image %u back", page, i);
}

/* ---- the pack arrives while the page is open ---- */

static void arrives(const char *page)
{
    ok_asset_header_t h;

    unit(true, true, 3900);
    open_page(page);
    redraw();
    memcpy(before, fake_panel, sizeof before);
    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    power_on();
    open_page(page);
    CHECK(!assets_ok() && !panel_is(before), "%s: no pack", page);
    put_assets();
    memcpy(&h, spi + OK_ASSETS_OFF, sizeof h);
    assets_init(h.id);
    run_ms(200);
    CHECK(assets_ok() && page_is(page) && panel_is(before), "%s: as with the pack from the start", page);
}

void test_images(void)
{
    unit(true, true, 3900);
    CHECK(assets_section(OK_SECTION_IMAGES, &sec_at, &sec_len) && sec_len == 8 * 1024 + LOGO_W * LOGO_H,
          "images section, %u bytes", sec_len);
    for (uint32_t i = 0, at = sec_at; i < IMAGES; at += want[i++]->data_size)
        CHECK(!memcmp(spi + at, want[i]->data, want[i]->data_size), "image %u in the pack", i);
    same();
    cut();
    numbers();
    lacking();
    busy_at_each("home", 3, TILE, 2);
    busy_at_each("about", 0, GROUND, 16);
    busy_open("home");
    busy_open("about");
    arrives("home");
    arrives("about");
    fake_on_read = NULL;
}

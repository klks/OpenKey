/* SPDX-License-Identifier: MIT */
/* Fonts from the asset pack: the same glyphs and pixels as LVGL's own, the stand-ins without the pack,
 * installing the pack while the app runs, a flash that stays busy. */
#include "ui_test.h"

#include "assets.h"
#include "assets_gen.h"
#include "text.h"

static uint16_t before[UI_HEIGHT][UI_WIDTH];

/* the bitmap as stored, 4 bits a pixel; lv_font_get_glyph_bitmap() would give A8 */
static const uint8_t *raw(lv_font_glyph_dsc_t *g)
{
    g->req_raw_bitmap = 1;
    return g->resolved_font->get_glyph_bitmap(g, NULL);
}

/* every glyph of the font against the built-in one: metrics and raw bitmap */
static uint32_t same_glyphs(const lv_font_t *mine, const lv_font_t *theirs, const char *name)
{
    static const uint32_t extra[] = {0xB0, 0x2022};
    uint32_t n = 0;

    for (uint32_t c = 0x20; c < 0xF900; c++) {
        lv_font_glyph_dsc_t a, b;
        bool wanted = c < 0x80 || c == extra[0] || c == extra[1] || c >= 0xF000;
        if (!wanted || !lv_font_get_glyph_dsc(theirs, &b, c, 0) || b.is_placeholder)
            continue;
        CHECK(lv_font_get_glyph_dsc(mine, &a, c, 0) && !a.is_placeholder, "%s: no glyph %X", name, c);
        CHECK(a.adv_w == b.adv_w && a.box_w == b.box_w && a.box_h == b.box_h && a.ofs_x == b.ofs_x &&
              a.ofs_y == b.ofs_y, "%s: glyph %X measures differ", name, c);
        uint32_t size = ((uint32_t)b.box_w * b.box_h * 4 + 7) / 8;
        if (!size)
            continue;
        uint8_t want[ASSETS_GLYPH_MAX];
        const uint8_t *q = raw(&b);
        CHECK(q && size <= sizeof want, "%s: built-in glyph %X", name, c);
        if (!q || size > sizeof want)
            continue;
        memcpy(want, q, size);
        const uint8_t *p = raw(&a);
        CHECK(p && !memcmp(p, want, size), "%s: glyph %X bitmap differs", name, c);
        n++;
    }
    return n;
}

static void use(const lv_font_t *f14, const lv_font_t *f16, const lv_font_t *f24)
{
    font_14 = *f14;
    font_16 = *f16;
    font_24 = *f24;
    lv_obj_report_style_change(NULL);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
}

static bool panel_is(const void *p)
{
    return !memcmp(fake_panel, p, sizeof fake_panel);
}

static void glyphs(void)
{
    unit(true, true, 3900);
    CHECK(assets_ok() && fonts_from_pack(), "fonts from the pack");
    uint32_t n = same_glyphs(&font_14, &lv_font_montserrat_14, "14");
    n += same_glyphs(&font_16, &lv_font_montserrat_16, "16");
    n += same_glyphs(&font_24, &lv_font_montserrat_24, "24");
    uint32_t big = 0;
    for (const char *c = " .0123456789MHkz"; *c; c++) { /* font_big is these of Montserrat 44, kerning left out */
        lv_font_glyph_dsc_t a, b;
        CHECK(lv_font_get_glyph_dsc(&font_big, &a, (uint8_t)*c, 0) &&
              lv_font_get_glyph_dsc(&lv_font_montserrat_44, &b, (uint8_t)*c, 0), "big: glyph %c", *c);
        uint32_t size = ((uint32_t)b.box_w * b.box_h * 4 + 7) / 8;
        static uint8_t want[ASSETS_GLYPH_MAX];
        const uint8_t *q = size ? raw(&b) : NULL;
        if (q)
            memcpy(want, q, size);
        const uint8_t *p = size ? raw(&a) : NULL;
        CHECK(a.box_w == b.box_w && a.box_h == b.box_h && (!size || (p && q && !memcmp(p, want, size))),
              "big: glyph %c differs", *c);
        big++;
    }
    CHECK(n > 400, "%u glyphs compared", n);

    /* whole pages, drawn with the pack and with LVGL's own fonts */
    static const char *const pages[] = {"home", "about", "settings", "update", "test", "frequency"};
    for (uint32_t i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        open_page(pages[i]);
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(NULL);
        memcpy(before, fake_panel, sizeof before);
        use(&lv_font_montserrat_14, &lv_font_montserrat_16, &lv_font_montserrat_24);
        CHECK(panel_is(before), "%s: pixels differ from LVGL's fonts", pages[i]);
        use(&font_14_pack, &font_16_pack, &font_24_pack);
        CHECK(panel_is(before), "%s: pixels differ after the switch back", pages[i]);
    }
    printf("  fonts: %u glyphs and %u big digits as LVGL's, %u pages pixel for pixel\n", n, big,
           (unsigned)(sizeof pages / sizeof pages[0]));
}

/* without the pack: unscii on the same lines, stand-ins for the texts, a line on the home page, every page
 * still there */
static void stand_in(void)
{
    unit(true, true, 3900);
    open_page("home");
    lv_refr_now(NULL);
    memcpy(before, fake_panel, sizeof before);

    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    power_on();
    CHECK(!assets_ok() && !fonts_from_pack(), "no pack");
    CHECK(strstr(say("info"), "assets missing") != NULL, "info: %s", out);
    CHECK(lv_font_get_line_height(&font_14) == font_14_pack.line_height &&
          lv_font_get_line_height(&font_16) == font_16_pack.line_height &&
          lv_font_get_line_height(&font_24) == font_24_pack.line_height &&
          lv_font_get_line_height(&font_big) == font_big_pack.line_height, "stand-ins on the same lines");
    open_page("home");
    CHECK(shows("Fonts missing:") && shows("copy openkey.uf2 again") && shows("Read card"), "home: %s", out);
    shot("fonts_missing_home");
    for (uint32_t i = 0; i < ui_pages(); i++) {
        open_page(ui_page_id(i));
        CHECK(ok_answer(say("texts")), "page %s: %s", ui_page_id(i), out);
    }
    open_page("about");
    CHECK(!text_from_pack() && shows("~"), "about: stand-ins: %s", out);
    shot("fonts_missing_about");

    /* the file copied again: the pack goes in, the same app is not installed again */
    open_page("home");
    long reboots = fake_reboots;
    send_file("ui_app", 10000);
    run_ms(300);
    CHECK(assets_ok() && fonts_from_pack(), "the pack in use");
    CHECK(page_is("update") && shows("Fonts installed"), "update page: %s", out);
    CHECK(strstr(say("update"), "assets installed") != NULL, "update: %s", out);
    CHECK(strstr(say("info"), "assets ok slot 0") != NULL, "info: %s", out);
    CHECK(fake_reboots == reboots && ok_state_read().state != OK_STATE_WAITING, "no restart, nothing to install");
    shot("fonts_installed");
    press("OK");
    CHECK(page_is("home") && !shows("Fonts missing"), "back home: %s", out);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    CHECK(panel_is(before), "home as with the pack from the start");
}

/* a flash that does not answer: glyphs and texts left out, no hang, all back once it does */
static void busy(void)
{
    unit(true, true, 3900);
    open_page("about");
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    memcpy(before, fake_panel, sizeof before);

    fake_spi_busy_us = 0xFFFFFFFFu;
    fake_spi_waited_us = 0;
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    CHECK(!panel_is(before), "busy: text left out");
    CHECK(fake_spi_waited_us <= 1000, "busy: waited %u us for a whole screen", fake_spi_waited_us);
    run_ms(500);
    CHECK(page_is("about") && ok_answer(say("page")), "still answers");

    fake_spi_busy_us = 0;
    run_ms(500); /* the page's next refresh sets its texts again */
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    CHECK(panel_is(before), "ready again: all there");
}

void test_fonts(void)
{
    glyphs();
    stand_in();
    busy();
}

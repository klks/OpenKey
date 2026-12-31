/* SPDX-License-Identifier: MIT */
#include "fonts.h"

#include "assets.h"
#include "assets_gen.h"
#include "ok_layout.h"

#if LV_USE_OS != LV_OS_NONE
#error "the loaders are const: their lock must stay a no-op"
#endif

lv_font_t font_14, font_16, font_24, font_big;

static uint8_t scratch[ASSETS_GLYPH_MAX]; /* one glyph, for all fonts; or rows of an image */
static uint32_t fonts_at, fonts_len;      /* the fonts section in the SPI flash; 0: none */
static bool set_once;

uint8_t *fonts_buffer(uint32_t *size)
{
    *size = sizeof scratch;
    return scratch;
}

const uint8_t *fonts_glyph(lv_font_fmt_txt_glyph_loader_t *loader, uint32_t gid)
{
    const fonts_loader_t *l = (const fonts_loader_t *)loader;
    const lv_font_fmt_txt_glyph_dsc_t *g = &l->glyphs[gid];
    uint32_t n = ((uint32_t)g->box_w * g->box_h * l->bpp + 7) / 8, at = l->at + g->bitmap_index;

    if (!fonts_at || !n || n > sizeof scratch || at > fonts_len || n > fonts_len - at ||
        !assets_read(fonts_at + at, scratch, n))
        return NULL;
    return scratch;
}

/* unscii glyphs on the lines of the real font, so that pages keep their layout */
static void stand_in(lv_font_t *f, const lv_font_t *with, const lv_font_t *like)
{
    *f = *with;
    f->line_height = like->line_height;
    f->base_line = like->base_line;
}

bool fonts_update(void)
{
    uint32_t off = 0, len = 0;

    if (!assets_section(OK_SECTION_FONTS, &off, &len))
        off = len = 0;
    if (set_once && off == fonts_at && len == fonts_len)
        return false;
    set_once = true;
    fonts_at = off;
    fonts_len = len;
    if (off) {
        font_14 = font_14_pack;
        font_16 = font_16_pack;
        font_24 = font_24_pack;
        font_big = font_big_pack;
    } else {
        stand_in(&font_14, &lv_font_unscii_8, &font_14_pack);
        stand_in(&font_16, &lv_font_unscii_8, &font_16_pack);
        stand_in(&font_24, &lv_font_unscii_16, &font_24_pack);
        stand_in(&font_big, &lv_font_unscii_16, &font_big_pack);
    }
    return true;
}

bool fonts_from_pack(void)
{
    return fonts_at != 0;
}

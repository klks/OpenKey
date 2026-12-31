/* SPDX-License-Identifier: MIT */
/* The app's fonts. Their glyph bitmaps are in the asset pack; without it, LVGL's unscii stands in. */
#ifndef OK_APP_FONTS_H
#define OK_APP_FONTS_H

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "src/font/fmt_txt/lv_font_fmt_txt_private.h"

/* in RAM, so that a switch between pack and stand-in is a copy */
extern lv_font_t font_14, font_16, font_24, font_big;

/* made by tools/openkey/assets.py: descriptors in flash, bitmaps through the loader */
extern const lv_font_t font_14_pack, font_16_pack, font_24_pack, font_big_pack;

typedef struct {
    lv_font_fmt_txt_glyph_loader_t base;
    const lv_font_fmt_txt_glyph_dsc_t *glyphs;
    uint32_t at; /* of the font's bitmaps in the fonts section */
    uint8_t bpp;
} fonts_loader_t;

/* the buffer for one glyph; LVGL unpacks a glyph at once, so it is free between two draw calls (images.c) */
uint8_t *fonts_buffer(uint32_t *size);
const uint8_t *fonts_glyph(lv_font_fmt_txt_glyph_loader_t *loader, uint32_t gid);

/* The pack's fonts if the own pack is there, else the stand-ins. True if that changed them. */
bool fonts_update(void);
bool fonts_from_pack(void);

#endif

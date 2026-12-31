/* SPDX-License-Identifier: MIT */
/* The bootloader's screens: a few lines of text. */
#include <string.h>

#include "board.h"
#include "board_hw.h"
#include "panel_text.h"

#define HEIGHT     320
#define GROUND     0x10A3u
#define TEXT       0xEF9Eu
#define BRASS      0xEDA9u

static int shown = -1;

static void draw_char(uint32_t x, uint32_t y, char ch, uint32_t scale, uint32_t colour)
{
    const uint8_t *rows = panel_glyph(ch);

    panel_window(x, y, PANEL_GLYPH_W * scale, 7 * scale);
    for (uint32_t py = 0; py < 7 * scale; py++) {
        for (uint32_t px = 0; px < PANEL_GLYPH_W * scale; px++) {
            bool on = rows && px / scale < 5 && (rows[py / scale] & (0x10u >> (px / scale)));
            panel_pixel(on ? colour : GROUND);
        }
    }
    panel_end();
}

static void centred(uint32_t y, const char *s, uint32_t scale, uint32_t colour)
{
    uint32_t step = PANEL_GLYPH_W * scale;
    uint32_t w = (uint32_t)strlen(s) * step;
    uint32_t x = w < PANEL_WIDTH ? (PANEL_WIDTH - w) / 2 : 0;

    for (; *s && x + step <= PANEL_WIDTH; s++, x += step)
        draw_char(x, y, *s, scale, colour);
}

void board_show(board_msg_t msg)
{
    if (msg == shown)
        return;
    shown = msg;

    bool first = panel_start();
    panel_window(0, 0, PANEL_WIDTH, HEIGHT);
    for (uint32_t i = 0; i < PANEL_WIDTH * HEIGHT; i++)
        panel_pixel(GROUND);
    panel_end();
    centred(60, PANEL_TITLE, PANEL_TITLE_SCALE, BRASS);
    centred(140, panel_lines[msg][0], panel_scale[0], TEXT);
    centred(170, panel_lines[msg][1], panel_scale[1], TEXT);
    centred(260, panel_lines[msg][2], panel_scale[2], BRASS);
    if (first)
        panel_backlight(true); /* only now there is a picture */
}

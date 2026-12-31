/* SPDX-License-Identifier: MIT */
#include "fake_lcd.h"

#include "board_hw.h"
#include "fake_plat.h"
#include "system.h"

uint16_t fake_panel[UI_HEIGHT][UI_WIDTH];
rect_t fake_flushed[FLUSHES];
uint32_t fake_flushes;

static rect_t window;
static uint32_t at;

uint32_t millis(void)
{
    return fake_now;
}

bool panel_start(void)
{
    return true;
}

void panel_window(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    window = (rect_t){x, y, w, h};
    at = 0;
    if (fake_flushes < FLUSHES)
        fake_flushed[fake_flushes] = window;
    fake_flushes++;
}

void panel_pixels(const uint16_t *p, uint32_t n)
{
    for (; n && at < window.w * window.h; n--, at++)
        fake_panel[window.y + at / window.w][window.x + at % window.w] = *p++;
}

void panel_end(void)
{
}

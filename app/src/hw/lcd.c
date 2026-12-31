/* SPDX-License-Identifier: MIT */
#include "lcd.h"

#include "board_hw.h"
#include "lvgl.h"
#include "system.h"
#include "ui.h"

static uint16_t pixels[UI_WIDTH * UI_STRIP_LINES] __attribute__((aligned(4)));
static const uint16_t *captured;
static int32_t capture_y = -1;
static bool drawn;

static void flush(lv_display_t *disp, const lv_area_t *a, uint8_t *map)
{
    uint32_t w = (uint32_t)(a->x2 - a->x1 + 1), h = (uint32_t)(a->y2 - a->y1 + 1);

    panel_window((uint32_t)a->x1, (uint32_t)a->y1, w, h);
    panel_pixels((const uint16_t *)map, w * h);
    panel_end();
    if (a->y1 == capture_y && w == UI_WIDTH)
        captured = (const uint16_t *)map;
    if (lv_display_flush_is_last(disp))
        drawn = true;
    lv_display_flush_ready(disp);
}

void lcd_init(void)
{
    panel_start();
    lv_init();
    lv_tick_set_cb(millis);
    lv_display_t *disp = lv_display_create(UI_WIDTH, UI_HEIGHT);
    lv_display_set_flush_cb(disp, flush);
    lv_display_set_buffers(disp, pixels, NULL, sizeof pixels, LV_DISPLAY_RENDER_MODE_PARTIAL);
}

bool lcd_drawn(void)
{
    return drawn;
}

void lcd_capture(int32_t y)
{
    capture_y = y;
    if (y >= 0)
        captured = NULL;
}

const uint16_t *lcd_captured(void)
{
    return captured;
}

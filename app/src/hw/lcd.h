/* SPDX-License-Identifier: MIT */
/* LVGL on the panel. */
#ifndef OK_APP_LCD_H
#define OK_APP_LCD_H

#include <stdbool.h>
#include <stdint.h>

void lcd_init(void);
bool lcd_drawn(void); /* a whole screen is in the panel: the backlight may go on */
/* Keeps the pixels of the next strip that starts at row y; -1: stop. */
void lcd_capture(int32_t y);
const uint16_t *lcd_captured(void);

#endif

/* SPDX-License-Identifier: MIT */
/* In place of common/board for the UI on the PC: what lcd.c uses, drawn into memory (fake_lcd.c). */
#ifndef OK_HOST_BOARD_HW_H
#define OK_HOST_BOARD_HW_H

#include <stdbool.h>
#include <stdint.h>

#ifdef _MSC_VER
#define __attribute__(x)
#endif

bool panel_start(void);
void panel_window(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void panel_pixels(const uint16_t *p, uint32_t n);
void panel_end(void);

#endif

/* SPDX-License-Identifier: MIT */
/* The panel in memory, and which parts of it were sent. */
#ifndef FAKE_LCD_H
#define FAKE_LCD_H

#include <stdint.h>

#include "ui.h"

#define FLUSHES 512u

typedef struct {
    uint32_t x, y, w, h;
} rect_t;

extern uint16_t fake_panel[UI_HEIGHT][UI_WIDTH];
extern rect_t fake_flushed[FLUSHES];
extern uint32_t fake_flushes;

#endif

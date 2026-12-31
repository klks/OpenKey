/* SPDX-License-Identifier: MIT */
/* What the panel says, and the font to say it. No hardware, so the PC tests can check it. */
#ifndef OK_PANEL_TEXT_H
#define OK_PANEL_TEXT_H

#include <stdint.h>

#include "board.h"

#define PANEL_WIDTH       240u
#define PANEL_GLYPH_W     6u /* 5 pixels and a gap, times the scale */
#define PANEL_TITLE       "OPENKEY"
#define PANEL_TITLE_SCALE 4u

extern const char *const panel_lines[BOARD_MSG_COUNT][3];
extern const uint8_t panel_scale[3];

/* 7 rows, bit 4 left; NULL if the font lacks the character */
const uint8_t *panel_glyph(char c);

#endif

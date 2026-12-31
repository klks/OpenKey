/* SPDX-License-Identifier: MIT */
/* Keys, battery and the rest of the board for the app. Wiring: docs/spec/board.md */
#ifndef OK_APP_HW_H
#define OK_APP_HW_H

#include <stdbool.h>
#include <stdint.h>

void hw_init(void); /* after board_init() and clock_init() */
uint32_t hw_keys(void); /* bit per ok_key_t */
void hw_step(uint32_t now);
bool hw_hung(void);
bool hw_flash_ok(void);
void hw_stack_paint(void);
void hw_backlight(uint32_t percent); /* 0: the pin is low */

#endif

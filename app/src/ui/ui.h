/* SPDX-License-Identifier: MIT */
/* What commands need from the screen: ui.c or the test fake. */
#ifndef OK_APP_UI_H
#define OK_APP_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "input.h"

#define UI_WIDTH       240u
#define UI_HEIGHT      320u
#define UI_STRIP_LINES 24u

typedef void (*ui_print_t)(const char *line);

void ui_init(void);
void ui_step(uint32_t now);
void ui_key(ok_key_t k);
bool ui_works(void); /* a whole screen has been drawn */
/* the page of a hardware test with a person; a card test also starts a pass. NULL, or why not */
const char *ui_test(uint32_t test);
uint32_t ui_test_brightness(uint32_t set); /* the screen test turns the backlight itself */

uint32_t ui_pages(void);
const char *ui_page_id(uint32_t i);
const char *ui_page_title(uint32_t i);
const char *ui_page(void);
void ui_clone_state(ui_print_t print); /* "guide off" or "guide step n" */
bool ui_open(const char *id);
void ui_texts(ui_print_t print);
void ui_heap(uint32_t *used, uint32_t *peak, uint32_t *size);

/* Draws lines y .. y+lines-1 and returns their RGB565 pixels, valid until the next UI call. */
const uint16_t *ui_shot(uint32_t y, uint32_t lines);

#endif

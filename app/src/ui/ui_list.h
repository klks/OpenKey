/* SPDX-License-Identifier: MIT */
/* A list of any length with widgets only for the rows that fit the screen. */
#ifndef OK_APP_UI_LIST_H
#define OK_APP_UI_LIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "input.h"
#include "lvgl.h"
#include "ui.h"

#define UI_LIST_ROWS 8u /* that fit */

typedef struct {
    uint32_t focus, top; /* row in focus, first one shown */
} ui_list_pos_t;

typedef struct {
    uint32_t (*count)(void);
    /* text of row i and, if it has one, its value; both come in empty */
    void (*row)(uint32_t i, char *text, size_t text_size, char *value, size_t value_size);
    ui_list_pos_t *pos;
    /* all optional */
    int32_t value_w;                /* a value is cut beyond this, 0 for the usual */
    const char *(*note)(void);      /* shown when there are no rows */
    const char *(*title)(void);     /* instead of the page's */
    const char *(*guide)(void);     /* two short lines in place of the title, or NULL */
} ui_list_t;

void ui_list_build(lv_obj_t *box);
void ui_list_show(const char *title, const ui_list_t *l);
void ui_list_move(const ui_list_t *l, ok_key_t k); /* UP and DOWN, around the ends */
void ui_list_texts(ui_print_t print);

#endif

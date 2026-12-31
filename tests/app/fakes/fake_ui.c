/* SPDX-License-Identifier: MIT */
/* The screen as the logic tests see it. */
#include <string.h>

#include "fake_plat.h"
#include "hwtest.h"
#include "ui.h"

static const char *const pages[] = {"home", "setup", "update", "format", "about", "power", "test", "simulate"};
static uint16_t strip[UI_WIDTH * UI_STRIP_LINES];

uint32_t ui_pages(void) { return 8; }

const char *ui_test(uint32_t t)
{
    return t >= T_CARD_BACK ? hwtest_start((hwtest_t)t) : NULL;
}
const char *ui_page_id(uint32_t i) { return pages[i]; }
const char *ui_page_title(uint32_t i) { return pages[i]; }
const char *ui_page(void) { return pages[fake_page]; }

bool ui_open(const char *id)
{
    for (uint32_t i = 0; i < 8; i++) {
        if (!strcmp(pages[i], id)) {
            fake_page = i;
            return true;
        }
    }
    return false;
}

void ui_key(ok_key_t k)
{
    (void)k;
    fake_keys_seen++;
}

void ui_clone_state(ui_print_t print)
{
    print("guide off");
}

void ui_texts(ui_print_t print)
{
    print("  OPENKEY");
    print("* Drive");
}

void ui_heap(uint32_t *used, uint32_t *peak, uint32_t *size)
{
    *used = 1;
    *peak = 2;
    *size = 3;
}

/* each pixel says where it is */
const uint16_t *ui_shot(uint32_t y, uint32_t lines)
{
    for (uint32_t i = 0; i < lines * UI_WIDTH; i++)
        strip[i] = (uint16_t)(y * UI_WIDTH + i);
    return strip;
}

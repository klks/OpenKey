/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef UI_TEST_H
#define UI_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_cm.h"
#include "fake_felica.h"
#include "fake_freq_hw.h"
#include "fake_lcd.h"
#include "fake_plat.h"
#include "fake_text.h"
#include "fake_nt.h"
#include "fake_rf.h"
#include "keyfind.h"
#include "fake_test_hw.h"
#include "freq.h"
#include "hwtest.h"
#include "icons.h"
#include "ff.h"
#include "fonts.h"
#include "input.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lvgl.h"
#include "memcard.h"
#include "ok_layout.h"
#include "reading.h"
#include "sectors.h"
#include "screen.h"
#include "settings.h"
#include "sim.h"
#include "sound.h"
#include "state.h"
#include "t5577.h"
#include "ui.h"
#include "write.h"
#include "ui_list.h"
#include "update.h"
#include "volume.h"

/* link names: other suites have these too, and all are in one program */
#define checks   ui_t_checks
#define failures ui_t_failures
#define say      ui_t_say
#define unit     ui_t_unit
#define times    ui_t_times

#define HEAP_MOST (12 * 1024) /* of the 16 KB heap, at its peak */

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 20) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

extern long checks, failures;
void run_ms(uint32_t ms);
void wait_s(uint32_t s);
const char *say(const char *line);
bool ok_answer(const char *s);
void press(const char *key);
void open_page(const char *id);
bool page_is(const char *id);
bool shows(const char *part);
void power_on(void);
void unit(bool layout, bool usb, uint32_t mv);
void put_assets(void); /* the real pack in slot 0, its app in the internal flash */
void test_fonts(void);
void test_images(void);
void shot(const char *name);
typedef struct {
    uint32_t rows, overlaps, cut; /* list rows shown; name over value; a text wider than its box */
} list_rows_t;
list_rows_t list_boxes(void);
void send_file(const char *name, uint32_t most);
int focused_tile(void);
bool inside(const rect_t *r, int32_t x, int32_t y, int32_t w, int32_t h);
void test_menu(void);
lv_obj_t *find(lv_obj_t *o, const char *text);
void test_pages(void);
void test_first_start(void);
void test_first_start_no_pack(void);
void test_update_pages(void);
void test_settings_page(void);
void test_sounds(void);
void test_list_part(void);
void test_screen_times(void);
void test_battery(void);
void test_read_pages(void);
void test_felica_pages(void);
void test_nothing_runs(void);
void test_no_number_pages(void);
void test_lfx_pages(void);
void test_t55_pages(void);
void test_hitag_write_pages(void);
void test_erase_pages(void);
void test_write_pages(void);
void test_phone_pages(void);
void test_clone_pages(void);
void test_sim_pages(void);
void times(const char *key, int n);
void test_lf_pages(void);
void test_edit_pages(void);
void test_keys_back(void);
void test_saved_pages(void);
void test_hwtest_pages(void);
void test_hwtest_log_no_pack(void);
void test_wifi_pages(void);
void test_freq_page(void);
void test_big_number(void);

#endif

/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef TEST_H
#define TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "boot.h"
#include "cmd.h"
#include "crc32.h"
#include "sectors.h"
#include "fake.h"
#include "fake_plat.h"
#include "fake_text.h"
#include "ff.h"
#include "flash.h"
#include "image.h"
#include "input.h"
#include "ok_layout.h"
#include "screen.h"
#include "settings.h"
#include "state.h"
#include "ui.h"
#include "update.h"
#include "volume.h"

/* link names: other suites have these too, and all are in one program */
#define checks   core_t_checks
#define failures core_t_failures
#define sib_a    core_t_sib_a
#define sib_b    core_t_sib_b
#define rnd      core_t_rnd

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 15) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

typedef struct {
    uint8_t *bin, *uf2;
    uint32_t len, blocks, version;
} img_t;

#define load     core_t_load
#define image    core_t_image

extern long checks, failures;
extern img_t old_s, new_s, old_m, new_m, older_m, sib_a, sib_b, other_board;
uint8_t *load(const char *name, const char *ext, uint32_t *len);
img_t image(const char *name); /* name.bin and name.uf2 */
void blank(bool layout);
bool all(const uint8_t *p, uint32_t n, uint8_t v);
void put_app(const img_t *i);
bool app_is(const img_t *i);
bool slot_is(const img_t *i);
extern uint32_t next_lba;
void write4k(const img_t *i, const uint32_t *order, uint32_t from, uint32_t n);
void copy_part(const img_t *i, uint32_t blocks);
void copy(const img_t *i);
uint32_t rnd(void);
void shuffle(uint32_t *p, uint32_t n, uint32_t step);
void run_job(void);
bool volume_good(void);
void old_data(void);
void check_erased_outside_drive(const char *what);
void save_drive(const char *name);
void test_nothing_before_ok(void);
void test_setup(void);
void test_format(void);
void test_update(void);
void test_install(void);
void test_install_power_loss(void);
void test_assets(void);
void test_texts(void);          /* text_test.c */
int misuse_suite(const char *what);
void test_drive(void);
void test_hostile(void);
void test_settings_power(void);
void test_settings_records(void);
void test_settings_when(void);
void test_cmd(void);
void test_serial(void);
void test_keys(void);
void test_golden(const char *dir); /* golden_test.c */

#endif

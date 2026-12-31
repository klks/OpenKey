/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef READ_TEST_H
#define READ_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "lf_id.h"
#include "cmd.h"
#include "fake_plat.h"
#include "fake_freq_hw.h"
#include "fake_rf.h"
#include "em4100.h"
#include "lf_rhythm.h"
#include "input.h"
#include "iso14443a.h"
#include "memcard.h"
#include "mfc.h"
#include "plat.h"
#include "reading.h"
#include "t5577.h"
#include "sound.h"

/* link names: other suites have these too, and all are in one program */
#define checks        read_t_checks
#define failures      read_t_failures
#define test_em4100   read_t_test_em4100
#define step          read_t_step
#define fresh         read_t_fresh
#define app_ms        read_t_app_ms
#define say           read_t_say
#define unit          read_t_unit
#define test_commands read_t_test_commands
#define test_carriers read_t_test_carriers
#define test_lock     read_t_test_lock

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

#define SAYS(line, part) CHECK(strstr(say(line), part) != NULL, "%s -> %s", line, out)

extern long checks, failures;
bool ends_with_ok(const char *s);
void test_uid_key(void);
void test_allowed(void);
extern const uint8_t id1[5], id2[5];
void test_em4100(void);
void step(void);
bool finish_within(uint32_t limit);
void fresh(void);
bool run(uint32_t limit);
void ended_well(const char *what);
void nothing_invented(const char *what);
uint32_t known_bytes(void);
extern const uint8_t mad[6], common_b[6], secret_a[6], secret_b[6];
extern const uint8_t hidden_b[3], b_only[3];
void access_bytes(uint8_t c0, uint8_t c1, uint8_t c2, uint8_t c3, uint8_t out[3]);
void test_sizes(void);
void test_keys_and_access(void);
void test_blanks(void);
void test_other_cards(void);
void test_chips(void);
void test_lf(void);
void test_removed(void);
void test_cancel(void);
void app_ms(uint32_t ms);
const char *say(const char *line);
void unit(void);
uint32_t lines_of(const char *s);
void test_commands(void);
bool detect(read_where_t where);
void random_uid(uint32_t *seed, uint8_t *uid, uint32_t n);
void test_detect(void);
void test_detect_commands(void);
void test_rhythm_module(void);
void blank_tag(uint32_t kind);
void test_no_number(void);
void test_carriers(void);
void test_lf_em(void);
uint32_t config(uint32_t periods);
void test_t55_frames(void);
void test_t55_capture(void);
void test_t55_words(void);
void test_t55(void);
void test_lock(void);
void test_maker(void);
void test_gen1a(void);
void test_kinds(void);

#endif

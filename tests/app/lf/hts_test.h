/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef HTS_TEST_H
#define HTS_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cmd.h"
#include "em4100.h"
#include "memcard.h"
#include "reading.h"
#include "write.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "hitags.h"
#include "input.h"
#include "plat.h"
#include "volume.h"

/* link names: other suites have these too, and all are in one program */
#define checks        hts_t_checks
#define failures      hts_t_failures
#define rnd           hts_t_rnd
#define times         hts_t_times
#define unit          hts_t_unit
#define say           hts_t_say
#define test_carriers hts_t_test_carriers
#define test_lock     hts_t_test_lock

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            if (failures++ < 20) {                          \
                printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                printf(__VA_ARGS__);                        \
                printf("\n");                               \
            }                                               \
        }                                                   \
    } while (0)

#define HAS(part) CHECK(strstr(out, part), "no \"%s\" in:\n%s", part, out)
#define NOT(part) CHECK(!strstr(out, part), "\"%s\" in:\n%s", part, out)

extern long checks, failures;
extern uint32_t longest_step;
uint32_t rnd(void);
extern uint16_t e[1024];
uint32_t answer(hts_tag_t *t, bool ac, uint64_t v, uint32_t bits);
uint32_t times(const uint16_t *from, uint32_t n, uint32_t *at, bool *high);
uint32_t put_edge(uint16_t *to, uint32_t n, uint32_t *last, uint32_t at, bool high);
uint32_t swallowed(const uint16_t *from, uint32_t n, uint32_t until, uint16_t *to);
uint32_t page_answer(hts_tag_t *t, uint32_t w);
void unit(void);
uint32_t say(const char *line);
extern uint32_t before[64];
void test_write_plain(void);
void test_write_disturbed(void);
void test_uid_cut(void);
void test_write_unclear(void);
void test_carriers(void);
void test_far_answers(void);
void test_lock(void);

#endif

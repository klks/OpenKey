/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef LFX_TEST_H
#define LFX_TEST_H

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cmd.h"
#include "em4100.h"
#include "hitags.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "hts_tag.h"
#include "id82.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "input.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "settings.h"
#include "t5577.h"
#include "volume.h"
#include "write.h"

/* link names: other suites have these too, and all are in one program */
#define checks   lfx_t_checks
#define failures lfx_t_failures
#define say      lfx_t_say
#define unit     lfx_t_unit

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

#define HAS(line, part) CHECK(strstr(say(line), part) != NULL, "%s -> %s", line, out)
#define OK(line)        HAS(line, "ok\r\n")

extern long checks, failures;
const char *say(const char *line);
void wait(uint32_t ms);
void unit(void);
extern const uint8_t em_old[5], em_new[5];
void card(uint32_t khz);
void far_tag(uint32_t khz, uint32_t password);
void test_far_write(void);
void test_far_twice(void);
void test_far_deaf(void);
void test_poor_at_125(void);
void test_password_unheard(void);
void test_look_at_one(void);
void test_far_blind(void);
void test_far_numbered(void);
void test_far_go(void);
void test_safety(void);

#endif

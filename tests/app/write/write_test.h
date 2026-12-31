/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef WRITE_TEST_H
#define WRITE_TEST_H

#include <stdio.h>
#include <string.h>

#include "card.h"
#include "cardfile.h"
#include "em4100.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "memcard.h"
#include "plat.h"
#include "t5577.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "iso14443a.h"
#include "mfc.h"
#include "reading.h"
#include "write.h"

/* link names: other suites have these too, and all are in one program */
#define checks      write_t_checks
#define failures    write_t_failures
#define lines       write_t_lines
#define fresh       write_t_fresh
#define step        write_t_step
#define test_em4100 write_t_test_em4100
#define test_password write_t_test_password
#define test_far_password write_t_test_far_password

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

extern long checks, failures;
const char *lines(void);
extern card_t memory;
void fresh(void);
void step(void);
bool settle(void);
bool look(void);
void test_em4100(void);
void test_password(void);
void test_far_password(void);
void test_lf_kinds(void);
void test_content(void);
void test_em4305(void);

#endif

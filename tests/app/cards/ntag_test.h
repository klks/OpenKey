/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef NTAG_TEST_H
#define NTAG_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cardfile.h"
#include "cmd.h"
#include "fake.h"
#include "fake_nt.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fm17580.h"
#include "iso14443a.h"
#include "memcard.h"
#include "ntag.h"
#include "reading.h"
#include "write.h"

/* link names: other suites have these too, and all are in one program */
#define checks        ntag_t_checks
#define failures      ntag_t_failures
#define lines         ntag_t_lines
#define fresh         ntag_t_fresh
#define test_lock     ntag_t_test_lock
#define test_commands ntag_t_test_commands

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            if (failures++ < 30) {                          \
                printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                printf(__VA_ARGS__);                        \
                printf("\n");                               \
            }                                               \
        }                                                   \
    } while (0)

extern long checks, failures;
const char *lines(void);
void fresh(void);
void quiet(const char *what);
card_t memory_of(nt_type_t type);
void test_write(void);
void test_refusals(void);
void test_magic(void);
void test_unknown(void);
void test_swapped(void);
void test_once(void);
void test_uid_faults(void);
void test_write_faults(void);
void test_lock(void);
void test_commands(void);

#endif

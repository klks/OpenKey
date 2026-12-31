/* SPDX-License-Identifier: MIT */
/* The hardware test (docs/TEST.md): the tests that run by themselves, stepped from the main loop,
 * and every result since the start. Never writes to a card. */
#ifndef OK_APP_HWTEST_H
#define OK_APP_HWTEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HWTEST_PASSES   20u /* of a card test */
#define HWTEST_TAG      5u
#define HWTEST_KEYS     13u /* all but the red button */
#define HWTEST_SECTOR   0x1FF000u /* the last of the reserved area */

typedef enum {
    T_CPU, T_FLASH, T_BACK, T_FRONT, T_CARRIER, T_U8, T_WIFI, T_BATTERY, T_USB, /* by themselves */
    T_KEYS, T_SCREEN, T_SOUND, T_CARD_BACK, T_CARD_FRONT, T_TAG, T_COUNT
} hwtest_t;
#define T_AUTO T_KEYS /* the first that needs a person */

typedef enum { R_NONE, R_OK, R_FAILED, R_MISSING } hwresult_t;

void hwtest_init(void); /* forgets the results */
/* a test without a person, or one pass of a card test; NULL, or why not */
const char *hwtest_start(hwtest_t t);
const char *hwtest_all(void);          /* all without a person, in order */
void hwtest_stop(void);                /* everything back as it was */
void hwtest_step(uint32_t now);
bool hwtest_busy(void);
bool hwtest_field(void);               /* the running one uses a field */
int hwtest_running(void);              /* the test, -1 for none */
void hwtest_progress(uint32_t *done, uint32_t *of); /* passes of the running card test */

/* a test a person answers; why NULL: the values say it; value: keys seen */
void hwtest_answer(hwtest_t t, hwresult_t r, const char *why, uint32_t value);

const char *hwtest_name(hwtest_t t);   /* in commands */
const char *hwtest_label(hwtest_t t);  /* on screen */
int hwtest_find(const char *name);     /* -1 if unknown */
hwresult_t hwtest_result(hwtest_t t);
const char *hwtest_result_text(hwtest_t t); /* "-", "OK", "Failed", "Not found" */
const char *hwtest_why(hwtest_t t);    /* NULL if the values say it */
uint32_t hwtest_value(hwtest_t t, uint32_t i);
void hwtest_values(hwtest_t t, char *out, size_t size);
void hwtest_line(hwtest_t t, char *out, size_t size); /* name, result, reason, values */

#endif

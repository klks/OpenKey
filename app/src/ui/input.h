/* SPDX-License-Identifier: MIT */
/* Keys: debouncing, presses by command, the held power button. No hardware. */
#ifndef OK_APP_INPUT_H
#define OK_APP_INPUT_H

#include <stdbool.h>
#include <stdint.h>

/* name, order of the bits in a raw sample */
#define KEY_TABLE(X) \
    X(UP) X(DOWN) X(LEFT) X(RIGHT) X(OK) X(BACK) X(DETECT) X(C) X(READ) X(SIMULATE) X(WRITE) \
    X(OTHER) X(EDIT) X(POWER)

typedef enum {
#define KEY_ID(name) K_##name,
    KEY_TABLE(KEY_ID)
#undef KEY_ID
    K_COUNT,
    K_HELD_OFF /* event: POWER held long enough */
} ok_key_t;

#define KEY_SAMPLE_MS 10u
#define KEY_OFF_MS    1000u
#define KEY_PRESS_MS  100u   /* of a press by command */
#define KEY_MAX_MS    10000u
#define KEY_REPEAT_AFTER_MS 500u /* UP and DOWN held, where a page asks for it */
#define KEY_REPEAT_MS       120u

/* raw: what is held at start; a POWER press that switched the unit on does not count */
void input_init(uint32_t raw);
/* raw: bit per key; call every KEY_SAMPLE_MS */
void input_sample(uint32_t now, uint32_t raw);
void input_press(ok_key_t k, uint32_t ms, uint32_t now); /* by command */
void input_step(uint32_t now);
void input_repeat(bool on);
bool input_held(ok_key_t k);
bool input_next(ok_key_t *k); /* new presses */
int input_find(const char *name); /* -1 if unknown */

#endif

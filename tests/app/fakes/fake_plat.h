/* SPDX-License-Identifier: MIT */
/* Fake board and screen for the app's logic. */
#ifndef FAKE_PLAT_H
#define FAKE_PLAT_H

#include <stdbool.h>
#include <stdint.h>

extern uint32_t fake_now, fake_mv;
extern bool fake_usb;
extern int fake_reboots, fake_recoveries, fake_offs, fake_hangs, fake_keys_seen;

extern uint32_t fake_page; /* of the fake screen */

extern char out[1 << 19]; /* what went to the serial port */
extern uint32_t out_len;

void fake_plat_reset(void);
extern void (*fake_breathe)(void);

/* the buzzer's timer, on fake_now: what came out of PC0 */
#define FAKE_PARTS 32
typedef struct {
    uint32_t half_us, halves, rises; /* silence: one half, no rise */
} fake_part_t;

extern fake_part_t fake_parts[FAKE_PARTS];
extern uint32_t fake_part_count, fake_starts;
extern bool fake_buzzer; /* the pin */
void fake_tone_clear(void);

#endif

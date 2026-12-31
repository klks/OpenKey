/* SPDX-License-Identifier: MIT */
/* A foreign 125 kHz reader, U8 and PC1 behind freq_hw.h. */
#ifndef FAKE_FREQ_HW_H
#define FAKE_FREQ_HW_H

#include <stdbool.h>
#include <stdint.h>

extern uint32_t fake_freq_hz;                  /* of the field, 0: none */
extern uint32_t fake_freq_jitter;              /* of every edge, in thousandths of a period */
extern bool fake_freq_noise;                   /* edges at random */
extern uint32_t fake_freq_on_ms, fake_freq_off_ms; /* a pulsed field, off 0: steady */
extern uint32_t fake_freq_level[6];            /* at PC1, per setting */
extern bool fake_freq_u8;                      /* fitted */
extern uint32_t fake_freq_pauses;              /* captures to come with a pause in them */
extern uint32_t fake_freq_captures;            /* started */
extern uint32_t fake_freq_violations;          /* own carrier on, or used while closed */
extern uint32_t fake_freq_pattern[6][6];       /* per setting: periods in ticks, repeated, 0 ends */
extern bool fake_freq_deaf[6];                 /* no edges at this setting */
extern int32_t fake_freq_moved[64];            /* ticks added to this edge in every capture */
extern uint32_t fake_freq_kicks;               /* up to this many edges moved 3 ticks, in about half the captures */

void fake_freq_reset(void);
uint32_t fake_freq_total(void);
bool fake_freq_idle(void); /* pins and capture as before */

#endif

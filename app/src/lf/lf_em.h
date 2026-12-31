/* SPDX-License-Identifier: MIT */
/* EM4100 frames of one carrier counted, and what "lf em" measures. */
#ifndef OK_APP_LF_EM_H
#define OK_APP_LF_EM_H

#include <stdbool.h>
#include <stdint.h>

#include "em4100.h"

#define LF_CARRIERS 6u
extern const uint16_t lf_carriers[LF_CARRIERS]; /* kHz, 125 first */

/* the carrier a tag is made for, by the lowest and highest it answers at (lf_125k.md section 4).
 * 125 stands for "125 or 175" too. */
uint32_t lf_made_for(uint32_t low, uint32_t high);
/* that is a guess: what can be told is that it lies from here to high */
uint32_t lf_made_from(uint32_t low, uint32_t high);

/* the good frames of one tag while one carrier is listened to */
typedef struct {
    uint8_t id[EM4100_ID];
    uint16_t periods, frames;
    uint32_t at; /* decoder's time of the last one counted */
} lf_tally_t;

/* one edge to the decoder, a frame that comes out is counted */
void lf_tally_edge(lf_tally_t *t, em4100_t *d, uint32_t us);

typedef struct {
    uint32_t n, sum, least, most;
} lf_half_t;

typedef struct {
    uint16_t khz;
    lf_tally_t tag;
    uint32_t misfit;   /* rising to rising: not 2, 3 or 4 half bits of 64 periods */
    lf_half_t half[2]; /* single half bits, low and high, us */
    uint32_t level;    /* at PC1 */
    uint32_t since;    /* the last rising edge */
    bool rising;
} lf_em_t;

void lf_em_begin(lf_em_t *m, em4100_t *d, uint32_t khz);
/* an edge as plat_lf_edges() gives it */
void lf_em_edge(lf_em_t *m, em4100_t *d, uint16_t e);

#endif

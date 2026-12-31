/* SPDX-License-Identifier: MIT */
/* A 125 kHz tag that has no EM4100 number, by its even rhythm. docs/READ.md "Finding",
 * docs/spec/lf_125k.md section 3. */
#ifndef OK_APP_LF_RHYTHM_H
#define OK_APP_LF_RHYTHM_H

#include <stdint.h>

#define LF_RHYTHM_RATES 5u

typedef enum { RHYTHM_NONE, RHYTHM_BLANK, RHYTHM_OTHER } rhythm_t;

typedef struct {
    uint32_t edges, last;
    /* per rate and direction: the distances in a row that fit, and those of 2 half bits */
    struct {
        uint16_t n, twos;
    } run[LF_RHYTHM_RATES][2];
    uint16_t best, best_twos; /* of the longest run */
} lf_rhythm_t;

void lf_rhythm_init(lf_rhythm_t *r);
/* one edge of either direction, us after the one before; 0: edges were lost. 125 kHz only. */
void lf_rhythm_edge(lf_rhythm_t *r, uint32_t us);
rhythm_t lf_rhythm_found(const lf_rhythm_t *r);

#endif

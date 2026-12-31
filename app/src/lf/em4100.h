/* SPDX-License-Identifier: MIT */
/* EM4100 decoder: edge distances in, ID out. docs/spec/lf_125k.md */
#ifndef OK_APP_EM4100_H
#define OK_APP_EM4100_H

#include <stdbool.h>
#include <stdint.h>

#define EM4100_ID 5u
#define EM4100_RATES 3u /* 64, 32 and 16 periods per bit */

typedef struct {
    uint64_t bits;
    uint8_t n;
    bool boundary; /* the last rising edge was between two ones, not mid bit */
} em_run_t;

typedef struct {
    uint32_t khz, clock, edges, last;
    /* per rate, per polarity (odd or even edges), per guess of where it started */
    em_run_t run[EM4100_RATES][2][2];
    struct {
        uint64_t frame;
        uint32_t at;
        bool used;
    } seen[2];
    uint32_t next;
} em4100_t;

/* the 64 bits of an ID, the first in bit 63 */
uint64_t em4100_frame(const uint8_t id[EM4100_ID]);
void em4100_init(em4100_t *d, uint32_t khz);
/* One edge of either direction, us after the one before; 0: edges were lost.
 * True once the same frame came twice: id and periods per bit are set. */
bool em4100_edge(em4100_t *d, uint32_t us, uint8_t id[EM4100_ID], uint32_t *periods);
bool em4100_frame_ok(uint64_t frame);

#endif

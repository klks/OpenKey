/* SPDX-License-Identifier: MIT */
/* The edges of a 125 kHz tag as distances (docs/spec/lf_imitate.md). Each is 1 or 2 half bits. */
#ifndef OK_APP_SIM_LF_H
#define OK_APP_SIM_LF_H

#include <stdbool.h>
#include <stdint.h>

#include "em4100.h"
#include "lf_fdxb.h"
#include "lf_hid.h"

#define SIM_MOST        1088u /* HID: 540 waves, 1080 edges */
#define SIM_TICKS_US    42u  /* the timer of plat_sim_start() */
#define SIM_SHORTEST_US 60u  /* half bit; faster is refused */
#define SIM_FDXB_KHZ    LF_FDXB_KHZ

typedef struct {
    uint32_t two[SIM_MOST / 32]; /* bit per distance: the longer of the two */
    uint16_t n, shorter, longer; /* distances; the two in ticks: half and whole bit, HID half waves */
    uint16_t three[2];           /* 1 + the distances that are three of the shorter (SID), 0: none */
} sim_wave_t;

/* distance i in ticks */
static inline uint32_t sim_distance(const sim_wave_t *w, uint32_t i)
{
    if (i + 1 == w->three[0] || i + 1 == w->three[1])
        return 3u * w->shorter;
    return w->two[i / 32] >> (i % 32) & 1u ? w->longer : w->shorter;
}

/* The level of the first distance is high. False: too fast for this carrier. */
bool sim_em4100(sim_wave_t *w, const uint8_t id[EM4100_ID], uint32_t periods, uint32_t khz);
void sim_fdxb(sim_wave_t *w, uint64_t data, uint32_t app); /* as fdxb_frame() takes them */
void sim_hid(sim_wave_t *w, uint64_t bits);
/* SID (mark) and GID: n words of content. False: too fast. The level of the first is high. */
bool sim_id(sim_wave_t *w, const uint32_t *words, uint32_t n, uint32_t periods, bool mark, uint32_t khz);

#endif

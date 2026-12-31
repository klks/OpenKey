/* SPDX-License-Identifier: MIT */
/* Frames: docs/spec/lf_imitate.md sections 4 to 6, lf_formats.md sections 3 and 4. */
#include "sim_lf.h"

#include <string.h>

#define EM_HALVES  128u
#define FDXB_HALF  5008u /* 16 periods of 313 ticks */
#define HID_PERIOD 336u  /* ticks of one period at 125 kHz */

static void add(sim_wave_t *w, bool longer)
{
    if (longer)
        w->two[w->n / 32] |= 1u << (w->n % 32);
    w->n++;
}

bool sim_em4100(sim_wave_t *w, const uint8_t id[EM4100_ID], uint32_t periods, uint32_t khz)
{
    uint64_t f = em4100_frame(id);
    /* half a bit is periods / 2 of the carrier */
    uint32_t half = periods * (SIM_TICKS_US * 1000u / 2u) / khz;

    if (half < SIM_SHORTEST_US * SIM_TICKS_US)
        return false;
    memset(w, 0, sizeof *w);
    w->shorter = (uint16_t)half;
    w->longer = (uint16_t)(2 * half);
    /* Manchester: 1 = high, low. Start with the last half: it is high and joins the first. */
    uint32_t level = 1, run = 1;
    for (uint32_t i = 0; i < EM_HALVES - 1; i++) {
        uint32_t next = (uint32_t)(f >> (63 - i / 2) & 1) ^ (i & 1);
        if (next == level) {
            run++;
        } else {
            add(w, run == 2);
            level = next;
            run = 1;
        }
    }
    add(w, run == 2);
    return true;
}

/* differential biphase: a 1 is one whole bit, a 0 two halves */
void sim_fdxb(sim_wave_t *w, uint64_t data, uint32_t app)
{
    uint32_t f[FDXB_WORDS];

    fdxb_frame(data, app, f);
    memset(w, 0, sizeof *w);
    w->shorter = FDXB_HALF;
    w->longer = 2 * FDXB_HALF;
    for (uint32_t i = 0; i < 32 * FDXB_WORDS; i++) {
        if (f[i / 32] >> (31 - i % 32) & 1u) {
            add(w, true);
        } else {
            add(w, false);
            add(w, false);
        }
    }
}

/* only whole waves; what a bit leaves over goes to the next of its kind, so all 96 come out even */
void sim_hid(sim_wave_t *w, uint64_t bits)
{
    uint32_t f[HID_WORDS], over[2] = {0, 0};

    hid_frame(bits, f);
    memset(w, 0, sizeof *w);
    w->shorter = HID_ZERO_PERIODS / 2 * HID_PERIOD;
    w->longer = HID_ONE_PERIODS / 2 * HID_PERIOD;
    for (uint32_t i = 0; i < 32 * HID_WORDS; i++) {
        uint32_t one = f[i / 32] >> (31 - i % 32) & 1u, wave = one ? HID_ONE_PERIODS : HID_ZERO_PERIODS;
        for (over[one] += HID_BIT_PERIODS; over[one] >= wave; over[one] -= wave) {
            add(w, one);
            add(w, one);
        }
    }
}

#define ID_HALVES (8u + 64u * 7u)

/* half bit i of one pass: the terminator, then Manchester, 1 = high, low */
static uint32_t id_half(const uint32_t *words, uint32_t mark, uint32_t i)
{
    if (i < mark)
        return 0xBBu >> (7 - i) & 1u;
    i -= mark;
    return (words[i / 64] >> (31 - i / 2 % 32) & 1u) ^ (i & 1);
}

bool sim_id(sim_wave_t *w, const uint32_t *words, uint32_t n, uint32_t periods, bool mark, uint32_t khz)
{
    uint32_t half = periods * (SIM_TICKS_US * 1000u / 2u) / khz;
    uint32_t marks = mark ? 8u : 0, all = marks + 64u * n, from = 0, threes = 0;

    if (half < SIM_SHORTEST_US * SIM_TICKS_US || !n || all > ID_HALVES)
        return false;
    memset(w, 0, sizeof *w);
    w->shorter = (uint16_t)half;
    w->longer = (uint16_t)(2 * half);
    /* from a high that follows a low, so that the loop joins */
    while (from < all && !(id_half(words, marks, from) && !id_half(words, marks, (from + all - 1) % all)))
        from++;
    if (from == all)
        return false;
    uint32_t level = 1, run = 1;
    for (uint32_t i = 1; i <= all; i++) {
        uint32_t next = id_half(words, marks, (from + i) % all);
        if (next == level && i < all) {
            run++;
            continue;
        }
        if (run == 3 && threes < 2)
            w->three[threes++] = (uint16_t)(w->n + 1);
        add(w, run == 2);
        level = next;
        run = 1;
    }
    return true;
}

/* SPDX-License-Identifier: MIT */
/* Works on the distances between edges of one direction, which the board's circuit does not shift.
 * Both directions are tried, so the polarity does not matter. */
#include "em4100.h"

#include <string.h>

static const uint8_t rates[EM4100_RATES] = {64, 32, 16};

static void restart(em4100_t *d)
{
    memset(d->run, 0, sizeof d->run);
    for (uint32_t i = 0; i < EM4100_RATES; i++)
        d->run[i][0][1].boundary = d->run[i][1][1].boundary = true;
    d->edges = 0;
}

void em4100_init(em4100_t *d, uint32_t khz)
{
    memset(d, 0, sizeof *d);
    d->khz = khz;
    restart(d);
}

/* nine ones, ten rows with even parity, column parity, a zero */
bool em4100_frame_ok(uint64_t f)
{
    uint32_t columns = 0;

    if ((f >> 55) != 0x1FF || (f & 1))
        return false;
    for (uint32_t i = 0; i < 10; i++) {
        uint32_t row = (uint32_t)(f >> (50 - 5 * i)) & 0x1F;
        uint32_t p = row ^ (row >> 4);
        p ^= p >> 2;
        p ^= p >> 1;
        if (p & 1)
            return false;
        columns ^= row >> 1;
    }
    return columns == ((uint32_t)(f >> 1) & 0xF);
}

static void id_of(uint64_t f, uint8_t id[EM4100_ID])
{
    memset(id, 0, EM4100_ID);
    for (uint32_t i = 0; i < 10; i++) {
        uint8_t nibble = (uint8_t)((f >> (51 - 5 * i)) & 0xF);
        id[i / 2] |= (uint8_t)(i & 1 ? nibble : nibble << 4);
    }
}

/* true if this bit completes a frame that was seen before */
static bool bit(em4100_t *d, em_run_t *r, uint32_t value, uint32_t half_bits_us)
{
    r->bits = (r->bits << 1) | value;
    if (r->n < 64)
        r->n++;
    if (r->n < 64 || !em4100_frame_ok(r->bits))
        return false;
    for (uint32_t i = 0; i < 2; i++) {
        if (d->seen[i].used && d->seen[i].frame == r->bits) {
            /* a later frame, not the same one found by the other guess */
            if (d->clock - d->seen[i].at >= 64 * half_bits_us)
                return true;
            return false;
        }
    }
    d->seen[d->next].frame = r->bits;
    d->seen[d->next].at = d->clock;
    d->seen[d->next].used = true;
    d->next ^= 1;
    return false;
}

/* halves: the distance from rising edge to rising edge in half bits, 0 = no such distance */
static bool step(em4100_t *d, em_run_t *r, bool guess, uint32_t halves, uint32_t half_us)
{
    bool hit = false;

    if (!halves) {
        r->n = 0;
        r->boundary = guess;
    } else if (r->boundary && halves == 4) {
        r->n = 0; /* only mid bit can be 4 after */
        r->boundary = false;
    } else if (halves == 2) {
        hit = bit(d, r, r->boundary ? 1 : 0, half_us);
    } else if (halves == 3 && !r->boundary) {
        hit = bit(d, r, 1, half_us);
        r->boundary = true;
    } else {
        hit = bit(d, r, 1, half_us);
        if (!hit)
            hit = bit(d, r, 0, half_us);
        r->boundary = false;
    }
    return hit;
}

bool em4100_edge(em4100_t *d, uint32_t us, uint8_t id[EM4100_ID], uint32_t *periods)
{
    if (!us) {
        restart(d);
        d->clock += 100000; /* whatever was seen before is an earlier frame */
        return false;
    }
    d->clock += us;
    uint32_t same = d->last + us, phase = d->edges & 1;
    d->last = us;
    if (d->edges++ == 0)
        return false;

    /* above 125 kHz only 64 periods per bit */
    for (uint32_t i = 0; i < (d->khz == 125 ? EM4100_RATES : 1); i++) {
        /* in units of us * kHz, half a bit is periods * 500 */
        uint32_t half = rates[i] * 500u, x = same * d->khz * 10u;
        uint32_t halves = x < 16 * half ? 0 : x < 25 * half ? 2 : x < 35 * half ? 3 : x <= 45 * half ? 4 : 0;
        for (uint32_t guess = 0; guess < 2; guess++) {
            em_run_t *r = &d->run[i][phase][guess];
            if (step(d, r, guess, halves, half / d->khz)) {
                id_of(r->bits, id);
                *periods = rates[i];
                return true;
            }
        }
    }
    return false;
}

/* nine ones, ten digits each with even parity, the four column parities, a zero */
uint64_t em4100_frame(const uint8_t id[EM4100_ID])
{
    uint64_t f = 0x1FF;
    uint32_t columns = 0;

    for (uint32_t i = 0; i < 2 * EM4100_ID; i++) {
        uint32_t d = i & 1 ? id[i / 2] & 15u : id[i / 2] >> 4;
        uint32_t p = (d ^ d >> 1 ^ d >> 2 ^ d >> 3) & 1u;
        columns ^= d;
        f = f << 5 | d << 1 | p;
    }
    return f << 5 | columns << 1;
}

/* SPDX-License-Identifier: MIT */
/* A command at 125 kHz: the carrier goes off and on. Who may fill one: t5577.c, hitags.c, id82.c, em4305.c. */
#ifndef OK_APP_LF_FRAME_H
#define OK_APP_LF_FRAME_H

#include <stdbool.h>
#include <stdint.h>

#define LF_BITS_MAX 109u /* an ID8265 login: 2 start symbols and 107 bits */

typedef struct {
    uint8_t n;
    uint8_t bits[(LF_BITS_MAX + 7) / 8]; /* the first in bit 0 of the first byte */
    uint16_t mark_us; /* not 0: the second symbol has this carrier, a code violation */
    bool joined;      /* a 1 has no gap: its carrier runs into the next bit's (EM4305) */
} lf_frame_t;

/* us: the gap before the first bit, the gap after each, the carrier of a 0 and of a 1 */
typedef struct {
    uint16_t lead, gap, zero, one;
} lf_timing_t;

/* carrier off and on times in turn, off first: the lead, then carrier and gap for each bit */
static inline uint32_t lf_bit(const lf_frame_t *f, uint32_t i)
{
    return f->bits[i / 8] >> (i % 8) & 1u;
}

static inline uint32_t lf_segments(const lf_frame_t *f)
{
    if (!f->joined)
        return 1u + 2u * f->n;
    uint32_t n = 1;
    for (uint32_t i = 0; i < f->n; i++)
        n += lf_bit(f, i) ? 0u : 2u;
    return n + (f->n && lf_bit(f, f->n - 1u));
}

static inline uint32_t lf_segment_us(const lf_frame_t *f, const lf_timing_t *t, uint32_t i)
{
    if (!i)
        return t->lead;
    if (f->joined) {
        uint32_t at = 1, on = 0;
        for (uint32_t k = 0; k < f->n; k++) {
            if (lf_bit(f, k)) {
                on += t->one;
                continue;
            }
            on += t->zero;
            if (at++ == i)
                return on;
            if (at++ == i)
                return t->gap;
            on = 0;
        }
        return on;
    }
    if (!(i & 1))
        return t->gap;
    if (i == 3 && f->mark_us)
        return f->mark_us;
    return f->bits[(i - 1) / 16] >> ((i - 1) / 2 % 8) & 1 ? t->one : t->zero;
}

/* appends n bits of v, the highest first */
static inline void lf_put_bits(lf_frame_t *f, uint32_t v, uint32_t n)
{
    while (n--) {
        if (v >> n & 1)
            f->bits[f->n / 8] |= (uint8_t)(1u << (f->n % 8));
        f->n++;
    }
}

#endif

/* SPDX-License-Identifier: MIT */
#include "crypto1.h"

/* x^48 + x^43 + x^39 + x^38 + x^36 + x^34 + x^33 + x^31 + x^29 + x^24 + x^23 + x^21 + x^19
 *      + x^13 + x^9 + x^7 + x^6 + x^5 + 1: taps 0 5 9 10 12 14 15 17 19 24 25 27 29 35 39 41 42 43 */
#define TAPS_E 0x2010E1u /* the even ones, halved */
#define TAPS_O 0x3A7394u
/* truth tables, input y0 in bit 0 of the index */
#define FA 0xB48Eu
#define FB 0x9E98u
#define FC 0xEC57E80Au

/* -Os would call these for every bit */
#ifdef __GNUC__
#define INLINE static inline __attribute__((always_inline))
#else
#define INLINE static inline
#endif

INLINE uint32_t parity32(uint32_t x)
{
    x ^= x >> 16;
    x ^= x >> 8;
    x ^= x >> 4;
    return (0x6996u >> (x & 15u)) & 1u;
}

uint32_t odd_parity8(uint8_t b)
{
    return parity32(b) ^ 1u;
}

/* of a_i+9, a_i+11 .. a_i+47 */
INLINE uint32_t filter(uint32_t o)
{
    uint32_t i = (FA >> (o >> 4 & 15u) & 1u) | (FB >> (o >> 8 & 15u) & 1u) << 1 | (FB >> (o >> 12 & 15u) & 1u) << 2 |
                 (FA >> (o >> 16 & 15u) & 1u) << 3 | (FB >> (o >> 20 & 15u) & 1u) << 4;

    return FC >> i & 1u;
}

/* what is odd now is even after a step */
INLINE crypto1_t step(crypto1_t c, uint32_t in)
{
    uint32_t fb = parity32((c.e & TAPS_E) ^ (c.o & TAPS_O)) ^ (in & 1u);

    return (crypto1_t){c.o, c.e >> 1 | fb << 23};
}

uint32_t crypto1_peek(const crypto1_t *c)
{
    return filter(c->o);
}

void crypto1_init(crypto1_t *c, const uint8_t key[6])
{
    c->e = c->o = 0;
    for (uint32_t i = 0; i < 48; i += 2) {
        c->e |= (key[i / 8] >> i % 8 & 1u) << i / 2;
        c->o |= (key[i / 8] >> (i % 8 + 1) & 1u) << i / 2;
    }
}

uint32_t crypto1_bit(crypto1_t *c, uint32_t in, bool enc)
{
    uint32_t ks = filter(c->o);

    *c = step(*c, enc ? in ^ ks : in);
    return ks;
}

uint8_t crypto1_byte(crypto1_t *c, uint8_t in, bool enc)
{
    crypto1_t s = *c;
    uint32_t ks = 0, open = enc ? 1u : 0;

    for (uint32_t i = 0; i < 8; i++) {
        uint32_t k = filter(s.o);
        ks |= k << i;
        s = step(s, in >> i ^ (k & open));
    }
    *c = s;
    return (uint8_t)ks;
}

uint32_t crypto1_word(crypto1_t *c, uint32_t in, bool enc)
{
    uint32_t ks = 0;

    for (int k = 3; k >= 0; k--)
        ks = ks << 8 | crypto1_byte(c, (uint8_t)(in >> (8 * k)), enc);
    return ks;
}

static uint32_t swap32(uint32_t x)
{
    return x >> 24 | (x >> 8 & 0xFF00u) | (x << 8 & 0xFF0000u) | x << 24;
}

/* docs/spec/attacks.md section 2 */
uint32_t prng_next(uint32_t x, uint32_t steps)
{
    x = swap32(x);
    for (; steps >= 8; steps -= 8)
        x = x >> 8 | (x >> 16 ^ x >> 18 ^ x >> 19 ^ x >> 21) << 24;
    while (steps--)
        x = x >> 1 | ((x >> 16 ^ x >> 18 ^ x >> 19 ^ x >> 21) & 1u) << 31;
    return swap32(x);
}

bool prng_valid(uint32_t x)
{
    uint32_t y = swap32(x);

    for (uint32_t n = 0; n < 16; n++) {
        if (((y >> (n + 16)) ^ (y >> n) ^ (y >> (n + 2)) ^ (y >> (n + 3)) ^ (y >> (n + 5))) & 1u)
            return false;
    }
    return true;
}

int32_t prng_distance(uint32_t a, uint32_t b, uint32_t most)
{
    for (uint32_t n = 0; n <= most; n++, a = prng_next(a, 1)) {
        if (a == b)
            return (int32_t)n;
    }
    return -1;
}

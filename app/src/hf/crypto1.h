/* SPDX-License-Identifier: MIT */
/* Crypto1 of the Mifare Classic and the card's 16-bit generator, from the published description.
 * Bits in the order on air; 4-byte numbers with the first byte on air highest. docs/KEYS.md */
#ifndef OK_APP_CRYPTO1_H
#define OK_APP_CRYPTO1_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t e, o; /* a_i .. a_i+47: a_i, a_i+2, .. and a_i+1, a_i+3, .., the first in bit 0 */
} crypto1_t;

void crypto1_init(crypto1_t *c, const uint8_t key[6]);
uint32_t crypto1_peek(const crypto1_t *c); /* the next key stream bit, no step */
/* key stream bit, then a step with in; enc: in is cipher text and its plain bit goes in */
uint32_t crypto1_bit(crypto1_t *c, uint32_t in, bool enc);
uint8_t crypto1_byte(crypto1_t *c, uint8_t in, bool enc);
uint32_t crypto1_word(crypto1_t *c, uint32_t in, bool enc);

uint32_t odd_parity8(uint8_t b);

uint32_t prng_next(uint32_t x, uint32_t steps);
bool prng_valid(uint32_t x); /* all 32 bits come from the 16-bit register */
/* steps from a to b, -1 if more than most */
int32_t prng_distance(uint32_t a, uint32_t b, uint32_t most);

#endif

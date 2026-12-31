/* SPDX-License-Identifier: MIT */
/* The card side of ISO 14443-3 A up to the selection: what a card answers to each frame. */
#ifndef OK_APP_CARD_A_H
#define OK_APP_CARD_A_H

#include <stdbool.h>
#include <stdint.h>

#include "iso14443a.h"

#define CARD_A_LEVELS 3u
#define CARD_A_TX     5u /* the longest answer */

typedef enum { CARD_A_IDLE, CARD_A_READY, CARD_A_ACTIVE, CARD_A_HALT } card_a_state_t;

typedef struct {
    uint8_t state, level, levels; /* card_a_state_t; cascade level under way, from 0 */
    bool halted;                  /* woken from HALT: falls back there */
    bool crc;                     /* the next frame ends in a CRC_A */
    uint8_t atqa[2];
    uint8_t part[CARD_A_LEVELS][5]; /* per level: 4 UID bytes, cascade tag first if more follow, and BCC */
    uint8_t sak[CARD_A_LEVELS][3];  /* per level: SAK and its CRC_A */
    uint32_t selects;
} card_a_t;

/* false: a UID of 4, 7 or 10 bytes only */
bool card_a_begin(card_a_t *a, const iso_id_t *id);
/* a frame of n bytes heard, CRC_A taken off if a->crc was set: the answer's length, 0 none */
uint32_t card_a_frame(card_a_t *a, const uint8_t *rx, uint32_t n, uint8_t tx[CARD_A_TX]);
uint32_t card_a_fall_back(card_a_t *a); /* a frame it does not understand: IDLE or HALT; 0 */
void card_a_field_off(card_a_t *a); /* back to IDLE */

#endif

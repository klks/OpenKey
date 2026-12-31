/* SPDX-License-Identifier: MIT */
/* The card in memory, docs/CARD.md: read, loaded, typed or edited; one at a time. */
#ifndef OK_APP_MEMCARD_H
#define OK_APP_MEMCARD_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

void memcard_clear(void);             /* no card, all counts 0 */
const card_t *memcard(void);          /* kind CARD_NONE if there is none */
/* memcard() gives this one until NULL: around one call, for ERASE */
void memcard_lend(const card_t *c);
/* the copy in memory may be edited: change it, then say so */
card_t *memcard_writable(void);
void memcard_set(const card_t *c);    /* in place of the one in memory */
void memcard_new(void);               /* the writable card has been made from nothing */
void memcard_begin(card_kind_t kind); /* emptied for the card READ is reading */
void memcard_edited(void);
bool memcard_changed(void);
uint32_t memcard_edits(void);
void memcard_saved(uint32_t of_generation, uint32_t at_edits);
uint32_t memcard_generation(void);    /* changes when another card is in memory */
bool memcard_from_reader(void);       /* the card was read, not loaded or made */

#endif

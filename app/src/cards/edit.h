/* SPDX-License-Identifier: MIT */
/* Changes to the card in memory (docs/CARD.md). Each checks everything first: a refused value
 * leaves the card as it was. Reasons are NULL on success. */
#ifndef OK_APP_EDIT_H
#define OK_APP_EDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "card.h"

typedef enum { NEW_1K, NEW_4K, NEW_EM4100, NEW_HID, NEW_FDXB, NEW_SID, NEW_GID, NEW_NSC, NEW_KINDS } edit_new_t;

/* the reason that only an "ok" overrules */
extern const char edit_final[];

void edit_new(card_t *c, edit_new_t kind);
const char *edit_uid(card_t *c, const uint8_t *uid, uint32_t n);
const char *edit_block(card_t *c, uint32_t block, const uint8_t data[16], bool ok);
const char *edit_key(card_t *c, uint32_t sector, uint32_t slot, const uint8_t key[6]);
const char *edit_access(card_t *c, uint32_t sector, const uint8_t cond[4], bool ok);
const char *edit_id(card_t *c, const uint8_t id[EM4100_ID]);
const char *edit_decimal(card_t *c, uint32_t value); /* the lower 32 bits */
const char *edit_number(card_t *c, uint32_t facility, uint32_t number);
const char *edit_periods(card_t *c, uint32_t periods);

const char *edit_hid(card_t *c, uint64_t bits); /* HID: the 44 bits */
const char *edit_hid_facility(card_t *c, uint32_t facility); /* the 26-bit form only */
const char *edit_hid_number(card_t *c, uint32_t number);

const char *edit_country(card_t *c, uint32_t country); /* FDX-B */
const char *edit_national(card_t *c, uint64_t number);
const char *edit_animal(card_t *c, bool animal);

/* some key of the card was calculated from its UID */
bool edit_has_uid_keys(const card_t *c);

/* the three access bytes of the conditions C1 C2 C3 (0..7) of group 0..3 */
void edit_access_bytes(const uint8_t cond[4], uint8_t out[3]);
/* what a condition allows, in words; trailer: of group 3 */
void edit_words(uint32_t cond, bool trailer, char *out, size_t size);
/* of a trailer: its access bits can never be changed again */
bool edit_is_final(uint32_t cond);

#endif

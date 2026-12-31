/* SPDX-License-Identifier: MIT */
/* The keys of cards that were read, kept in keys/remembered.txt on the drive. docs/KEYS.md */
#ifndef OK_APP_KEYMEM_H
#define OK_APP_KEYMEM_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

#define KEYMEM_FILE "remembered.txt" /* in keys/ */

void keymem_init(void);
/* a found key; built-in ones are left out. uid4: of the card, for its calculated keys */
void keymem_add(const uint8_t key[6], const uint8_t uid4[4]);
void keymem_note(const card_t *c); /* every key found on a Mifare Classic */
/* one small step; a change to the file is begun only if may_start */
void keymem_step(uint32_t now, bool may_start);
void keymem_yield(void);           /* someone else needs the drive: given up, done again later */
const char *keymem_forget(void);   /* NULL: the file will go */
void keymem_drop(void);            /* the drive is erased: nothing waits */

uint32_t keymem_pending(void);     /* keys not in the file yet */
bool keymem_forgetting(void);
bool keymem_writing(void);
const char *keymem_error(void);    /* of the last change, NULL if it was good */

#endif

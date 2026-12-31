/* SPDX-License-Identifier: MIT */
/* Ultralight and NTAG: the types, finding out which one it is, and reading it step by step.
 * docs/spec/ntag.md */
#ifndef OK_APP_NTAG_H
#define OK_APP_NTAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "card.h"
#include "mfc.h"

typedef enum {
    NT_UL, NT_UL11, NT_UL21, NT_NANO, NT_ULC, NT_203, NT_210, NT_212, NT_213, NT_215, NT_216,
    NT_I2C1K, NT_I2C2K, NT_I2CP1K, NT_I2CP2K, NT_MIKRON, NT_FEIJU213, NT_FEIJU215, NT_FM11, NT_UNKNOWN,
    NT_TYPES
} nt_type_t;

#define NT_SIG    0x01u /* has a signature */
#define NT_CNT1   0x02u /* one counter, number 2 */
#define NT_CNT3   0x04u /* counters 0..2 */
#define NT_WRITE  0x08u /* WRITE takes it */
#define NT_MIRROR 0x10u /* can put text over its memory */

typedef struct {
    const char *name, *brief; /* brief: for a row of a list */
    const char *file;         /* what the Flipper calls it */
    uint8_t pages;            /* 0: read until refused */
    uint8_t user_last;        /* user pages are 4..this; 0: not known */
    uint8_t dyn, cfg, pwd;    /* dynamic lock, CFG0, password with PACK behind it; 0: none or not known */
    uint8_t flags;
} nt_info_t;

extern const nt_info_t nt_types[NT_TYPES];

#define NT_PAGES_MOST 232u /* read at most */
#define NT_USER_FIRST 4u

/* the type that answers GET_VERSION like this */
nt_type_t nt_of_version(const uint8_t v[8]);

/* ---- what a card in memory says ---- */

bool nt_page_known(const card_t *c, uint32_t page);
uint32_t nt_pages_read(const card_t *c);
/* first protected page, -1 if not known; at or past the number of pages: none */
int nt_auth0(const card_t *c);
bool nt_locked(const card_t *c);       /* a lock bit is set */
bool nt_mirror_on(const card_t *c);    /* NTAG21x: text over the user memory */
const char *nt_password(const card_t *c);
/* the first NDEF record in one line, if it is a text or an address */
bool nt_ndef(const card_t *c, char *out, size_t size);
/* why this page is not edited, NULL: it is */
const char *nt_fixed(const card_t *c, uint32_t page);
const char *nt_edit_page(card_t *c, uint32_t page, const uint8_t data[4]);
/* the card page */
void nt_text(const card_t *c, bool from_reader, char *out, size_t size);
/* the lines of "card" */
void nt_status(const card_t *c, bool from_reader, void (*print)(const char *));

/* ---- the field ---- */

typedef struct {
    uint8_t stage;
    uint32_t t;
} nt_field_t;

/* off, on and the card with this UID selected again (NULL: no select): what a refused command needs.
 * 0: not yet, 1: selected, -1: it is not there (the next call starts over) */
int nt_field_step(nt_field_t *f, uint32_t now, uint32_t reader, const iso_id_t *id);

/* ---- reading ---- */

typedef struct {
    uint8_t phase, tries, reader, counter;
    uint8_t type;    /* line in nt_types, once it is told */
    iso_id_t id;
    nt_field_t field;
    bool identify, reviving, away, authed, first; /* first: page 0 was read */
    uint16_t page;
} ntag_t;

/* before a new card takes the memory: a password the user gave with this one */
void ntag_keep(const card_t *c);
/* whether a card may be one, by what it answered to the select */
bool ntag_like(const iso_id_t *id);
/* card->id and side are set; selected: the card is, else the field is cycled first */
void ntag_begin(ntag_t *n, card_t *card, bool selected);
/* only the type, for DETECT: n->type when MFC_DONE; ntag_step takes no card then */
void ntag_identify(ntag_t *n, uint32_t reader, const iso_id_t *id);
/* at most one exchange with the card besides selecting it */
mfc_result_t ntag_step(ntag_t *n, card_t *card, uint32_t now);
uint32_t ntag_percent(const ntag_t *n, const card_t *card);
/* forgets the password that was kept */
void ntag_init(void);

#endif

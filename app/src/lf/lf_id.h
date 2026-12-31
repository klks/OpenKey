/* SPDX-License-Identifier: MIT */
/* SID and GID: T5577 content that is no number, Manchester, with the sequence terminator or
 * without. The decoder, the card and its edits. docs/spec/lf_formats.md section 2. */
#ifndef OK_APP_LF_ID_H
#define OK_APP_LF_ID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "card.h"

#define LFID_WORDS     7u  /* 4 to 28 bytes */
#define LFID_BYTES     (4u * LFID_WORDS)
#define LFID_RATES     4u  /* 64, 50, 40, 32 periods per bit */
#define LFID_GID_BITS  448u
#define LFID_RING      32u /* words of 32 half bits */

typedef struct {
    uint32_t w[LFID_WORDS];
    uint8_t n, periods;
    bool mark; /* SID */
} lfid_found_t;

typedef struct {
    uint32_t half[LFID_RING]; /* the last 1024 half bits */
    uint32_t pos;             /* half bits since the last break */
    uint32_t quiet;           /* and since the last three equal ones */
    uint32_t mark;            /* where the last terminator ended, 0: none */
    uint32_t next;            /* GID: not looked at before this */
    uint32_t seen[LFID_WORDS];
    uint8_t seen_n, run, hist, phase; /* phase: parity of a bit's start, 2: not known */
} lfid_rate_t;

typedef struct {
    lfid_rate_t rate[LFID_RATES];
    uint32_t since, fall; /* after the last rising edge, us */
    bool rising, fell;
} lfid_t;

void lfid_init(lfid_t *d);
/* One edge as plat_lf_edges() gives it, 125 kHz. True once a content came twice. */
bool lfid_edge(lfid_t *d, uint16_t edge, lfid_found_t *out);
/* there is Manchester that may still become one: listen on */
bool lfid_more(const lfid_t *d);

/* ---- the card ---- */

static inline bool card_is_id(const card_t *c)
{
    return c->kind == CARD_SID || c->kind == CARD_GID;
}

/* content that goes to a T5577 as it is (docs/WRITE.md) */
static inline bool card_is_t55_content(const card_t *c)
{
    return c->kind == CARD_T5577 || card_is_id(c);
}

static inline uint32_t lfid_words(const card_t *c)
{
    return c->t55[T55_PAGE0] >> 5 & 7u;
}

static inline const char *lfid_name(card_kind_t kind)
{
    return kind == CARD_SID ? "SID" : "GID";
}

uint32_t lfid_config(uint32_t periods, uint32_t n, bool mark);
/* into a cleared card */
void lfid_card(card_t *c, const lfid_found_t *f);
/* 4 * lfid_words() bytes, as sent; returns how many */
uint32_t lfid_bytes(const card_t *c, uint8_t out[LFID_BYTES]);
/* a T5577 whose content is SID or GID becomes that; false: it is not one */
bool lfid_from_t55(card_t *c);
bool lfid_t55_can(const card_t *c);
void lfid_new(card_t *c, card_kind_t kind);

/* edits: NULL, or why not; a refused value leaves the card as it was */
const char *lfid_set_data(card_t *c, const uint8_t *data, uint32_t n);
const char *lfid_set_length(card_t *c, uint32_t bytes);
const char *lfid_set_word(card_t *c, uint32_t i, uint32_t word);
const char *lfid_set_periods(card_t *c, uint32_t periods);

/* "SID C0DE1234.." of up to `most` bytes */
void lfid_short(const card_t *c, char *out, size_t size);

#endif

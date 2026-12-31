/* SPDX-License-Identifier: MIT */
/* The tag side of an Ultralight or NTAG after the selection: what it answers from the pages of a card in memory.
 * What a reader writes goes into it by card_nt_settle(). docs/SIMULATE.md */
#ifndef OK_APP_CARD_NT_H
#define OK_APP_CARD_NT_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"
#include "ntag.h"

#define CARD_NT_PAGES 256u /* a page number is a byte */
#define CARD_NT_FRAME 18u  /* the longest frame taken: the data of a COMPAT_WRITE with CRC_A */
#define CARD_NT_PUTS  16u  /* pages written that are not in the card yet; divides 256 */
#define CARD_NT_ITEMS (CARD_NT_PAGES + 3u) /* pages, and behind them the counters */

typedef enum {
    CARD_NT_SILENT, /* not a command of such a tag */
    CARD_NT_HALT,   /* HLTA */
    CARD_NT_NAK,    /* t->nak, 4 bits; the tag is no longer selected */
    CARD_NT_SHORT,  /* an answer that is not of pages: by card_nt_next() */
    CARD_NT_READ,   /* READ or FAST_READ: the same */
    CARD_NT_ACK,    /* the data of a COMPAT_WRITE come next. This and the next two: 4 bits, CARD_NT_YES */
    CARD_NT_SAME,   /* written what was there already */
    CARD_NT_WRITE   /* a page or counter is another now */
} card_nt_said_t;

#define CARD_NT_YES 0xAu

typedef struct {
    uint16_t item; /* a page, or CARD_NT_PAGES and the number of a counter */
    uint8_t data[4];
} card_nt_put_t;

typedef struct {
    card_t *c;
    const nt_info_t *info;
    /* all that bounds an access, taken at the start */
    uint32_t open[CARD_NT_PAGES / 32]; /* bit per page: known, or one that always reads as 00 */
    uint16_t pages;
    uint16_t pwd;          /* its page, the PACK behind it; pages: none */
    /* taken from the pages at the start, and again at a selection after a write */
    uint16_t first, closed; /* from here on only after the password: reading, writing; pages: none */
    uint8_t counters;      /* bit per counter that may be read */
    bool counters_pwd;     /* only after the password */
    bool cfg_locked;       /* CFG0 and CFG1 are not written */
    bool has_word;         /* the password is known */
    uint8_t word[4], pack[2];
    uint32_t lock, dyn;    /* the lock bytes in force; not known: all set */
    bool stale, selected;  /* written since they were taken; since the last frame */
    bool authed;
    uint8_t compat;        /* page of a COMPAT_WRITE whose data are to come, 0: none */
    uint8_t nak;
    /* the answer going out */
    uint16_t left, crc;    /* left: bytes, with CRC_A */
    uint8_t page, off;
    uint8_t few[4];        /* a counter, or the page */
    const uint8_t *from;   /* NULL: pages */
    card_nt_put_t put[CARD_NT_PUTS];
    volatile uint8_t puts, settled; /* counted on by the interrupt; by whoever settles */
    uint32_t touched[(CARD_NT_ITEMS + 31u) / 32]; /* bit per item changed since the start */
    uint16_t changed;      /* their number */
} card_nt_side_t;

/* a tag whose rules for writing are known */
bool card_nt_takes(const card_t *c);
/* c stays the caller's; false: no page of it is known */
bool card_nt_begin(card_nt_side_t *t, card_t *c);
void card_nt_selected(card_nt_side_t *t);
/* a frame of n bytes heard while selected, CRC_A included; not for REQA and WUPA */
card_nt_said_t card_nt_frame(card_nt_side_t *t, const uint8_t *rx, uint32_t n);
/* the next bytes of the answer, at most `most`; CRC_A comes last. 0: all given */
uint32_t card_nt_next(card_nt_side_t *t, uint8_t *to, uint32_t most);
/* the oldest written page goes into the card, whole for everything in the interrupt. false: none waits */
bool card_nt_settle(card_nt_side_t *t);

#endif

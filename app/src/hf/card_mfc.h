/* SPDX-License-Identifier: MIT */
/* The card side of a Mifare Classic after the selection: login, the encrypted session, READ, WRITE and the value blocks,
 * with the sectors of a card in memory. What a reader writes waits in put[] until card_mfc_settle(). docs/SIMULATE.md */
#ifndef OK_APP_CARD_MFC_H
#define OK_APP_CARD_MFC_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"
#include "crypto1.h"

#define CARD_MFC_FRAME 18u /* the longest frame: the data of a WRITE */
#define CARD_MFC_TX    21u /* 18 bytes of 9 bits */
#define CARD_MFC_AHEAD 23u /* key stream: a READ and its answer, 176 bits, from the middle of a byte */
#define CARD_MFC_PUTS  8u  /* blocks that wait, a power of 2 */

typedef enum {
    CARD_MFC_SILENT, /* not understood; the card is no longer selected */
    CARD_MFC_WRONG,  /* the same after a login that failed */
    CARD_MFC_HALT,   /* HLTA */
    CARD_MFC_NAK,    /* a refusal in the answer; no longer selected */
    CARD_MFC_NUMBER, /* a login begins: the card's number */
    CARD_MFC_LOGIN,  /* the reader has the key: the last answer of the login */
    CARD_MFC_READ,   /* a block */
    CARD_MFC_ACK,    /* a WRITE or a value command is allowed, its data come next */
    CARD_MFC_SAME,   /* a WRITE or TRANSFER of what the block held already */
    CARD_MFC_WRITE,  /* the block is another now */
    CARD_MFC_VALUE   /* the operand of a value command taken: no answer, the session goes on */
} card_mfc_said_t;

typedef struct {
    uint8_t data[CARD_MFC_TX], len;
    uint8_t bits; /* in the last byte, 0: 8 */
    bool raw;     /* the parity bits are in data, 9 bits a byte */
} card_mfc_answer_t;

typedef struct {
    uint8_t block, data[16];
    uint16_t known; /* bit per byte; the others stay as they are in the card */
} card_mfc_put_t;

typedef struct {
    card_t *c;
    uint8_t uid[4], last; /* last: block; taken at the start as all that bounds an access */
    uint8_t state;
    uint8_t sector, slot; /* of the login */
    uint8_t cond[4];      /* access conditions at the login */
    bool barred;          /* nothing may be done with it */
    uint8_t target;       /* block of the WRITE or value command */
    uint16_t mask;        /* its bytes that change */
    uint8_t op;           /* the value command */
    bool loaded;          /* the transfer buffer: */
    uint8_t adr;
    int32_t value;
    bool key;             /* its bytes are known */
    uint8_t fed;          /* bytes of uid ^ nt already in the cipher */
    uint8_t made, off;    /* bytes of ks; bits of the first one that are used up, 0 or 4 */
    uint32_t nt, next;    /* the card's number; the next login's */
    crypto1_t cipher;     /* behind ks[made - 1] */
    uint8_t ks[CARD_MFC_AHEAD];
    card_mfc_put_t put[CARD_MFC_PUTS];
    volatile uint8_t puts, settled; /* counted on by the interrupt; by whoever settles */
    uint8_t touched[32];            /* bit per block changed since the start */
    uint16_t changed;               /* their number */
} card_mfc_side_t;

/* a sector of it can be opened and read; a key B that is data in its trailer opens but reads nothing */
bool card_mfc_any(const card_t *c);
/* c stays the caller's; seed: for the card's numbers. false: no key of it is known */
bool card_mfc_begin(card_mfc_side_t *t, card_t *c, uint32_t seed);
void card_mfc_selected(card_mfc_side_t *t);
/* a frame of n bytes heard while selected, its CRC_A included; not for REQA and WUPA */
card_mfc_said_t card_mfc_frame(card_mfc_side_t *t, const uint8_t *rx, uint32_t n, card_mfc_answer_t *a);
/* a byte of key stream ahead of its need, for whenever there is time */
void card_mfc_ahead(card_mfc_side_t *t);
/* the oldest written block goes into the card, whole for everything in the interrupt. false: none waits */
bool card_mfc_settle(card_mfc_side_t *t);

#endif

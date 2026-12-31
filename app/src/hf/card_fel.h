/* SPDX-License-Identifier: MIT */
/* The card side of FeliCa for a card in memory: its numbers, its services and its open blocks, for reading and writing.
 * docs/SIMULATE.md */
#ifndef OK_APP_CARD_FEL_H
#define OK_APP_CARD_FEL_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

#define CARD_FEL_PACKET  19u /* the longest beginning of an answer; the rest: card_fel_next() */
#define CARD_FEL_COMMAND 63u /* the longest command: with LEN it fills the FIFO */
#define CARD_FEL_BLOCKS  15u /* in one answer: LEN is a byte */
#define CARD_FEL_PUTS    16u /* blocks written that are not in the card yet; divides 256 */
/* from the command seen to Transmit; tick and chip add 54 to 82, measured */
#define CARD_FEL_SLOT0_US 2390u /* a Polling: the first time slot is 2417 to 3625 after it */
#define CARD_FEL_SOON_US  300u  /* the others */

typedef struct {
    uint8_t block, twin; /* where in the card's data[]; the same block under the other service, or CARD_FEL_ALONE */
    uint8_t data[16];
} card_fel_put_t;
#define CARD_FEL_ALONE 0xFFu

typedef struct {
    card_t *c; /* its blocks and table of services; all else is copied */
    uint8_t idm[FEL_SYSTEMS][FEL_ID], pmm[FEL_ID];
    uint16_t sys[FEL_SYSTEMS];
    uint8_t systems; /* 0: the code of its one system is not known */
    bool lite;
    uint8_t services; /* this and room bound every access */
    uint16_t room;    /* blocks in front of the table */
    uint8_t order[FEL_SERVICES]; /* the services by system and code */
    /* Lite-S, from MC */
    uint16_t rw, restricted; /* bit per block 0 to 0E, 15: MC itself; only after authentication */
    bool system_rw, key_rw;  /* 82, 84 and with them 86 to 88; 86 and 87 */
    bool mc;                 /* it is known */
    uint16_t by_login, by_mac; /* written only after authentication; only with MAC_A */
    /* what the reader wrote: the interrupt adds, card_fel_settle() takes */
    card_fel_put_t put[CARD_FEL_PUTS];
    volatile uint8_t puts, settled;
    uint16_t changed;                 /* different blocks; WCNT does not count */
    uint32_t touched[FEL_BLOCKS / 32];
} card_fel_side_t;

typedef enum {
    CARD_FEL_SILENT,  /* not for this card, or its length is wrong */
    CARD_FEL_OTHER,   /* a command that is not simulated */
    CARD_FEL_POLLED,  /* answer to a Polling */
    CARD_FEL_ANSWER,  /* to another command */
    CARD_FEL_READ,    /* blocks */
    CARD_FEL_REFUSED, /* a read or write: status flags only */
    CARD_FEL_WRITE,   /* taken, the card changes */
    CARD_FEL_SAME     /* taken, it holds that already */
} card_fel_said_t;

typedef struct {
    uint8_t data[CARD_FEL_PACKET]; /* the packet's beginning, without LEN */
    uint8_t head, len;             /* bytes in data; of the packet */
    uint16_t after_us;
    uint16_t at;                   /* bytes given by card_fel_next(), LEN is the first */
    uint8_t block[CARD_FEL_BLOCKS]; /* CARD_FEL_READ: where they are in the card's data[] */
    uint8_t now[16];               /* the one going out */
    uint32_t nodes;                /* Request Service: bit per node that exists */
} card_fel_answer_t;

/* a reader may write to a block of it */
bool card_fel_takes(const card_t *c);
/* c stays the caller's and must not go away; only blocks and services are looked up in it later */
void card_fel_begin(card_fel_side_t *t, card_t *c);
/* a packet of n bytes, without LEN and CRC; only its first CARD_FEL_COMMAND bytes need be there */
card_fel_said_t card_fel_packet(card_fel_side_t *t, const uint8_t *p, uint32_t n, card_fel_answer_t *a);
/* the next bytes of the answer, LEN first, at most `most`. Fewer: the end, or a block is gone from the card */
uint32_t card_fel_next(const card_fel_side_t *t, card_fel_answer_t *a, uint8_t *to, uint32_t most);
/* the oldest block written goes into the card; false: none waits */
bool card_fel_settle(card_fel_side_t *t);

static inline bool card_fel_left(const card_fel_answer_t *a)
{
    return a->at <= a->len;
}

#endif

/* SPDX-License-Identifier: MIT */
/* A card as a text file (docs/SAVE.md), a Flipper Zero one where it has that kind; written and read
 * a piece at a time. */
#ifndef OK_APP_CARDFILE_H
#define OK_APP_CARDFILE_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

#define CARDFILE_LINE 128u /* a signature is the longest */
#define CARDFILE_MAX  65536u /* bytes; a larger file is not a card */

typedef enum {
    CARDFILE_UNKNOWN, CARDFILE_MINI, CARDFILE_1K, CARDFILE_4K, CARDFILE_14443A, CARDFILE_EM4100,
    CARDFILE_HID, CARDFILE_FDXB, CARDFILE_T5577, CARDFILE_NTAG, CARDFILE_SID, CARDFILE_GID, CARDFILE_NSC,
    CARDFILE_FELICA, CARDFILE_KINDS
} cardfile_kind_t;

/* by the extension; false and true of a bool give the first two */
typedef enum { FILE_NFC, FILE_RFID, FILE_T55 } cardfile_format_t;

/* ".nfc", ".rfid" or ".t55"; NULL if this card cannot be saved */
const char *cardfile_ext(const card_t *c);
/* line i with its line end; returns its length, 0 past the last one */
uint32_t cardfile_line(const card_t *c, uint32_t i, char out[CARDFILE_LINE]);

typedef struct {
    card_t *card;
    const char *error;
    bool skip, start;
    bool ours, open, closed, noted; /* OpenKey comments: any, first and end line, "as read" */
    uint8_t format; /* cardfile_format_t */
    uint8_t len, stage, version, device, mc, ok_type, periods;
    uint8_t key, data_len, data[11]; /* of a .rfid */
    uint8_t id, bytes;              /* card_kind_t of a SID or GID file, else 0; its length */
    uint16_t khz; /* of an EM4100, 0: the file does not say */
    uint32_t have;          /* bit per line that was there */
    uint8_t blocks[256 / 8]; /* bit per block that was there, or page */
    /* of an Ultralight or NTAG */
    uint16_t nt_got, nt_total, nt_read;
    bool nt_typed; /* the type is named by a comment */
    uint8_t nt_unknown[256 / 8];
    /* of a FeliCa card: blocks so far, and of the service being filled; that service */
    uint16_t fel_used, fel_got;
    uint8_t fel_at;
    bool fel_services;
    char line[CARDFILE_LINE];
} cardfile_t;

/* into is cleared and filled; it is a card only if cardfile_end() says NULL */
void cardfile_begin(cardfile_t *p, card_t *into, cardfile_format_t format);
bool cardfile_feed(cardfile_t *p, const uint8_t *data, uint32_t n); /* false: refused */
const char *cardfile_end(cardfile_t *p);                            /* NULL, or why not */

/* what the first bytes of a file say, for the list; 2K and 18 sectors are told at the end: 4K, 1K */
cardfile_kind_t cardfile_peek(const uint8_t *head, uint32_t n, cardfile_format_t format);
const char *cardfile_kind_name(cardfile_kind_t k);
/* the UID or IDm in the first bytes of a .nfc file; its length, 0: none */
uint32_t cardfile_uid(const uint8_t *head, uint32_t n, uint8_t uid[ISO_UID_MAX]);

#endif

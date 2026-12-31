/* SPDX-License-Identifier: MIT */
/* A FeliCa Standard card and a FeliCa Lite-S behind the fake chip, from docs/spec/felica.md. */
#ifndef FAKE_FELICA_H
#define FAKE_FELICA_H

#include <stdbool.h>
#include <stdint.h>

#include "card_fel.h"

#define FAKE_FEL_SERVICES 200u
#define FAKE_FEL_SYSTEMS  3u

enum { FAKE_FEL_STANDARD, FAKE_FEL_LITE_S };

typedef struct {
    uint16_t code;   /* attribute: odd needs no key */
    uint8_t system;
    uint16_t blocks; /* their bytes: fake_fel_byte() */
} fake_fel_service_t;

typedef struct {
    card_fel_side_t *imitated; /* instead of all below but present and side: the app's own card side */
    /* told each command to it and its answer, LEN first; len 0: none */
    void (*told)(const uint8_t *tx, uint32_t n, const uint8_t *answer, uint32_t len);
    bool present;
    uint32_t side;
    uint8_t kind;
    uint8_t idm[8], pmm[8];
    bool only212;      /* a FeliCa Lite: no answer at 424 */
    bool crc_in_fifo;  /* the 2 CRC bytes stay behind the packet */
    uint8_t mod_low, mod_high; /* answers only with 29 in this range; high 0: any */
    /* Standard */
    uint8_t systems;
    uint16_t sys[FAKE_FEL_SYSTEMS];
    uint8_t services;
    fake_fel_service_t service[FAKE_FEL_SERVICES];
    uint8_t locked_status; /* status 2 of a read of a service with a key, 0: A5 */
    /* Lite-S: blocks by number */
    uint8_t lite[0xA1][16];
    int away_after;    /* so many FeliCa frames, then it is gone; -1 never */
    uint32_t back_ms;  /* and back after this, 0 never */
    uint32_t refuse;   /* so many writes get 01 A9 and change nothing */
    uint32_t lose;     /* so many writes are taken, their answer is lost */
    /* what happened */
    uint32_t frames, polls, reads, writes, scans, responses;
    uint16_t written;  /* bit per block 00..0E */
    uint32_t violations;
} fake_fel_t;

extern fake_fel_t fake_fel;

void fake_fel_reset(void);
/* a Standard card on the back: system 0003 with an open service 090F (5 blocks) and a locked 1008 (3), system
 * FE00 with an open 1A8B (2 blocks) */
void fake_felica_standard(void);
/* a Standard card of three systems, 0003, FE00 and 86A7, with so many services among them, in the order of the scan;
 * every fourth from the first on is open and has so many blocks, the others 1 behind a key */
void fake_felica_many(uint32_t services, uint32_t blocks);
/* a factory-fresh Lite-S on the back, S_PAD blocks of test data */
void fake_felica_lite(void);
uint8_t fake_fel_byte(uint32_t service, uint32_t block, uint32_t i);
/* a frame of FeliCa framing on reader r: the answer, LEN first, into out; 0: none. From the end of sending:
 * start_us to its sync, end_us to its end */
uint32_t fake_fel_frame(uint32_t r, const uint8_t *tx, uint32_t n, const uint8_t *reg, uint64_t field_since,
                        uint8_t *out, uint32_t *start_us, uint32_t *end_us);

#endif

/* SPDX-License-Identifier: MIT */
/* "Capture keys": record a reader's Mifare Classic logins while the unit acts as a card, so a PC
 * can recover the reader's key (docs/KEYS.md, docs/spec/card_mode.md). This module keeps the
 * session and makes the card numbers; the 13.56 MHz card side (SIMULATE) drives it and sends what
 * capture_after_select() returns. No chip registers here, so the PC tests exercise it. */
#ifndef OK_APP_CAPTURE_H
#define OK_APP_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

#define CAPTURE_MAX    8u /* logins a session, then it is full */
#define CAPTURE_ANSWER 8u /* {nr}{ar} the reader sends after the number */

typedef struct {
    uint8_t cmd[2];                 /* the login as received: 60 or 61, and the block */
    uint8_t nt[4];                  /* the card number sent in clear, on air */
    uint8_t answer[CAPTURE_ANSWER]; /* {nr} then {ar}, on air */
} capture_login_t;

/* what the card side should do with the frame it just handed in */
typedef enum {
    CAPTURE_WAIT,  /* send nothing; keep waiting for a login after the select */
    CAPTURE_NONCE, /* send the 4 nt bytes in clear, then expect CAPTURE_ANSWER bytes */
} capture_reply_t;

/* Start a session. uid: the 4 bytes shown to the reader. seed: starts the number generator (the
 * unit's SysTick on hardware, a fixed value in the tests). Any earlier logins are dropped. */
void capture_begin(const uint8_t uid[4], uint32_t seed);
void capture_end(void);
bool capture_active(void);
uint32_t capture_count(void);
const capture_login_t *capture_login(uint32_t i); /* i < capture_count() */
const uint8_t *capture_uid(void);                 /* 4 bytes */

/* The card side hands each reader frame after the select here. A login (60 or 61 and a block) fills
 * nt_out with a fresh card number on air and returns CAPTURE_NONCE; its two command bytes are kept
 * and the module now waits for the answer. The chip strips the CRC, so two bytes come in; a caller
 * that keeps the CRC (four bytes) has it checked here. Anything else, or a full or ended session,
 * returns CAPTURE_WAIT and sends nothing. The number must go on air within about 80 us of the frame
 * (docs/spec/card_mode.md section 4). */
capture_reply_t capture_after_select(const uint8_t *rx, uint32_t n, uint8_t nt_out[4]);

/* The CAPTURE_ANSWER bytes that followed a number ({nr}{ar}, parity errors ignored). Stores the
 * login with the number and command bytes of the last capture_after_select(). Returns true when
 * the session is now full. Does nothing unless the last call returned CAPTURE_NONCE. */
bool capture_reader_answer(const uint8_t rx[CAPTURE_ANSWER]);

/* True when reader 1 has card mode (so it can answer a reader): the page and the command refuse to
 * start while it is false. */
bool capture_card_side_ready(void);

#endif

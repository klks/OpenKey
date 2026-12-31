/* SPDX-License-Identifier: MIT */
/* Shared by the parts of this suite. */
#ifndef FAKE_RF_INT_H
#define FAKE_RF_INT_H

#include "em4100.h"
#include "fake_cm.h"
#include "fake_rf.h"
#include "fake_nt.h"
#include "em4305.h"
#include "fake_nsc.h"
#include "fake_felica.h"
#include "id82.h"
#include "t5577.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto1.h"
#include "fake_plat.h"
#include "plat.h"

enum { IDLE, READY, ACTIVE, AUTH, LOGIN_HALF, HALTED, WOKE, OPEN /* a Gen1a after 40, 43 */, DEAF /* until the field has been off */,
       WOKE20, WAITS /* a PFUID after E0 00: nothing may follow */,
       SWREAD /* a PFUID whose settings were read by E1 00 */, SEALING /* 16 bytes of settings are next */ };
#define HIDDEN_TARGET 256 /* the 16 bytes after A8 00 */

#define FAKE_ANSWER 256 /* more than the FIFO takes */

#define CARDS (1u + FAKE_OTHERS) /* 0: fake_card */

typedef struct {
    int state;
    uint32_t level;
    bool was_halted; /* falls back to HALTED, not IDLE */
} iso_state_t;

typedef struct {
    bool npd;
    uint8_t reg[64], fifo[64], answer[FAKE_ANSWER];
    uint32_t level, got;
    uint64_t field_since, done_at;
    uint64_t timer_at; /* started by hand (0C bit 6): the timer's interrupt then */
    uint8_t done_irq, done_error, done_bits;
    bool busy, login_ok;
} chip_t;

extern uint32_t noread_left, blind_left;
struct fake_hw_s {
    hts_write_t *w;
    bool running, held, restarted, pending, data;
    uint64_t due;
    uint16_t e[256];
    uint32_t n;
};
extern struct fake_hw_s hw;
struct fake_card_state_s {
    uint32_t sector, slot; /* of the login, card 0 */
    uint32_t back_at;
    bool away;
    int target;            /* block that waits for its 16 bytes, -1 none */
    uint32_t program_us;   /* before the last answer */
    crypto1_t cs;          /* a login with Crypto1 on the unit's side */
    bool soft;             /* AUTH by such a login */
    bool maker;            /* by the chip maker's key */
    uint32_t nt, inside;   /* the last number; logins inside since the one in clear */
    bool by80;             /* AUTH by the 80 login */
};
extern struct fake_card_state_s card_state;
extern iso_state_t iso[CARDS];
extern bool id82_open;
extern chip_t chip[2];
uint64_t now_us(void);
void spend(uint32_t us);
void violation(const char *what);
void trace(uint32_t r, const char *fmt, ...);
struct fake_lf_s {
    bool on;
    uint32_t khz;
    uint64_t on_at, off_at, next_at, last_at, half;
    uint64_t zero;          /* of the stream's half bit 0 */
    uint32_t words[8], n;   /* of a T5577: what it sends */
    uint32_t mark;          /* half bits of the terminator after them */
    uint64_t busy_until;    /* of a command that goes out */
    uint64_t safe_at;       /* a write frame and its programming: the field stays on until here */
    struct {
        uint64_t at;        /* programmed from here on, if the carrier stays on */
        uint32_t block, data;
        bool waiting;
    } program;
    uint32_t pos, rnd, pulse;
    bool level;
    /* FSK and biphase: where in the words, periods not yet used, and time since zero */
    uint32_t bit, spare, part, wave;
    uint64_t ns;
};
extern struct fake_lf_s lf;
uint32_t rnd(void);
uint32_t raw_frame(uint32_t r, const uint8_t *f, uint32_t n, uint8_t bits, chip_t *c);
uint32_t cards_frame(uint32_t r, const uint8_t *f, uint32_t n, uint8_t tx_bits, uint32_t align, uint8_t *out,
                     uint8_t *bits, uint8_t *err);
bool card_login(const uint8_t *f);
void card_field_off(void);
void card_cut(uint32_t r);
void coded_start(void);
void next_edge(void);
void regular(void);
void hts_advance(void);
void hts_as_card(void);
void programmed(void);
void em4305_regular(void);
bool em4305_biphase(void);
uint32_t t55_stream(uint16_t *e, uint32_t most, uint32_t until_us);

#endif

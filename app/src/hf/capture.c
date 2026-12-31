/* SPDX-License-Identifier: MIT */
#include "capture.h"

#include <string.h>

#include "cardmode.h"
#include "crypto1.h"
#include "iso14443a.h"

/* A known number on the 16-bit register (docs/spec/attacks.md section 2); the generator starts
 * here, offset by the seed, and steps on for each login. Every number it makes stays on the
 * register, so a reader that checks for a genuine Mifare number is satisfied. The maker's
 * firmware instead sent the SysTick count, whose last byte on air is always 00 (card_mode.md 4). */
#define NONCE_BASE 0x01200145u
#define NONCE_STEP 7u /* steps between one login's number and the next */

static struct {
    bool active;
    uint8_t uid[4];
    uint32_t nonce;      /* next number to send, on the register */
    bool pending;        /* a number went out; the answer is awaited */
    uint8_t cmd[2], nt[4];
    uint32_t count;
    capture_login_t login[CAPTURE_MAX];
} s;

static void put_be(uint8_t out[4], uint32_t v)
{
    out[0] = (uint8_t)(v >> 24);
    out[1] = (uint8_t)(v >> 16);
    out[2] = (uint8_t)(v >> 8);
    out[3] = (uint8_t)v;
}

void capture_begin(const uint8_t uid[4], uint32_t seed)
{
    memset(&s, 0, sizeof s);
    s.active = true;
    memcpy(s.uid, uid, 4);
    s.nonce = prng_next(NONCE_BASE, seed); /* a number on the register, where the seed puts it */
}

void capture_end(void)
{
    s.active = false;
    s.pending = false;
}

bool capture_active(void)
{
    return s.active;
}

uint32_t capture_count(void)
{
    return s.count;
}

const capture_login_t *capture_login(uint32_t i)
{
    return &s.login[i];
}

const uint8_t *capture_uid(void)
{
    return s.uid;
}

capture_reply_t capture_after_select(const uint8_t *rx, uint32_t n, uint8_t nt_out[4])
{
    /* The chip checks and strips the CRC (its RxMode keeps CRC on after the select), so the card
     * side hands in the two command bytes; a caller that keeps the CRC (four bytes) gets it checked. */
    if (!s.active || s.count >= CAPTURE_MAX || n < 2 || (rx[0] != 0x60 && rx[0] != 0x61))
        return CAPTURE_WAIT;
    if (n >= 4 && !iso_crc_ok(rx, n))
        return CAPTURE_WAIT;
    s.cmd[0] = rx[0];
    s.cmd[1] = rx[1];
    put_be(s.nt, s.nonce);
    memcpy(nt_out, s.nt, 4);
    s.nonce = prng_next(s.nonce, NONCE_STEP);
    s.pending = true;
    return CAPTURE_NONCE;
}

bool capture_reader_answer(const uint8_t rx[CAPTURE_ANSWER])
{
    if (s.pending && s.count < CAPTURE_MAX) {
        capture_login_t *l = &s.login[s.count++];
        memcpy(l->cmd, s.cmd, 2);
        memcpy(l->nt, s.nt, 4);
        memcpy(l->answer, rx, CAPTURE_ANSWER);
    }
    s.pending = false;
    return s.count >= CAPTURE_MAX;
}

bool capture_card_side_ready(void)
{
    return cm_known() == CM_YES; /* reader 1 answers a reader only if it has card mode */
}

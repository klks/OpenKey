/* SPDX-License-Identifier: MIT */
/* The own field stays off: register 14 is never written. */
#include "cardmode.h"

#include <string.h>

#include "capture.h"
#include "card_a.h"
#include "card_fel.h"
#include "card_mfc.h"
#include "card_nt.h"
#include "fm17580.h"
#include "plat.h"

enum {
    R_COMMAND = 0x01, R_COM_IEN = 0x02, R_DIV_IEN = 0x03, R_COM_IRQ = 0x04, R_DIV_IRQ = 0x05, R_ERROR = 0x06,
    R_FIFO = 0x09, R_LEVEL = 0x0A, R_WATER = 0x0B, R_CONTROL = 0x0C, R_FRAMING = 0x0D, R_EXT = 0x0F, R_MODE = 0x11,
    R_TX_MODE = 0x12, R_RX_MODE = 0x13, R_RX_THRESHOLD = 0x18, R_DEMOD = 0x19, R_MILLER = 0x1C, R_MANUAL = 0x1D, R_LOAD = 0x23, R_PHASE = 0x25,
    R_RF_CFG = 0x26
};

enum { C_IDLE = 0x00, C_TRANSMIT = 0x04, C_RECEIVE = 0x08, C_SOFT_RESET = 0x0F };

#define FLUSH       0x80u
#define RX_CRC      0x80u /* of 13 */
#define NO_PARITY   0x10u /* of 1D: the parity bits sent are data */
#define TX_FELICA   0x12u /* of 12: 212 kbit/s, no CRC */
#define FELICA_CRC  0x92u /* of 12 and 13: the same with CRC */
#define ERR_FATAL   0x15u /* of 06: BufferOvfl, CRCErr, ProtocolErr; CollErr is always set at 212 */
#define EXT_READY   0x02u
#define READY_READS 64u   /* step 6: an FM17550 is ready at the first, an FM17580 never */
#define KEEP        10u   /* bytes of a frame looked at; a select has 7 */
#define BURST       (3u * NSC_FRAME)
#define SEND_TICKS  (5000u / CM_TICK_US)  /* a Transmit that does not end, or its last piece: 4.1 ms */
#define PIECE       8u    /* bytes of a long answer a tick; the first ones before Transmit */
#define FIRST       4u    /* bytes of an encrypted answer before Transmit */
#define FULL_ENOUGH 40u   /* in the FIFO: 3.4 ms on air, 1.5 at 212 kbit/s */
#define KEEP_CARD   18u   /* the same where a card is served */
#define KEEP_FELICA (1u + CARD_FEL_COMMAND)
#define FOUR_BITS   4u    /* a refusal, an ACK */
#define QUIET_TICKS (10000u / CM_TICK_US) /* nothing heard so long: as after the field went off */
#define DETECT_POLLS 20000u               /* cm_detect()'s cap, in case the time stands still */

/* the probe of cm_want() */
enum { W_NONE, W_ASKED, W_RESET, W_BOOT };

static cm_known_t known;
static struct {
    uint8_t step;
    uint32_t t;
} want;

const fel_receive_t cm_fel_rx = {0x85, 0x61, 0x92, 0x55};

enum { SERVE_NONE, SERVE_NT, SERVE_MFC };
enum { R_NONE, R_CARD, R_NSC, R_FELICA, R_LISTEN };

/* the interrupt's */
static struct {
    uint8_t run; /* R_*: whose the union is */
    card_a_t a;
    bool sending, crc; /* crc: 13 has it */
    bool capturing;    /* record a reader's logins (docs/KEYS.md), not plain simulate */
    bool await;        /* a number went out; the reader's 8-byte answer is expected next */
    uint32_t wait, quiet;
    uint8_t serving;   /* SERVE_*: what is answered after the selection */
    bool nak;          /* 0D has the bits of the last byte going out */
    bool no_parity;    /* what 1D has */
    union {
        card_nt_side_t nt; /* SERVE_NT; nt.left: bytes of the answer not yet in the FIFO */
        card_mfc_side_t mfc; /* SERVE_MFC */
        uint8_t burst[BURST];
        struct {
            card_fel_side_t card;
            card_fel_answer_t answer;
            bool ready;          /* the answer's beginning is in the FIFO, due after_us from seen */
            uint16_t seen;
        } fel;
        struct {
            cm_listen_t log;
            uint16_t at;         /* the microseconds counted so far, and since the last frame */
            uint32_t since;
        } ear;
    };
} k;
static volatile cm_counts_t cnt;
static volatile bool aside; /* cm_card_aside() */

static void put(uint8_t reg, uint8_t value)
{
    uint8_t tx[2] = {(uint8_t)(reg << 1), value}, rx[2];

    plat_rf_spi(CM_READER, tx, rx, 2);
}

static uint8_t get(uint8_t reg)
{
    uint8_t tx[2] = {(uint8_t)((reg << 1) | 0x80), 0}, rx[2];

    plat_rf_spi(CM_READER, tx, rx, 2);
    return rx[1];
}

static void fifo_put(const uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + BURST], rx[1 + BURST];

    tx[0] = R_FIFO << 1;
    memcpy(tx + 1, data, n);
    plat_rf_spi(CM_READER, tx, rx, n + 1);
}

static void fifo_get(uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + CM_LISTEN_DATA], rx[1 + CM_LISTEN_DATA];

    memset(tx, (R_FIFO << 1) | 0x80, n);
    tx[n] = 0;
    plat_rf_spi(CM_READER, tx, rx, n + 1);
    memcpy(data, rx + 1, n);
}

void cm_init(void)
{
    known = CM_UNKNOWN;
    want.step = W_NONE;
    memset((void *)&cnt, 0, sizeof cnt);
}

cm_known_t cm_known(void)
{
    return known;
}

/* steps 2 to 6 of section 3 */
static bool ready(void)
{
    put(R_COMMAND, C_SOFT_RESET);
    put(R_TX_MODE, 0x00);
    put(R_RX_MODE, 0x00);
    put(R_EXT, 0x59);
    put(R_EXT, 0xC2);
    for (uint32_t i = 0; i < READY_READS; i++) {
        put(R_EXT, 0x99);
        if (get(R_EXT) & EXT_READY)
            return true;
    }
    return false;
}

bool cm_probe(void)
{
    bool yes = ready();

    put(R_COMMAND, C_SOFT_RESET);
    known = yes ? CM_YES : CM_NO;
    return yes;
}

void cm_want(void)
{
    if (known == CM_UNKNOWN && want.step == W_NONE)
        want.step = W_ASKED;
}

void cm_step(uint32_t now, bool free)
{
    if (want.step == W_NONE)
        return;
    if (known != CM_UNKNOWN) {
        want.step = W_NONE;
        return;
    }
    if (!free) { /* whatever took the readers resets them itself */
        want.step = W_ASKED;
        return;
    }
    if (want.step == W_ASKED) {
        fm_power(CM_READER, false);
        want.t = now;
        want.step = W_RESET;
    } else if (want.step == W_RESET) {
        if (now - want.t >= FM_RESET_MS) {
            fm_power(CM_READER, true);
            want.t = now;
            want.step = W_BOOT;
        }
    } else {
        fm_boot_t b = fm_boot_step(CM_READER, now, want.t, NULL);
        if (b == FM_BOOTING)
            return;
        if (b == FM_UP)
            cm_probe();
        fm_power(CM_READER, false);
        want.step = W_NONE; /* no chip: not known, asked again by the next cm_want() */
    }
}

void cm_stop(void)
{
    if (want.step > W_ASKED)
        fm_power(CM_READER, false);
    want.step = W_NONE;
}

/* The boot of reading_check.c's T_BOOT in one go, for a bare "capture start" where no round has run
 * cm_want()/cm_step() yet. Each poll reads a register, so the main-loop clock moves on. */
void cm_detect(void)
{
    uint32_t start;

    if (known != CM_UNKNOWN)
        return;
    fm_power(CM_READER, true);
    start = plat_millis();
    for (uint32_t n = 0; n < DETECT_POLLS && plat_millis() - start < FM_BOOT_LIMIT_MS; n++) {
        uint8_t v = fm_version(CM_READER);
        if (plat_millis() - start >= FM_BOOT_MS && v != 0x00 && v != 0xFF && fm_fifo_test(CM_READER)) {
            cm_probe(); /* sets CM_YES or CM_NO; a soft reset at the end */
            break;
        }
    }
    fm_power(CM_READER, false);
}

bool cm_setup(void)
{
    static const uint8_t regs[][2] = {
        {R_RX_THRESHOLD, 0x85}, {R_DEMOD, 0x61}, {R_MILLER, 0x92}, {R_LOAD, 0x2F},
        {R_PHASE, 0x87},        {R_RF_CFG, 0x55}, {R_WATER, 0x20}, {R_COM_IEN, 0xAA},
        {R_DIV_IEN, 0x80},
    };

    if (!ready()) {
        put(R_COMMAND, C_SOFT_RESET);
        known = CM_NO;
        return false;
    }
    known = CM_YES;
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(regs[i][0], regs[i][1]);
    put(R_MODE, get(R_MODE) & (uint8_t)~0x04u);
    put(R_CONTROL, get(R_CONTROL) & (uint8_t)~0x10u); /* the card side */
    put(R_COM_IEN, 0x80);
    put(R_DIV_IEN, 0x80);
    put(R_COM_IRQ, 0x7F);
    put(R_DIV_IRQ, 0x7F);
    put(R_COMMAND, C_IDLE);
    put(R_LEVEL, FLUSH);
    return true;
}

static void listen(void)
{
    put(R_LEVEL, FLUSH);
    put(R_COMMAND, C_RECEIVE);
}

static void no_parity(bool on)
{
    if (k.no_parity != on)
        put(R_MANUAL, on ? NO_PARITY : 0x00);
    k.no_parity = on;
}

/* the next frame with or without CRC_A, as the card's state wants */
static void listen_again(void)
{
    no_parity(false); /* encrypted frames come whole, with a parity error */
    if (k.a.crc != k.crc) {
        k.crc = k.a.crc;
        put(R_RX_MODE, k.crc ? RX_CRC : 0x00);
    }
    listen();
}

/* the rest of a long answer follows; false: it cannot */
static bool feed(void)
{
    uint32_t level = get(R_LEVEL) & 0x7F;

    if (!level || ++k.wait >= SEND_TICKS)
        return false;
    if (level <= FULL_ENOUGH) {
        uint8_t tx[PIECE];
        uint32_t n = k.run == R_FELICA ? card_fel_next(&k.fel.card, &k.fel.answer, tx, PIECE) : card_nt_next(&k.nt, tx, PIECE);
        if (n)
            fifo_put(tx, n);
        k.wait = 0;
    }
    return true;
}

/* a frame while a tag with pages is selected: the answer's first bytes */
static uint32_t pages_frame(const uint8_t *rx, uint32_t n, uint8_t tx[PIECE])
{
    switch (card_nt_frame(&k.nt, rx, n)) {
    case CARD_NT_HALT:
        return card_a_frame(&k.a, rx, 2, tx);
    case CARD_NT_NAK:
        card_a_fall_back(&k.a);
        tx[0] = k.nt.nak;
        k.nak = true;
        put(R_FRAMING, FOUR_BITS);
        cnt.refused++;
        return 1;
    case CARD_NT_WRITE:
        cnt.changes++;
        cnt.changed = k.nt.changed; /* fall through */
    case CARD_NT_SAME:
        cnt.writes++; /* fall through */
    case CARD_NT_ACK:
        tx[0] = CARD_NT_YES;
        k.nak = true;
        put(R_FRAMING, FOUR_BITS);
        return 1;
    case CARD_NT_READ:
        cnt.reads++;
        return card_nt_next(&k.nt, tx, PIECE);
    case CARD_NT_SHORT:
        return card_nt_next(&k.nt, tx, PIECE);
    default:
        return card_a_fall_back(&k.a);
    }
}

static void answered(uint16_t seen, volatile uint32_t *longest)
{
    uint32_t us = (uint16_t)(plat_hf_us() - seen);

    if (us > *longest)
        *longest = us;
    cnt.answers++;
    k.sending = true;
    k.wait = 0;
}

/* the oldest block or page a reader wrote */
static bool settle_one(void)
{
    if (k.run == R_FELICA)
        return card_fel_settle(&k.fel.card);
    if (k.run != R_CARD)
        return false;
    return k.serving == SERVE_MFC ? card_mfc_settle(&k.mfc) : k.serving == SERVE_NT && card_nt_settle(&k.nt);
}

/* a tick with nothing else to do */
static void spare(void)
{
    if (!(aside && settle_one()) && k.serving == SERVE_MFC)
        card_mfc_ahead(&k.mfc);
}

/* a frame while a Mifare Classic is selected, but no REQA or WUPA */
static void mfc_frame(uint16_t seen, const uint8_t rx[CARD_MFC_FRAME], uint32_t n)
{
    card_mfc_answer_t a;
    uint8_t none[CARD_A_TX];
    bool left = n > CARD_MFC_FRAME; /* in the FIFO */

    switch (card_mfc_frame(&k.mfc, rx, n, &a)) {
    case CARD_MFC_NUMBER:
        break;
    case CARD_MFC_LOGIN:
        cnt.logins++;
        break;
    case CARD_MFC_READ:
        cnt.reads++;
        break;
    case CARD_MFC_ACK:
        break;
    case CARD_MFC_WRITE:
        cnt.changes++;
        cnt.changed = k.mfc.changed; /* fall through */
    case CARD_MFC_SAME:
        cnt.writes++;
        break;
    case CARD_MFC_NAK:
        cnt.refused++;
        card_a_fall_back(&k.a);
        break;
    case CARD_MFC_HALT:
        card_a_frame(&k.a, (const uint8_t[]){0x50, 0x00}, 2, none);
        listen_again();
        return;
    case CARD_MFC_VALUE:
        listen_again();
        return;
    case CARD_MFC_WRONG:
        cnt.wrong++; /* fall through */
    default:
        card_a_fall_back(&k.a);
        listen_again();
        return;
    }
    no_parity(a.raw);
    k.nak = a.bits;
    if (a.bits)
        put(R_FRAMING, a.bits);
    /* the rest while the first bytes go out, 0.3 ms */
    uint32_t first = a.len < FIRST ? a.len : FIRST;
    if (left)
        put(R_LEVEL, FLUSH);
    fifo_put(a.data, first);
    put(R_COMMAND, C_TRANSMIT);
    answered(seen, &cnt.slow_us);
    if (a.len > first)
        fifo_put(a.data + first, a.len - first);
}

static void card_tick(void)
{
    if (k.sending) {
        if (k.serving != SERVE_MFC && k.nt.left) {
            if (feed())
                return;
            k.nt.left = 0;
            k.wait = SEND_TICKS;
        } else if ((get(R_COMMAND) & 0x0F) == C_TRANSMIT && ++k.wait < SEND_TICKS) {
            spare();
            return;
        }
        if (k.wait >= SEND_TICKS) {
            put(R_COMMAND, C_IDLE);
            cnt.unsent++;
        }
        if (k.nak)
            put(R_FRAMING, 0);
        k.nak = k.sending = false;
        listen_again();
        return;
    }
    if ((get(R_COMMAND) & 0x0F) == C_RECEIVE) {
        if (++k.quiet == QUIET_TICKS) { /* a reader that walked off: forget any half login */
            if (k.serving && k.a.state == CARD_A_ACTIVE) { /* a phone pauses longer: only the halt is forgotten */
                k.a.halted = false;
                return;
            }
            k.await = false;
            card_a_field_off(&k.a);
            listen_again();
        } else {
            spare();
        }
        return;
    }
    /* from here to Transmit nothing that can wait */
    uint16_t seen = plat_hf_us();
    uint8_t rx[KEEP_CARD], tx[PIECE];
    uint32_t n = get(R_LEVEL) & 0x7F, keep = k.serving ? KEEP_CARD : KEEP, m = n < keep ? n : keep, len = 0;
    if (n) {
        fifo_get(rx, m);
        cnt.heard++;
        k.quiet = 0;
        if (k.await) { /* the reader's 8-byte {nr}{ar} after the number; no answer, wait for REQA */
            if (n == CAPTURE_ANSWER)
                capture_reader_answer(rx);
            k.await = false;
            card_a_field_off(&k.a);
            listen_again();
            return;
        }
        if (k.capturing && k.a.state == CARD_A_ACTIVE && n >= 2 && (rx[0] == 0x60 || rx[0] == 0x61)) {
            if (capture_after_select(rx, n, tx) == CAPTURE_NONCE) {
                len = 4;         /* the 4-byte number, no CRC (TX mode stays 00) */
                k.a.crc = false; /* the 8-byte answer comes with no CRC */
                k.await = true;
            } else { /* the session is full or ended: no answer */
                listen_again();
                return;
            }
        } else if (k.serving == SERVE_MFC && k.a.state == CARD_A_ACTIVE && n > 1) {
            mfc_frame(seen, rx, n);
            return;
        } else if (k.serving == SERVE_NT && k.a.state == CARD_A_ACTIVE && n > 1) {
            len = pages_frame(rx, n, tx);
        } else {
            len = card_a_frame(&k.a, rx, n, tx);
            if (k.serving && k.a.state == CARD_A_ACTIVE) { /* a REQA may come: the CRC is not left to the chip */
                k.a.crc = false;
                if (k.serving == SERVE_MFC)
                    card_mfc_selected(&k.mfc);
                else
                    card_nt_selected(&k.nt);
            }
        }
    }
    if (!len) {
        listen_again();
        return;
    }
    if (n > m)
        put(R_LEVEL, FLUSH); /* else it is empty already */
    fifo_put(tx, len);
    put(R_COMMAND, C_TRANSMIT);
    answered(seen, &cnt.react_us);
    cnt.selects = k.a.selects;
}

static bool card_start(const iso_id_t *id, card_t *c, bool capture)
{
    if (!card_a_begin(&k.a, id))
        return false;
    memset((void *)&cnt, 0, sizeof cnt);
    k.run = R_CARD;
    k.sending = k.crc = false;
    k.capturing = capture;
    k.await = k.nak = k.no_parity = false;
    k.serving = SERVE_NONE;
    if (c && c->kind == CARD_CLASSIC)
        k.serving = card_mfc_begin(&k.mfc, c, plat_millis()) ? SERVE_MFC : SERVE_NONE;
    else if (c && card_nt_begin(&k.nt, c))
        k.serving = SERVE_NT;
    if (k.serving != SERVE_MFC)
        k.nt.left = 0;
    k.quiet = 0;
    put(R_TX_MODE, 0x00);
    put(R_RX_MODE, 0x00);
    put(R_COM_IRQ, 0x7F);
    listen();
    plat_hf_tick_start(CM_TICK_US, card_tick);
    return true;
}

bool cm_card_start(const iso_id_t *id, card_t *c)
{
    return card_start(id, c, false);
}

/* like cm_card_start, but after the select it records the reader's logins (docs/KEYS.md) */
bool cm_capture_start(const iso_id_t *id)
{
    return card_start(id, NULL, true);
}

void cm_card_aside(bool on)
{
    aside = on;
}

uint32_t cm_settle(void)
{
    uint32_t n = cnt.changes; /* first: one that comes meanwhile is told the next time */

    while (settle_one()) {
    }
    return n;
}

static void nsc_tick(void)
{
    if ((get(R_COMMAND) & 0x0F) == C_TRANSMIT && ++k.wait < SEND_TICKS)
        return;
    if (k.wait >= SEND_TICKS)
        cnt.unsent++;
    put(R_COMMAND, C_IDLE);
    put(R_LEVEL, FLUSH);
    fifo_put(k.burst, BURST);
    put(R_COMMAND, C_TRANSMIT);
    cnt.bursts++;
    k.wait = 0;
}

void cm_nsc_start(const uint8_t frame[NSC_FRAME])
{
    k.run = R_NSC;
    for (uint32_t i = 0; i < 3; i++)
        memcpy(k.burst + i * NSC_FRAME, frame, NSC_FRAME);
    memset((void *)&cnt, 0, sizeof cnt);
    k.wait = 0;
    put(R_TX_MODE, TX_FELICA);
    put(R_RX_MODE, 0x00);
    plat_hf_tick_start(CM_TICK_US, nsc_tick);
}

_Static_assert(KEEP_FELICA <= 64u && KEEP_CARD >= CARD_NT_FRAME && KEEP_CARD >= CARD_MFC_FRAME, "a command fits");

/* a frame: LEN, the packet, maybe its CRC. An answer goes into the FIFO, a long one in part */
static void felica_frame(uint32_t n)
{
    uint8_t rx[KEEP_FELICA], tx[1 + CARD_FEL_PACKET];

    cnt.heard++;
    if ((get(R_ERROR) & ERR_FATAL) || n < 2 || n > KEEP_FELICA) {
        cnt.bad++;
        return;
    }
    for (uint32_t i = 0, m; i < n; i += m) {
        m = n - i < CM_LISTEN_DATA ? n - i : CM_LISTEN_DATA;
        fifo_get(rx + i, m);
    }
    if ((rx[0] != n && rx[0] + 2u != n) || rx[0] < 2) {
        cnt.bad++;
        return;
    }
    switch (card_fel_packet(&k.fel.card, rx + 1, rx[0] - 1u, &k.fel.answer)) {
    case CARD_FEL_OTHER:
        cnt.other++;
        cnt.last = rx[1];
        return;
    case CARD_FEL_POLLED:
        cnt.polls++;
        break;
    case CARD_FEL_ANSWER:
        break;
    case CARD_FEL_READ:
        cnt.reads++;
        break;
    case CARD_FEL_REFUSED:
        cnt.refused++;
        break;
    case CARD_FEL_WRITE:
        cnt.changes++;
        cnt.changed = k.fel.card.changed; /* fall through */
    case CARD_FEL_SAME:
        cnt.writes++;
        break;
    default:
        return;
    }
    put(R_LEVEL, FLUSH);
    fifo_put(tx, card_fel_next(&k.fel.card, &k.fel.answer, tx, sizeof tx));
    k.fel.ready = true;
}

static void felica_tick(void)
{
    if (k.sending) {
        if (card_fel_left(&k.fel.answer)) {
            if (feed())
                return;
            k.wait = SEND_TICKS;
        } else if ((get(R_COMMAND) & 0x0F) == C_TRANSMIT && ++k.wait < SEND_TICKS) {
            return;
        }
        if (k.wait >= SEND_TICKS) {
            put(R_COMMAND, C_IDLE);
            cnt.unsent++;
        }
        k.sending = false;
        listen();
        return;
    }
    if (k.fel.ready) {
        uint32_t us = (uint16_t)(plat_hf_us() - k.fel.seen);
        if (us < k.fel.answer.after_us)
            return;
        put(R_COMMAND, C_TRANSMIT);
        if (us > cnt.react_us)
            cnt.react_us = us;
        cnt.answers++;
        k.fel.ready = false;
        k.sending = true;
        k.wait = 0;
        return;
    }
    if ((get(R_COMMAND) & 0x0F) == C_RECEIVE) {
        if (aside)
            settle_one();
        return;
    }
    k.fel.seen = plat_hf_us();
    felica_frame(get(R_LEVEL) & 0x7F);
    if (!k.fel.ready)
        listen();
}

static void felica_receive(const fel_receive_t *rx)
{
    memset((void *)&cnt, 0, sizeof cnt);
    k.sending = false;
    put(R_RX_THRESHOLD, rx->threshold);
    put(R_DEMOD, rx->demod);
    put(R_MILLER, rx->miller);
    put(R_RF_CFG, rx->rfcfg);
    put(R_TX_MODE, FELICA_CRC);
    put(R_RX_MODE, FELICA_CRC);
    put(R_COM_IRQ, 0x7F);
    listen();
}

void cm_felica_start(card_t *c)
{
    k.run = R_FELICA;
    card_fel_begin(&k.fel.card, c);
    k.fel.ready = false;
    felica_receive(&cm_fel_rx);
    plat_hf_tick_start(CM_TICK_US, felica_tick);
}

static void listen_tick(void)
{
    uint16_t now = plat_hf_us();

    k.ear.since += (uint16_t)(now - k.ear.at);
    k.ear.at = now;
    if ((get(R_COMMAND) & 0x0F) == C_RECEIVE)
        return;
    cm_listen_t *l = &k.ear.log;
    uint32_t at = l->heard % CM_LISTEN_LAST, level = get(R_LEVEL) & 0x7F;
    uint8_t error = get(R_ERROR);

    memset(&l->frame[at], 0, sizeof l->frame[at]);
    l->frame[at].level = (uint8_t)level;
    l->frame[at].error = error;
    if (level)
        fifo_get(l->frame[at].data, level < CM_LISTEN_DATA ? level : CM_LISTEN_DATA);
    for (uint32_t i = 0; i < 8; i++) {
        if ((error >> i & 1) && l->error[i] < UINT16_MAX)
            l->error[i]++;
    }
    l->gap_us = l->heard++ ? k.ear.since : 0;
    k.ear.since = 0;
    listen();
}

void cm_listen_start(const fel_receive_t *rx)
{
    k.run = R_LISTEN;
    memset(&k.ear, 0, sizeof k.ear);
    felica_receive(rx);
    plat_hf_tick_start(CM_TICK_US, listen_tick);
}

const cm_listen_t *cm_listened(void)
{
    return k.run == R_LISTEN ? &k.ear.log : NULL;
}

void cm_counts(cm_counts_t *c)
{
    c->heard = cnt.heard;
    c->answers = cnt.answers;
    c->selects = cnt.selects;
    c->bursts = cnt.bursts;
    c->unsent = cnt.unsent;
    c->react_us = cnt.react_us;
    c->reads = cnt.reads;
    c->refused = cnt.refused;
    c->polls = cnt.polls;
    c->other = cnt.other;
    c->bad = cnt.bad;
    c->last = cnt.last;
    c->logins = cnt.logins;
    c->wrong = cnt.wrong;
    c->slow_us = cnt.slow_us;
    c->writes = cnt.writes;
    c->changes = cnt.changes;
    c->changed = cnt.changed;
}

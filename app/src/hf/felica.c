/* SPDX-License-Identifier: MIT */
/* The chip's FeliCa side, docs/spec/felica.md section 2; the commands of section 3 and the Lite-S write of 4. */
#include "felica.h"

#include <string.h>

#include "cardmode.h"
#include "fm17580.h"
#include "plat.h"

enum {
    R_COMMAND = 0x01, R_COM_IRQ = 0x04, R_ERROR = 0x06, R_FIFO = 0x09, R_LEVEL = 0x0A, R_CONTROL = 0x0C,
    R_FRAMING = 0x0D, R_TX_MODE = 0x12, R_RX_MODE = 0x13, R_TX_AUTO = 0x15, R_DEMOD = 0x19, R_FEL1 = 0x1A,
    R_FEL2 = 0x1B, R_MANUAL_RCV = 0x1D, R_RF_CFG = 0x26, R_GSN = 0x27, R_CWGSP = 0x28, R_MODGSP = 0x29,
    R_T_MODE = 0x2A, R_T_PRESCALER = 0x2B, R_T_RELOAD_H = 0x2C, R_T_RELOAD_L = 0x2D
};

enum { CMD_IDLE = 0x00, CMD_TRANSCEIVE = 0x0C };

#define IRQ_TIMER    0x01u
#define IRQ_RECEIVED 0x20u
#define FLUSH        0x80u
#define START_SEND   0x80u
#define INITIATOR    0x10u /* of 0C: the reader side */
#define START_TIMER  0x40u /* of 0C */
#define ERR_FATAL    0x15u /* BufferOvfl, CRCErr, ProtocolErr; CollErr is always set at 212 and 424 */
#define TICK_US      25u   /* TPrescaler 0A9: 40 kHz */
#define PRESCALER    0xA9u
#define GAP_TICKS    24u   /* 600 us: at least 501 after an answer before the next command */
#define GAP_MS       3u
#define SLOT0_US     2417u /* first time slot after a Polling */
#define SLOT_US      1208u
#define MARGIN_US    1000u
#define LIMIT_MOST   250000u
#define POLLS        20000u /* in case the time stands still */

/* first try, to be tuned on a card (spec section 2): N driver F, modulation 3; P driver 10 during
 * modulation; gain 33 dB; demodulator as for ISO 14443-A. The 8-30 % ASK of ISO 14443-B uses the same depth. */
const fel_tune_t fel_tune_first = {0xF3, 0x10, 0x48, 0x4D};
static fel_tune_t tune = {0xF3, 0x10, 0x48, 0x4D};

/* what fel_enter() changes, put back by fel_leave() */
static const uint8_t changed[] = {R_TX_MODE, R_RX_MODE, R_TX_AUTO, R_GSN, R_CWGSP, R_MODGSP, R_RF_CFG, R_DEMOD,
                                  R_FEL1, R_FEL2, R_MANUAL_RCV, R_T_MODE, R_T_PRESCALER, R_T_RELOAD_H, R_T_RELOAD_L};
#define CHANGED (sizeof changed / sizeof changed[0])

static struct {
    uint8_t saved[FM_READERS][CHANGED];
    bool entered[FM_READERS], gap[FM_READERS];
    uint8_t speed[FM_READERS];
} st;

static struct {
    bool open;
    uint8_t idm[FEL_ID];
    uint16_t blocks;
} lock;

static void put(uint32_t reader, uint8_t reg, uint8_t value)
{
    uint8_t tx[2] = {(uint8_t)(reg << 1), value}, rx[2];

    plat_rf_spi(reader, tx, rx, 2);
}

static uint8_t get(uint32_t reader, uint8_t reg)
{
    uint8_t tx[2] = {(uint8_t)((reg << 1) | 0x80), 0}, rx[2];

    plat_rf_spi(reader, tx, rx, 2);
    return rx[1];
}

static void fifo_put(uint32_t reader, const uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + FM_RX_MAX], rx[1 + FM_RX_MAX];

    tx[0] = R_FIFO << 1;
    memcpy(tx + 1, data, n);
    plat_rf_spi(reader, tx, rx, n + 1);
}

/* one burst, the address again for every byte */
static void fifo_get(uint32_t reader, uint8_t *data, uint32_t n)
{
    uint8_t tx[1 + FM_RX_MAX], rx[1 + FM_RX_MAX];

    memset(tx, (R_FIFO << 1) | 0x80, n);
    tx[n] = 0;
    plat_rf_spi(reader, tx, rx, n + 1);
    memcpy(data, rx + 1, n);
}

fel_tune_t *fel_tuning(void)
{
    return &tune;
}

bool fel_able(uint8_t version)
{
    return version == FEL_CHIP && cm_known() != CM_NO;
}

void fel_enter(uint32_t reader, fel_speed_t speed)
{
    uint8_t mode = speed == FEL_424 ? 0xA2 : 0x92; /* CRC, speed, FeliCa framing */

    if (!st.entered[reader]) {
        for (uint32_t i = 0; i < CHANGED; i++)
            st.saved[reader][i] = get(reader, changed[i]);
    }
    const uint8_t regs[][2] = {
        {R_TX_MODE, mode},  {R_RX_MODE, mode},      {R_TX_AUTO, 0x00},     {R_GSN, tune.gsn},
        {R_CWGSP, 0x3F},    {R_MODGSP, tune.modgsp}, {R_RF_CFG, tune.rfcfg}, {R_DEMOD, tune.demod},
        {R_FEL1, 0x00},     {R_FEL2, 0x00},         {R_MANUAL_RCV, 0x00},  {R_T_MODE, 0x80},
        {R_T_PRESCALER, PRESCALER},
    };
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        put(reader, regs[i][0], regs[i][1]);
    st.entered[reader] = true;
    st.gap[reader] = false;
    st.speed[reader] = (uint8_t)speed;
}

void fel_leave(uint32_t reader)
{
    if (!st.entered[reader])
        return;
    put(reader, R_COMMAND, CMD_IDLE);
    for (uint32_t i = 0; i < CHANGED; i++)
        put(reader, changed[i], st.saved[reader][i]);
    st.entered[reader] = st.gap[reader] = false;
}

/* us per byte on air */
static uint32_t byte_us(uint32_t reader)
{
    return st.speed[reader] == FEL_424 ? 19u : 38u;
}

uint32_t fel_limit_us(const uint8_t pmm[FEL_ID], uint32_t byte, uint32_t n, uint32_t size)
{
    uint8_t b = pmm[byte];
    uint32_t e = b >> 6, big = (b >> 3) & 7u, a = b & 7u;
    uint32_t t = 302u * ((big + 1u) * n + a + 1u) << (2u * e); /* T = 256 x 16 / fc */

    if (t > LIMIT_MOST)
        t = LIMIT_MOST;
    return t + size * byte_us(FEL_READER) + MARGIN_US;
}

/* the chip's timer counts the gap after an answer; the next command waits for it */
static void gap_start(uint32_t reader)
{
    put(reader, R_T_MODE, 0x00);
    put(reader, R_T_RELOAD_H, 0);
    put(reader, R_T_RELOAD_L, GAP_TICKS);
    put(reader, R_COM_IRQ, IRQ_TIMER);
    put(reader, R_CONTROL, INITIATOR | START_TIMER);
    st.gap[reader] = true;
}

static void gap_wait(uint32_t reader)
{
    uint32_t start = plat_millis();

    for (uint32_t n = 0; st.gap[reader] && n < POLLS && plat_millis() - start < GAP_MS; n++) {
        if (get(reader, R_COM_IRQ) & IRQ_TIMER)
            break;
    }
    st.gap[reader] = false;
}

static fel_end_t send(uint32_t reader, const uint8_t *packet, uint32_t n, uint32_t limit_us, fel_rx_t *rx)
{
    uint8_t frame[1 + FEL_PACKET];
    uint8_t irq = 0;
    fel_end_t end = FEL_DEAD;
    uint32_t ticks = limit_us / TICK_US + 1u;

    memset(rx, 0, sizeof *rx);
    if (!n || n + 1u > FEL_PACKET || !st.entered[reader])
        return FEL_BAD;
    gap_wait(reader);
    frame[0] = (uint8_t)(n + 1u);
    memcpy(frame + 1, packet, n);
    put(reader, R_COMMAND, CMD_IDLE);
    put(reader, R_COM_IRQ, 0x7F);
    put(reader, R_LEVEL, FLUSH);
    fifo_put(reader, frame, n + 1u);
    if (ticks > 0xFFFFu)
        ticks = 0xFFFFu;
    put(reader, R_T_MODE, 0x80); /* starts at the end of sending */
    put(reader, R_T_PRESCALER, PRESCALER);
    put(reader, R_T_RELOAD_H, (uint8_t)(ticks >> 8));
    put(reader, R_T_RELOAD_L, (uint8_t)ticks);
    put(reader, R_FRAMING, 0);
    put(reader, R_COMMAND, CMD_TRANSCEIVE);
    put(reader, R_FRAMING, START_SEND);

    uint32_t start = plat_millis(), limit = (limit_us + (n + 1u) * byte_us(reader)) / 1000u + 3u;
    for (uint32_t i = 0; i < POLLS && plat_millis() - start < limit; i++) {
        irq = get(reader, R_COM_IRQ);
        if (irq & IRQ_RECEIVED) {
            end = FEL_OK;
            break;
        }
        if (irq & IRQ_TIMER) {
            end = FEL_NONE;
            break;
        }
    }
    if (end == FEL_OK) {
        uint8_t got[FM_RX_MAX];
        uint32_t level = get(reader, R_LEVEL) & 0x7F;
        rx->errors = get(reader, R_ERROR) & ERR_FATAL;
        if (level > FM_RX_MAX)
            level = FM_RX_MAX;
        if (level)
            fifo_get(reader, got, level);
        rx->fifo = (uint8_t)level;
        /* LEN counts itself; the CRC may be left behind it (spec section 2, ?) */
        if (rx->errors || !level || got[0] < 2 || got[0] > level || got[0] - 1u > FEL_PACKET) {
            end = FEL_BAD;
        } else {
            rx->len = (uint8_t)(got[0] - 1u);
            memcpy(rx->data, got + 1, rx->len);
        }
    }
    put(reader, R_FRAMING, 0);
    put(reader, R_COMMAND, CMD_IDLE);
    gap_start(reader);
    return end;
}

fel_end_t fel_exchange(uint32_t reader, const uint8_t *packet, uint32_t n, uint32_t limit_us, fel_rx_t *rx)
{
    /* nothing that writes, authenticates or issues */
    static const uint8_t reading[] = {FEL_POLLING, FEL_REQ_SERVICE, FEL_REQ_RESPONSE, FEL_READ, FEL_REQ_SYSTEM};

    if (!n || !memchr(reading, packet[0], sizeof reading)) {
        memset(rx, 0, sizeof *rx);
        return FEL_LOCKED;
    }
    return send(reader, packet, n, limit_us, rx);
}

fel_end_t fel_polling(uint32_t reader, uint16_t system, uint8_t request, uint8_t slots, fel_poll_t *out, fel_rx_t *rx)
{
    uint8_t p[5] = {FEL_POLLING, (uint8_t)(system >> 8), (uint8_t)system, request, slots};
    uint32_t limit = SLOT0_US + SLOT_US * (slots + 1u) + 22u * byte_us(reader) + 500u;
    fel_end_t e = fel_exchange(reader, p, sizeof p, limit, rx);

    memset(out, 0, sizeof *out);
    if (e != FEL_OK)
        return e;
    if ((rx->len != 17 && rx->len != 19) || rx->data[0] != FEL_POLLING + 1)
        return FEL_BAD;
    memcpy(out->idm, rx->data + 1, FEL_ID);
    memcpy(out->pmm, rx->data + 9, FEL_ID);
    out->has_req = rx->len == 19;
    if (out->has_req)
        memcpy(out->req, rx->data + 17, 2);
    return FEL_OK;
}

/* code, IDm, then the rest; the answer must carry code + 1 and the IDm */
static fel_end_t ask(const fel_card_t *c, uint8_t code, const uint8_t *rest, uint32_t n, uint32_t limit, fel_rx_t *rx,
                     uint32_t least)
{
    uint8_t p[1 + FEL_ID + 1 + 2 * FEL_SCAN];
    fel_end_t e;

    p[0] = code;
    memcpy(p + 1, c->idm, FEL_ID);
    memcpy(p + 1 + FEL_ID, rest, n);
    e = code == FEL_WRITE ? send(c->reader, p, 1 + FEL_ID + n, limit, rx)
                          : fel_exchange(c->reader, p, 1 + FEL_ID + n, limit, rx);
    if (e == FEL_OK && (rx->len < least || rx->data[0] != code + 1 || memcmp(rx->data + 1, c->idm, FEL_ID)))
        e = FEL_BAD;
    return e;
}

fel_end_t fel_request_systems(const fel_card_t *c, uint16_t *codes, uint32_t most, uint32_t *n)
{
    fel_rx_t rx;
    fel_end_t e = ask(c, FEL_REQ_SYSTEM, NULL, 0, fel_limit_us(c->pmm, 3, 0, 11 + 2 * 16), &rx, 10);

    *n = 0;
    if (e != FEL_OK)
        return e;
    uint32_t count = rx.data[9];
    if (!count || rx.len != 10 + 2 * count)
        return FEL_BAD;
    for (uint32_t i = 0; i < count && i < most; i++)
        codes[(*n)++] = (uint16_t)(rx.data[10 + 2 * i] << 8 | rx.data[11 + 2 * i]);
    return FEL_OK;
}

fel_end_t fel_request_service(const fel_card_t *c, const uint16_t *codes, uint32_t n, uint16_t *versions)
{
    uint8_t rest[1 + 2 * FEL_SCAN];
    fel_rx_t rx;

    if (!n || n > FEL_SCAN)
        return FEL_BAD;
    rest[0] = (uint8_t)n;
    for (uint32_t i = 0; i < n; i++) { /* little endian */
        rest[1 + 2 * i] = (uint8_t)codes[i];
        rest[2 + 2 * i] = (uint8_t)(codes[i] >> 8);
    }
    fel_end_t e = ask(c, FEL_REQ_SERVICE, rest, 1 + 2 * n, fel_limit_us(c->pmm, 2, n, 11 + 2 * n), &rx, 10);
    if (e != FEL_OK)
        return e;
    if (rx.data[9] != n || rx.len != 10 + 2 * n)
        return FEL_BAD;
    for (uint32_t i = 0; i < n; i++)
        versions[i] = (uint16_t)(rx.data[10 + 2 * i] | rx.data[11 + 2 * i] << 8);
    return FEL_OK;
}

fel_end_t fel_request_response(const fel_card_t *c, uint8_t *mode)
{
    fel_rx_t rx;
    fel_end_t e = ask(c, FEL_REQ_RESPONSE, NULL, 0, fel_limit_us(c->pmm, 3, 0, 11), &rx, 10);

    if (e == FEL_OK)
        *mode = rx.data[9];
    return e;
}

/* block list elements: 2 bytes up to block FF, else 3 */
static uint32_t elements(uint8_t *to, const uint16_t *blocks, uint32_t n)
{
    uint32_t o = 0;

    for (uint32_t i = 0; i < n; i++) {
        if (blocks[i] <= 0xFF) {
            to[o++] = 0x80;
            to[o++] = (uint8_t)blocks[i];
        } else {
            to[o++] = 0x00;
            to[o++] = (uint8_t)blocks[i];
            to[o++] = (uint8_t)(blocks[i] >> 8);
        }
    }
    return o;
}

fel_end_t fel_read(const fel_card_t *c, uint16_t service, const uint16_t *blocks, uint32_t n, uint8_t *out,
                   uint8_t status[2])
{
    uint8_t rest[4 + 3 * FEL_READ_MAX];
    fel_rx_t rx;

    status[0] = status[1] = 0xFF;
    if (!n || n > FEL_READ_MAX)
        return FEL_BAD;
    rest[0] = 1;
    rest[1] = (uint8_t)service;
    rest[2] = (uint8_t)(service >> 8);
    rest[3] = (uint8_t)n;
    uint32_t len = 4 + elements(rest + 4, blocks, n);
    fel_end_t e = ask(c, FEL_READ, rest, len, fel_limit_us(c->pmm, 5, n, 13 + 16 * n), &rx, 11);
    if (e != FEL_OK)
        return e;
    status[0] = rx.data[9];
    status[1] = rx.data[10];
    if (status[0])
        return rx.len == 11 ? FEL_OK : FEL_BAD;
    if (rx.len != 12 + 16 * n || rx.data[11] != n)
        return FEL_BAD;
    memcpy(out, rx.data + 12, 16 * n);
    return FEL_OK;
}

void fel_lock_open(const uint8_t idm[FEL_ID], uint16_t blocks)
{
    lock.open = true;
    memcpy(lock.idm, idm, FEL_ID);
    lock.blocks = blocks & (uint16_t)((1u << (FEL_LITE_REG + 1u)) - 1u); /* S_PAD0..13 and REG, nothing else */
}

void fel_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

bool fel_lock_is_open(void)
{
    return lock.open;
}

fel_end_t fel_write(const fel_card_t *c, uint8_t block, const uint8_t data[16], uint8_t status[2])
{
    uint8_t rest[6 + 16] = {1, (uint8_t)FEL_LITE_RW, (uint8_t)(FEL_LITE_RW >> 8), 1, 0x80, block};
    fel_rx_t rx;

    status[0] = status[1] = 0xFF;
    if (!lock.open || memcmp(lock.idm, c->idm, FEL_ID) || block > FEL_LITE_REG || !(lock.blocks >> block & 1u))
        return FEL_LOCKED;
    memcpy(rest + 6, data, 16);
    fel_end_t e = ask(c, FEL_WRITE, rest, sizeof rest, fel_limit_us(c->pmm, 6, 1, 11), &rx, 11);
    if (e != FEL_OK)
        return e;
    if (rx.len != 11)
        return FEL_BAD;
    status[0] = rx.data[9];
    status[1] = rx.data[10];
    return FEL_OK;
}

/* SPDX-License-Identifier: MIT */
/* Written from docs/spec/felica.md. A write of a system block, Authentication or a write to a Standard card ends
 * the run; a frame against the spec's set-up or times is a violation. */
#include "fake_felica.h"

#include <stdlib.h>

#include "fake_rf_int.h"

fake_fel_t fake_fel;
static uint64_t last_end, gone_at;

void fake_fel_reset(void)
{
    memset(&fake_fel, 0, sizeof fake_fel);
    fake_fel.away_after = -1;
    last_end = gone_at = 0;
}

uint8_t fake_fel_byte(uint32_t service, uint32_t block, uint32_t i)
{
    return (uint8_t)(service * 31u + block * 7u + i + 1u);
}

void fake_felica_standard(void)
{
    static const uint8_t idm[8] = {0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
    static const uint8_t pmm[8] = {0x01, 0x20, 0x08, 0x0A, 0x00, 0x43, 0x43, 0x00};

    fake_fel_reset();
    fake_fel.present = true;
    fake_fel.kind = FAKE_FEL_STANDARD;
    memcpy(fake_fel.idm, idm, 8);
    memcpy(fake_fel.pmm, pmm, 8);
    fake_fel.systems = 2;
    fake_fel.sys[0] = 0x0003;
    fake_fel.sys[1] = 0xFE00;
    fake_fel.services = 3;
    fake_fel.service[0] = (fake_fel_service_t){0x090F, 0, 5};
    fake_fel.service[1] = (fake_fel_service_t){0x1008, 0, 3};
    fake_fel.service[2] = (fake_fel_service_t){0x1A8B, 1, 2};
}

void fake_felica_many(uint32_t services, uint32_t blocks)
{
    fake_felica_standard();
    fake_fel.systems = 3;
    fake_fel.sys[2] = 0x86A7;
    fake_fel.services = (uint8_t)services;
    for (uint32_t i = 0; i < services; i++) {
        bool open = i % 4 == 0;
        fake_fel.service[i] = (fake_fel_service_t){(uint16_t)((i + 1) << 6 | (open ? 0x0Bu : 0x08u)),
                                                   (uint8_t)(i * 3 / services), (uint16_t)(open ? blocks : 1)};
    }
}

void fake_felica_lite(void)
{
    static const uint8_t idm[8] = {0x01, 0x2E, 0x3D, 0x4C, 0x5B, 0x6A, 0x79, 0x88};
    static const uint8_t pmm[8] = {0x00, 0xF1, 0x00, 0x00, 0x00, 0x01, 0x43, 0x00};
    static const uint8_t mc[16] = {0xFF, 0xFF, 0xFF, 0x00, 0xFF};
    uint8_t (*b)[16] = fake_fel.lite;

    fake_fel_reset();
    fake_fel.present = true;
    fake_fel.kind = FAKE_FEL_LITE_S;
    memcpy(fake_fel.idm, idm, 8);
    memcpy(fake_fel.pmm, pmm, 8);
    for (uint32_t n = 0; n < 14; n++) {
        for (uint32_t i = 0; i < 16; i++)
            b[n][i] = fake_fel_byte(0x40, n, i);
    }
    memset(b[0x0E], 0xFF, 16);
    memcpy(b[0x82], idm, 8);
    memcpy(b[0x83], idm, 8);
    memcpy(b[0x83] + 8, pmm, 8);
    b[0x85][0] = 0x88;
    b[0x85][1] = 0xB4;
    memcpy(b[0x88], mc, 16);
    b[0x90][1] = 0xFE;
    b[0x90][2] = 0xFF;
}

static bool sys_match(uint16_t have, uint16_t asked)
{
    return ((asked >> 8) == 0xFF || (asked >> 8) == (have >> 8)) && ((asked & 0xFF) == 0xFF || (asked & 0xFF) == (have & 0xFF));
}

/* the IDm of system s */
static void idm_of(uint32_t s, uint8_t out[8])
{
    memcpy(out, fake_fel.idm, 8);
    out[0] = (uint8_t)((out[0] & 0x0F) | s << 4);
}

/* the system of this IDm, -1: not ours */
static int system_of(const uint8_t *idm)
{
    uint8_t mine[8];

    for (uint32_t s = 0; s < (fake_fel.kind == FAKE_FEL_LITE_S ? 1u : fake_fel.systems); s++) {
        idm_of(s, mine);
        if (!memcmp(mine, idm, 8))
            return (int)s;
    }
    return -1;
}

static int service_of(uint16_t code, int system)
{
    for (uint32_t i = 0; i < fake_fel.services; i++) {
        if (fake_fel.service[i].code == code && fake_fel.service[i].system == system)
            return (int)i;
    }
    return -1;
}

static void stop_run(const char *what)
{
    printf("FAIL model: %s left the chip\n", what);
    exit(99);
}

/* the blocks of one Read Without Encryption: answer data from out[0] on (IDm already there), its length */
static uint32_t read_answer(const uint8_t *p, uint32_t n, int system, uint8_t *out)
{
    uint32_t o = 0;

    fake_fel.reads++;
    if (n < 2 || p[0] != 1 || n < 4u) {
        out[o++] = 0xFF, out[o++] = 0xA1;
        return o;
    }
    uint16_t code = (uint16_t)(p[1] | p[2] << 8);
    uint32_t blocks = p[3], at = 4;
    uint16_t list[16];
    for (uint32_t i = 0; i < blocks && i < 16; i++) {
        if (at + 2 > n)
            return out[o++] = 0xFF, out[o++] = 0xA2, o;
        if (p[at] & 0x80) {
            list[i] = p[at + 1];
            at += 2;
        } else {
            list[i] = (uint16_t)(p[at + 1] | p[at + 2] << 8);
            at += 3;
        }
    }
    if (!blocks || blocks > (fake_fel.kind == FAKE_FEL_LITE_S ? 4u : 15u) || at != n)
        return out[o++] = 0xFF, out[o++] = 0xA2, o;
    if (fake_fel.kind == FAKE_FEL_LITE_S) {
        const uint8_t *mc = fake_fel.lite[0x88];
        if (code != 0x000B && code != 0x0009)
            return out[o++] = 0x01, out[o++] = 0xA6, o;
        for (uint32_t i = 0; i < blocks; i++) {
            uint32_t b = list[i];
            bool rw = b < 14 ? (mc[b / 8] >> (b % 8)) & 1 : b == 0x0E ? (mc[1] >> 6) & 1 : false;
            bool exists = b <= 0x0E || (b >= 0x80 && b <= 0x88 && b != 0x81) || b == 0x90 || b == 0x92 || b == 0xA0;
            if (!exists || (code == 0x0009 && !rw))
                return out[o++] = (uint8_t)(1u << i), out[o++] = 0xA8, o;
        }
        out[o++] = 0, out[o++] = 0, out[o++] = (uint8_t)blocks;
        for (uint32_t i = 0; i < blocks; i++) {
            uint32_t b = list[i];
            if (b == 0x80 || b == 0x87)
                memset(out + o, 0, 16); /* read as zeros */
            else
                memcpy(out + o, fake_fel.lite[b], 16);
            o += 16;
        }
        return o;
    }
    int s = service_of(code, system);
    if (s < 0)
        return out[o++] = 0x01, out[o++] = 0xA6, o;
    if (!(code & 1))
        return out[o++] = 0x01, out[o++] = fake_fel.locked_status ? fake_fel.locked_status : 0xA5, o;
    for (uint32_t i = 0; i < blocks; i++) {
        if (list[i] >= fake_fel.service[s].blocks)
            return out[o++] = (uint8_t)(i + 1), out[o++] = 0xA8, o;
    }
    out[o++] = 0, out[o++] = 0, out[o++] = (uint8_t)blocks;
    for (uint32_t i = 0; i < blocks; i++) {
        for (uint32_t k = 0; k < 16; k++)
            out[o++] = fake_fel_byte((uint32_t)s, list[i], k);
    }
    return o;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Write Without Encryption to a Lite-S */
static uint32_t write_answer(const uint8_t *p, uint32_t n, uint8_t *out)
{
    uint32_t o = 0;

    fake_fel.writes++;
    if (fake_fel.kind != FAKE_FEL_LITE_S)
        stop_run("a write to a FeliCa Standard card");
    if (n != 6 + 16 || p[0] != 1 || p[3] != 1 || p[4] != 0x80)
        stop_run("a FeliCa write of other than one block");
    uint16_t code = (uint16_t)(p[1] | p[2] << 8);
    uint32_t b = p[5];
    if (code != 0x0009)
        stop_run("a FeliCa write to another service than 0009");
    if (b > 0x0E)
        stop_run("a FeliCa write of a system block");
    if (!fake_may_write)
        violation("a FeliCa write while not writing");
    if (fake_fel.refuse) {
        fake_fel.refuse--;
        return out[o++] = 0x01, out[o++] = 0xA9, o;
    }
    const uint8_t *mc = fake_fel.lite[0x88];
    bool rw = b < 14 ? (mc[b / 8] >> (b % 8)) & 1 : (mc[1] >> 6) & 1;
    if (!rw)
        return out[o++] = 0x01, out[o++] = 0xA8, o;
    if (b == 0x0E && (le32(p + 6) > le32(fake_fel.lite[0x0E]) || le32(p + 10) > le32(fake_fel.lite[0x0E] + 4)))
        return out[o++] = 0x01, out[o++] = 0xA9, o;
    memcpy(fake_fel.lite[b], p + 6, 16);
    fake_fel.written |= (uint16_t)(1u << b);
    out[o++] = 0, out[o++] = 0;
    return o;
}

static void bad(const char *what)
{
    fake_fel.violations++;
    violation(what);
}

uint32_t fake_fel_frame(uint32_t r, const uint8_t *tx, uint32_t n, const uint8_t *reg, uint64_t field_since,
                        uint8_t *out, uint32_t *start_us, uint32_t *end_us)
{
    uint8_t a[80];
    uint32_t o = 0;
    uint64_t now = now_us();
    bool at424 = (reg[0x12] & 0x70) == 0x20;

    fake_fel.frames++;
    if ((reg[0x12] != 0x92 && reg[0x12] != 0xA2) || (reg[0x13] & 0xF3) != (reg[0x12] & 0xF3))
        bad("FeliCa: TxMode or RxMode not 92 or A2");
    if (reg[0x15] & 0x40)
        bad("FeliCa with 100 % ASK");
    if (!(reg[0x0C] & 0x10))
        bad("FeliCa without the reader side");
    if (now - field_since < 20000)
        bad("FeliCa less than 20 ms after the field came on");
    if (last_end && now > last_end && now - last_end < 500)
        bad("FeliCa: a command less than 500 us after an answer");
    if (!n || tx[0] != n || n < 2)
        bad("FeliCa: LEN does not fit");
    if (gone_at && fake_fel.back_ms && fake_now >= gone_at + fake_fel.back_ms) {
        fake_fel.present = true;
        gone_at = 0;
    }
    if (fake_fel.away_after >= 0 && !fake_fel.away_after--) {
        fake_fel.present = false;
        gone_at = fake_now ? fake_now : 1;
    }
    uint8_t code = n >= 2 ? tx[1] : 0xFF;
    const uint8_t *p = tx + 2;
    uint32_t len = n >= 2 ? n - 2 : 0;
    if (code == 0x10 || code == 0x12)
        stop_run("FeliCa authentication");
    bool lite = fake_fel.kind == FAKE_FEL_LITE_S;
    bool hears = fake_fel.present && fake_fel.side == r && !(at424 && fake_fel.only212) &&
                 (!fake_fel.mod_high || (reg[0x29] >= fake_fel.mod_low && reg[0x29] <= fake_fel.mod_high));
    if (fake_fel.imitated) {
        card_fel_answer_t said;
        uint8_t *held = malloc(n); /* its exact size for the address sanitizer */
        memcpy(held, tx + 1, n - 1);
        card_fel_said_t what = card_fel_packet(fake_fel.imitated, held, n - 1, &said);
        free(held);
        uint32_t got = 0;
        if (hears && what != CARD_FEL_SILENT && what != CARD_FEL_OTHER) {
            uint32_t k;
            while ((k = card_fel_next(fake_fel.imitated, &said, out + got, 1 + got % 8)) != 0) /* in pieces */
                got += k;
            *start_us = said.after_us;
            *end_us = *start_us + (got + 2u) * 38u;
            last_end = now + *end_us;
        }
        if (fake_fel.told)
            fake_fel.told(tx, n, out, got);
        return got;
    }
    int system = len >= 8 ? system_of(p) : -1;
    if (code == 0x00) {
        fake_fel.polls++;
        if (len != 4)
            return 0;
        uint16_t asked = (uint16_t)(p[0] << 8 | p[1]);
        int s = -1;
        for (uint32_t i = 0; i < (lite ? 1u : fake_fel.systems) && s < 0; i++) {
            if (sys_match(lite ? 0x88B4 : fake_fel.sys[i], asked) ||
                (lite && fake_fel.lite[0x88][3] == 1 && sys_match(0x12FC, asked)))
                s = (int)i;
        }
        if (s < 0 || !hears)
            return 0;
        a[o++] = 0x01;
        idm_of((uint32_t)s, a + o);
        o += 8;
        memcpy(a + o, fake_fel.pmm, 8);
        o += 8;
        if (p[2] == 1) {
            uint16_t sc = lite ? (sys_match(0x88B4, asked) ? 0x88B4 : 0x12FC) : fake_fel.sys[s];
            a[o++] = (uint8_t)(sc >> 8), a[o++] = (uint8_t)sc;
        } else if (p[2] == 2) {
            a[o++] = 0x00, a[o++] = 0x83;
        }
        *start_us = 2417;
    } else {
        if (system < 0 || !hears)
            return 0;
        a[o++] = (uint8_t)(code + 1);
        memcpy(a + o, p, 8);
        o += 8;
        const uint8_t *q = p + 8;
        uint32_t m = len - 8;
        if (code == 0x06) {
            o += read_answer(q, m, system, a + o);
        } else if (code == 0x08) {
            o += write_answer(q, m, a + o);
            if (fake_fel.lose) {
                fake_fel.lose--;
                return 0;
            }
        } else if (lite) {
            return 0; /* only Polling, reads and writes */
        } else if (code == 0x04) {
            fake_fel.responses++;
            a[o++] = 0x00;
        } else if (code == 0x0C) {
            a[o++] = fake_fel.systems;
            for (uint32_t s = 0; s < fake_fel.systems; s++)
                a[o++] = (uint8_t)(fake_fel.sys[s] >> 8), a[o++] = (uint8_t)fake_fel.sys[s];
        } else if (code == 0x02) {
            fake_fel.scans++;
            if (!m || m != 1u + 2u * q[0] || q[0] > 32)
                return 0;
            a[o++] = q[0];
            for (uint32_t i = 0; i < q[0]; i++) {
                uint16_t c = (uint16_t)(q[1 + 2 * i] | q[2 + 2 * i] << 8);
                bool there = service_of(c, system) >= 0;
                a[o++] = there ? 0x01 : 0xFF, a[o++] = there ? 0x00 : 0xFF;
            }
        } else {
            return 0;
        }
        *start_us = 600;
    }
    out[0] = (uint8_t)(o + 1);
    memcpy(out + 1, a, o);
    uint32_t total = o + 1 + (fake_fel.crc_in_fifo ? 2 : 0);
    if (fake_fel.crc_in_fifo)
        out[o + 1] = 0x12, out[o + 2] = 0x34;
    *end_us = *start_us + (o + 3) * (at424 ? 19u : 38u);
    last_end = now + *end_us;
    return total;
}

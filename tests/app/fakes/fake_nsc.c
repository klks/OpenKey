/* SPDX-License-Identifier: MIT */
#include "fake_rf_int.h"

fake_nsc_t fake_nsc;

static struct {
    uint16_t *at;
    uint32_t n, have;
    uint64_t since;
} cap;

void fake_nsc_reset(void)
{
    memset(&fake_nsc, 0, sizeof fake_nsc);
    memset(&cap, 0, sizeof cap);
}

void fake_nsck(uint32_t side, const uint8_t uid[7])
{
    static const uint8_t ats[5] = {0x05, 0x72, 0xF7, 0x60, 0x02};

    memset(&fake_card, 0, sizeof fake_card);
    fake_card.present = true;
    fake_card.side = side;
    fake_card.uid_len = 7;
    memcpy(fake_card.uid, uid, 7);
    fake_card.atqa[0] = 0x44;
    fake_card.sak = 0x20;
    fake_nsc.blank = true;
    memcpy(fake_nsc.ats, ats, sizeof ats);
    fake_nsc.ats_len = sizeof ats;
    /* as the user's NSCK-III: UID and check bytes in pages 0 to 2, ATQA and SAK in E8 */
    uint8_t *m = fake_nsc.mem[0];
    memcpy(m, uid, 3);
    m[3] = (uint8_t)(0x88 ^ uid[0] ^ uid[1] ^ uid[2]);
    memcpy(m + 4, uid + 3, 4);
    m[8] = (uint8_t)(uid[3] ^ uid[4] ^ uid[5] ^ uid[6]);
    m[9] = 0xA2;
    static const uint8_t e8[4] = {0x44, 0x00, 0x04, 0x20};
    memcpy(fake_nsc.mem[0xE8], e8, 4);
}

static uint16_t crc_of(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0x6363;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = (p[i] ^ crc) & 0xFF;
        b = (b ^ b << 4) & 0xFF;
        crc = crc >> 8 ^ b << 8 ^ b << 3 ^ b >> 4;
    }
    return (uint16_t)crc;
}

void fake_nsc_card(const uint8_t id[5])
{
    fake_nsc.card = true;
    memcpy(fake_nsc.id, id, 5);
}

static uint8_t swapped(uint8_t x)
{
    return (uint8_t)(x >> 4 | x << 4);
}

/* the "to undo" column of section 5.2 */
static void unscramble(const uint8_t s[8], const uint8_t u[7], uint8_t f[8])
{
    uint8_t b = (uint8_t)(0x88 ^ u[0] ^ u[1] ^ u[2]);

    f[0] = (uint8_t)(swapped(s[0]) ^ b ^ 0x3D);
    f[1] = (uint8_t)(swapped(s[1]) ^ u[4] ^ 0x26);
    f[2] = (uint8_t)(s[2] ^ u[5] ^ 0x87);
    f[3] = (uint8_t)(s[3] ^ u[3] ^ 0xE4);
    f[4] = (uint8_t)(swapped(s[4]) ^ u[2] ^ 0xBB);
    f[5] = (uint8_t)(s[5] ^ u[6] ^ 0xAA);
    f[6] = (uint8_t)(swapped(s[6]) ^ u[0] ^ 0x55);
    f[7] = (uint8_t)(s[7] ^ u[1] ^ 0xF0);
}

void fake_nsc_field_off(void)
{
    if (fake_nsc.paired && fake_nsc.got == 1 && fake_card.present)
        violation("the field off between the two halves");
    if (fake_nsc.blank && !fake_nsc.written && fake_nsc.got == 3 && !fake_nsc.stays) {
        fake_nsc.written = true;
        unscramble(fake_nsc.data, fake_card.uid, fake_nsc.frame);
    }
    fake_nsc.got = 0;
    fake_nsc.rats = false;
    fake_nsc.addressed = false;
}

int fake_nsc_command(const uint8_t *f, uint32_t n, uint8_t *out)
{
    if (n == 2 && f[0] == 0xE0 && f[1] == 0x50) {
        if (fake_nsc.rats_lost) {
            fake_nsc.rats_lost--;
            return 0;
        }
        fake_nsc.rats = true;
        memcpy(out, fake_nsc.ats, fake_nsc.ats_len);
        return fake_nsc.ats_len;
    }
    if (n == 2 && f[0] == 0x51 && fake_nsc.rats) { /* 16 bytes and CRC_A, as the chip leaves them */
        fake_nsc.reads++;
        if (fake_nsc.reads_lost) {
            fake_nsc.reads_lost--;
            return 0;
        }
        for (uint32_t i = 0; i < 16; i++)
            out[i] = fake_nsc.mem[(f[1] + i / 4) & 0xFF][i % 4];
        uint16_t crc = crc_of(out, 16);
        out[16] = (uint8_t)crc;
        out[17] = (uint8_t)(crc >> 8);
        return 18;
    }
    if (n != 6 || f[0] != 0x54 || (f[1] != 3 && f[1] != 4) || !fake_nsc.rats)
        return -1;
    if (fake_nsc.mute) {
        fake_nsc.mute--;
        return 0;
    }
    if (fake_nsc.refuses) {
        if (f[1] == 4) {
            fake_nsc.deaf += fake_nsc.deaf_after;
            fake_nsc.garbled += fake_nsc.garbled_after;
        }
        out[0] = 0xB2;
        return 1;
    }
    uint32_t half = f[1] - 3u;
    memcpy(fake_nsc.data + 4 * half, f + 2, 4);
    memcpy(fake_nsc.mem[f[1]], f + 2, 4);
    if (half) {
        fake_nsc.deaf += fake_nsc.deaf_after;
        fake_nsc.garbled += fake_nsc.garbled_after;
    }
    fake_nsc.got |= (uint8_t)(1u << half);
    if (fake_nsc.lose) {
        fake_nsc.lose--;
        return 0;
    }
    out[0] = fake_nsc.answer ? fake_nsc.answer : 0xA2;
    return 1;
}

/* ---- what reaches PA8 ---- */

/* the frame the card on the back sends; NULL: none */
static const uint8_t *sending(uint8_t f[8])
{
    if (fake_nsc.written && fake_card.present && fake_card.side == 0 && !(fake_nsc.keeps && fake_nsc.addressed)) {
        return fake_nsc.frame;
    }
    if (!fake_nsc.card)
        return NULL;
    static const uint8_t head[2] = {0x5A, 0x69};
    uint8_t crc = 0;
    memcpy(f, head, 2);
    memcpy(f + 2, fake_nsc.id, 5);
    for (uint32_t i = 0; i < 7; i++) { /* reflected 0xD5 */
        crc ^= f[i];
        for (uint32_t k = 0; k < 8; k++)
            crc = (uint8_t)(crc & 1 ? crc >> 1 ^ 0xAB : crc >> 1);
    }
    f[7] = crc;
    return f;
}

/* Manchester, no gap, from somewhere in the frame: 198 counts a half bit, a little off */
static void fill(const uint8_t f[8])
{
    uint32_t half = rnd() % 128, t = rnd();
    uint32_t last = 2;

    for (cap.have = 0; cap.have < cap.n; half++, t += 198u) {
        uint32_t bit = f[half / 16 % 8] >> (7 - half / 2 % 8) & 1u;
        uint32_t level = half & 1 ? !bit : bit;
        if (level != last && last != 2)
            cap.at[cap.have++] = (uint16_t)(t + rnd() % 13 - 6);
        last = level;
    }
}

void plat_nsc_capture(uint16_t *at, uint32_t n)
{
    chip_t *c = &chip[0];
    uint8_t f[8];
    const uint8_t *frame = NULL;

    cap.at = at;
    cap.n = n;
    cap.have = 0;
    cap.since = now_us();
    fake_nsc.captures++;
    if (fake_nsc.captures == 1 || !(c->reg[0x01] == 0x08))
        trace(0, "listen");
    if (!c->npd || (c->reg[0x14] & 3) != 3 || c->reg[0x16] != 0x1A || c->reg[0x13] != 0x16 || c->reg[0x01] != 0x08) {
        violation("edges captured without the reader set for them");
        return;
    }
    if (now_us() - c->field_since >= 15000)
        frame = sending(f);
    if (frame && fake_nsc.faint) {
        fake_nsc.faint--;
        frame = NULL;
    }
    if (frame) {
        fill(frame);
    } else if (fake_nsc.noise) {
        uint32_t t = 0;
        for (; cap.have < cap.n; cap.have++)
            cap.at[cap.have] = (uint16_t)(t += 100 + rnd() % 500);
    }
}

uint32_t plat_nsc_captured(void)
{
    if (!cap.at || now_us() - cap.since < 1500)
        return 0;
    return cap.have;
}

void plat_nsc_stop(void)
{
    cap.at = NULL;
}

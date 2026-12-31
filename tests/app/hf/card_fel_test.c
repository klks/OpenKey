/* SPDX-License-Identifier: MIT */
/* The card side of FeliCa (docs/SIMULATE.md): card_fel.c alone, against the app's own reader code, then through the
 * chip model of fake_cm.c with a reader that polls; `felica listen`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card_fel.h"
#include "cardfile.h"
#include "cardmode.h"
#include "cards.h"
#include "cmd.h"
#include "ff.h"
#include "fake.h"
#include "fake_cm.h"
#include "fake_felica.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_rf_int.h"
#include "fake_test_hw.h"
#include "felica.h"
#include "felica_file.h"
#include "fm17580.h"
#include "memcard.h"
#include "reading.h"
#include "sim.h"
#include "sim_save.h"
#include "volume.h"
#include "write.h"

int card_fel_suite(void);

static long checks, failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            if (failures++ < 20) {                          \
                printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                printf(__VA_ARGS__);                        \
                printf("\n");                               \
            }                                               \
        }                                                   \
    } while (0)

#define BYTES(...) (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__})
#define SLOT0      2417u /* us after the command: first time slot, felica.md section 3 */
#define SLOT       1208u
#define CHIP       50u   /* from Transmit to the first bit, measured; not in the chip model */

static const uint8_t idm[8] = {0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
static const uint8_t pmm[8] = {0x01, 0x20, 0x08, 0x0A, 0x00, 0x43, 0x43, 0x00};
static const uint16_t codes[4] = {0x0003, 0xFE00, 0x8008, 0xFE0F};
static card_t card;

static void make(card_t *c, uint32_t systems, bool lite)
{
    memset(c, 0, sizeof *c);
    c->kind = CARD_FELICA;
    c->id.uid_len = 8;
    memcpy(c->id.uid, idm, 8);
    memcpy(c->fel.idm, idm, 8);
    memcpy(c->fel.pmm, pmm, 8);
    c->fel.ic = lite ? FEL_IC_LITE_S : 0x20;
    c->fel.systems = (uint8_t)systems;
    for (uint32_t i = 0; i < systems && i < 4; i++) {
        c->fel.sys[i] = lite ? 0x88B4 : codes[i];
        memcpy(c->fel.sys_idm[i], idm, 8);
        c->fel.sys_idm[i][0] = (uint8_t)(i << 4 | 1);
    }
}

/* ---- alone ---- */

static card_fel_answer_t a;

/* the answer to a Polling: its system, -1 none; request data checked */
static int poll(card_fel_side_t *t, uint16_t system, uint8_t request, uint8_t slots)
{
    card_fel_said_t s = card_fel_packet(t, BYTES(0x00, (uint8_t)(system >> 8), (uint8_t)system, request, slots), &a);

    if (s == CARD_FEL_SILENT)
        return -1;
    CHECK(s == CARD_FEL_POLLED && a.data[0] == 0x01 && !memcmp(a.data + 9, pmm, 8), "Polling %04X", system);
    CHECK(a.after_us + CHIP >= SLOT0 && a.after_us + CHIP < SLOT0 + 40, "after %u us", a.after_us);
    int i = a.data[1] >> 4;
    CHECK((a.data[1] & 0x0F) == 1 && !memcmp(a.data + 2, idm + 1, 7), "IDm of %d", i);
    if (request == 1)
        CHECK(a.len == 19 && (a.data[17] << 8 | a.data[18]) == t->sys[i], "system code of %d", i);
    else if (request == 2)
        CHECK(a.len == 19 && a.data[17] == 0x00 && a.data[18] == 0x01, "speeds");
    else
        CHECK(a.len == 17, "request %u: %u bytes", request, a.len);
    return i;
}

static void test_polling(void)
{
    card_fel_side_t t;

    make(&card, 4, false);
    card_fel_begin(&t, &card);
    static const struct { uint16_t asked; int system; } cases[] = {
        {0xFFFF, 0}, {0x0003, 0}, {0xFE00, 1}, {0x8008, 2}, {0xFE0F, 3}, {0x00FF, 0}, {0xFF03, 0}, {0xFEFF, 1}, {0xFF00, 1},
        {0xFF08, 2}, {0xFF0F, 3}, {0x80FF, 2}, {0x88B4, -1}, {0x12FC, -1}, {0xFFFE, -1}, {0x0300, -1}, {0x0000, -1}, {0xF0FF, -1},
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (uint32_t request = 0; request < 256; request++)
            CHECK(poll(&t, cases[i].asked, (uint8_t)request, (uint8_t)(request * 7)) == cases[i].system, "%04X", cases[i].asked);
    }
    for (uint32_t more = 1; more < 60; more++) { /* bytes behind the end */
        uint8_t p[64] = {0x00, 0xFE, 0x00, 1, 3};
        memset(p + 5, 0xA5, more);
        CHECK(card_fel_packet(&t, p, 5 + more, &a) == CARD_FEL_POLLED && a.len == 19 && a.data[1] >> 4 == 1, "%u more", (unsigned)more);
    }
    /* every code against the rule itself */
    for (uint32_t asked = 0; asked < 0x10000; asked++) {
        int want = -1;
        for (int i = 3; i >= 0; i--) {
            uint32_t mask = ((asked >> 8) == 0xFF ? 0 : 0xFF00u) | ((asked & 0xFF) == 0xFF ? 0 : 0x00FFu);
            if (((asked ^ codes[i]) & mask) == 0)
                want = i;
        }
        card_fel_said_t s = card_fel_packet(&t, BYTES(0x00, (uint8_t)(asked >> 8), (uint8_t)asked, 0, 0), &a);
        if ((s == CARD_FEL_POLLED ? a.data[1] >> 4 : -1) != want)
            CHECK(0, "%04X: %d", (unsigned)asked, want);
    }

    /* a Lite-S: one code, whatever the card says */
    make(&card, 1, true);
    card_fel_begin(&t, &card);
    CHECK(!poll(&t, 0xFFFF, 1, 0) && !poll(&t, 0x88B4, 1, 3) && !poll(&t, 0x88FF, 0, 0) && !poll(&t, 0xFFB4, 2, 0), "Lite-S");
    CHECK(poll(&t, 0x0003, 0, 0) == -1 && poll(&t, 0x12FC, 0, 0) == -1 && poll(&t, 0xFE00, 0, 0) == -1, "Lite-S, others");
    make(&card, 0, true);
    card_fel_begin(&t, &card);
    CHECK(!poll(&t, 0x88B4, 1, 0), "Lite-S, no systems read");

    /* systems not read: only FFFF, no system code; a system's IDm not read */
    make(&card, 0, false);
    card_fel_begin(&t, &card);
    CHECK(card_fel_packet(&t, BYTES(0, 0xFF, 0xFF, 1, 0), &a) == CARD_FEL_POLLED && a.len == 17 && !memcmp(a.data + 1, idm, 8),
          "no systems");
    CHECK(poll(&t, 0x0000, 0, 0) == -1 && poll(&t, 0xFF00, 0, 0) == -1 && poll(&t, 0x00FF, 0, 0) == -1, "no systems: a code");
    make(&card, 3, false);
    memset(card.fel.sys_idm[2], 0, 8);
    card_fel_begin(&t, &card);
    CHECK(poll(&t, 0x8008, 1, 0) == 2, "the IDm of system 2 made from the first");

    /* the card's memory is not needed any more */
    memset(&card, 0xA5, sizeof card);
    CHECK(!poll(&t, 0xFFFF, 1, 0) && poll(&t, 0x8008, 1, 0) == 2, "copied");
}

static void test_commands(void)
{
    card_fel_side_t t;
    uint8_t p[256];

    make(&card, 4, false);
    card_fel_begin(&t, &card);
    memset(p, 0, sizeof p);
    for (uint32_t s = 0; s < 4; s++) {
        memcpy(p + 1, card.fel.sys_idm[s], 8);
        p[0] = 0x04;
        CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_ANSWER && a.len == 10 && a.data[0] == 0x05 && !memcmp(a.data + 1, p + 1, 8) &&
                  !a.data[9] && a.after_us == CARD_FEL_SOON_US,
              "Request Response, system %u", (unsigned)s);
        p[0] = 0x0C;
        CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_ANSWER && a.len == 18 && a.data[0] == 0x0D && !memcmp(a.data + 1, p + 1, 8) &&
                  !memcmp(a.data + 9, "\x04\x00\x03\xFE\x00\x80\x08\xFE\x0F", 9),
              "Request System Code, system %u", (unsigned)s);
    }
    for (uint32_t bit = 0; bit < 64; bit++) { /* any other IDm */
        memcpy(p + 1, idm, 8);
        p[1 + bit / 8] ^= (uint8_t)(1u << bit % 8);
        if (bit == 4 || bit == 5)
            continue; /* systems 1 and 2 */
        p[0] = 0x04;
        CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_SILENT, "another IDm, bit %u", (unsigned)bit);
        p[0] = 0x0C;
        CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_SILENT, "another IDm, bit %u", (unsigned)bit);
    }
    memcpy(p + 1, idm, 8);
    for (uint32_t code = 0; code < 256; code++) { /* every code and length */
        p[0] = (uint8_t)code;
        for (uint32_t n = 0; n < 255; n++) {
            card_fel_said_t s = card_fel_packet(&t, p, n, &a);
            card_fel_said_t want = !n ? CARD_FEL_SILENT
                                   : code == 0x00 ? CARD_FEL_SILENT /* 0114 is no system */
                                   : code == 0x04 || code == 0x0C ? (n >= 9 && n <= 63 ? CARD_FEL_ANSWER : CARD_FEL_SILENT)
                                   : code == 0x02 ? CARD_FEL_SILENT /* no nodes, no services */
                                   : code == 0x06 || code == 0x08 ? (n >= 13 && n <= 63 ? CARD_FEL_REFUSED : CARD_FEL_SILENT)
                                                                  : CARD_FEL_OTHER;
            CHECK(s == want, "code %02X, %u bytes: %d", (unsigned)code, (unsigned)n, s);
        }
    }
    static const uint8_t any[9] = {0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00};
    for (uint32_t n = 0; n <= 9; n++)
        CHECK(card_fel_packet(&t, any, n, &a) == (n >= 5 ? CARD_FEL_POLLED : CARD_FEL_SILENT), "Polling of %u bytes", (unsigned)n);

    make(&card, 1, true); /* a Lite-S knows neither */
    card_fel_begin(&t, &card);
    p[0] = 0x04;
    CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_OTHER, "Lite-S: Request Response");
    p[0] = 0x0C;
    CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_OTHER, "Lite-S: Request System Code");
    make(&card, 0, false);
    card_fel_begin(&t, &card);
    CHECK(card_fel_packet(&t, p, 9, &a) == CARD_FEL_ANSWER && a.len == 10 && !a.data[9], "no systems read");
}

/* ---- reading, alone ---- */

/* the answer to a packet by the rules of docs/SIMULATE.md, written apart from card_fel.c: LEN first, 0: none */
#define RO "ro"
#define SYSTEM_RW "s"
static const struct { uint8_t block; const char *right; } lite_blocks[] = {
    {0x80, "rw"}, {0x81, "mac"}, {0x82, SYSTEM_RW}, {0x83, RO}, {0x84, SYSTEM_RW}, {0x85, RO}, {0x86, "key"},
    {0x87, "key"}, {0x88, "mc"}, {0x90, RO}, {0x91, "maca"}, {0x92, "rw"}, {0xA0, RO},
};

static bool known16(const card_t *c, uint32_t block)
{
    for (uint32_t i = 0; i < 16; i++) {
        if (!card_byte_known(c, 16 * block + i))
            return false;
    }
    return true;
}

/* the block of entry i; before: the numbers of the ones in front of it */
static uint8_t lite_expect(const card_t *c, bool only_rw, uint32_t block, const uint32_t *before, uint32_t i, const uint8_t **data)
{
    static const uint8_t zero[16];
    const uint8_t *mc = known16(c, 0x88) ? c->data + 0x880 : (const uint8_t *)"\xFF\xFF\xFF\x00\xFF\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00";
    const char *right = NULL;
    bool mac_before = false, other_before = false;

    for (uint32_t k = 0; k < i; k++) {
        mac_before |= before[k] == 0x81;
        other_before |= before[k] != 0x81;
    }
    *data = c->data + 16 * block;
    if (block < 15) {
        if (only_rw && !(mc[block / 8] & 1 << block % 8))
            return 0xA8;
        if (mc[6 + block / 8] & 1 << block % 8)
            return 0xB1;
        return known16(c, block) ? 0 : 0xA8;
    }
    for (uint32_t k = 0; k < sizeof lite_blocks / sizeof lite_blocks[0]; k++) {
        if (lite_blocks[k].block == block)
            right = lite_blocks[k].right;
    }
    if (!right || (!strcmp(right, "mac") && (only_rw || other_before)))
        return 0xA8;
    if (only_rw && (!strcmp(right, RO) || (!strcmp(right, SYSTEM_RW) && mc[2] != 0xFF) ||
                    (!strcmp(right, "key") && mc[2] != 0xFF && mc[5] != 1) ||
                    (!strcmp(right, "mc") && mc[2] != 0xFF && mc[1] < 0x80)))
        return 0xA8;
    if (!strcmp(right, "maca"))
        return mac_before ? 0xB0 : 0xB2;
    if (block == 0x80 || block == 0x81 || block == 0x87) {
        *data = zero;
        return 0;
    }
    return known16(c, block) ? 0 : 0xA8;
}

static uint32_t flags(uint8_t *out, uint8_t one, uint8_t two)
{
    out[0] = 12;
    out[10] = one;
    out[11] = two;
    return 12;
}

static const uint8_t bits[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128}; /* flag 1 of an entry */

/* status 2 for the service of an element, 0: right. sv: its line in the table */
static uint8_t service_expect(const card_t *c, uint32_t system, uint32_t code, bool write, uint32_t *sv)
{
    if (c->fel.ic == FEL_IC_LITE_S)
        return code == 9 || (code == 11 && !write) ? 0 : 0xA6;
    if (code % 64 == 0)
        return 0xA5;
    for (uint32_t k = 0; k < c->fel.services; k++) {
        card_fel_service_t s = card_fel_service(c, k);
        if (s.code != code || s.system != system)
            continue;
        *sv = k;
        return (s.flags & FEL_SV_OPEN) && (!write || code % 64 == 9) ? 0 : 0xA5;
    }
    return 0xA6;
}

static uint32_t expect_read(const card_t *c, uint32_t system, const uint8_t *p, uint32_t n, uint8_t *out)
{
    bool lite = c->fel.ic == FEL_IC_LITE_S;
    uint32_t m = p[9], b, start[16], number[16], at;

    if (n < (lite ? 15u : 13u))
        return 0;
    if (m < 1 || m > (lite ? 1u : 16u))
        return flags(out, 0xFF, 0xA1);
    if (n < 11 + 2 * m)
        return 0;
    b = p[10 + 2 * m];
    if (b < 1 || b > (lite ? 4u : 15u))
        return flags(out, 0xFF, 0xA2);
    at = 11 + 2 * m;
    for (uint32_t i = 0; i < b; i++) {
        uint32_t size = at < n && p[at] >= 0x80 ? 2 : 3;
        if (at + size > n)
            return 0;
        start[i] = at;
        number[i] = p[at + 1] + (size == 3 ? 256u * p[at + 2] : 0);
        at += size;
    }
    for (uint32_t i = 0; i < b; i++) {
        uint32_t order = p[start[i]] % 16, sv = 0;
        const uint8_t *from = NULL;
        uint8_t two = p[start[i]] & 0x70 ? 0xA7 : order >= m ? 0xA3 : 0;
        if (!two)
            two = service_expect(c, system, p[10 + 2 * order] + 256u * p[11 + 2 * order], false, &sv);
        if (!two && lite) {
            two = lite_expect(c, p[10] == 9, number[i], number, i, &from);
        } else if (!two) {
            card_fel_service_t s = card_fel_service(c, sv);
            two = 0xA8;
            if (number[i] < s.blocks && s.first + number[i] < card_fel_room(c) && known16(c, s.first + number[i])) {
                two = 0;
                from = c->data + 16u * (s.first + number[i]);
            }
        }
        if (two)
            return flags(out, bits[i], two);
        memcpy(out + 13 + 16 * i, from, 16);
    }
    out[0] = (uint8_t)(13 + 16 * b);
    out[10] = out[11] = 0;
    out[12] = (uint8_t)b;
    return out[0];
}

/* Read and Request Service */
static uint32_t expect(const card_t *c, const uint8_t *p, uint32_t n, uint8_t out[256])
{
    int system = -1;

    for (int i = (int)c->fel.systems - 1; i >= 0 && n > 8; i--) {
        if (!memcmp(p + 1, c->fel.sys_idm[i], 8))
            system = i;
    }
    if (n < 10 || n > 63 || system < 0)
        return 0;
    out[1] = (uint8_t)(p[0] + 1);
    memcpy(out + 2, p + 1, 8);
    if (p[0] == 0x06)
        return expect_read(c, (uint32_t)system, p, n, out);
    if (p[0] != 0x02 || c->fel.ic == FEL_IC_LITE_S || !p[9] || p[9] > 32 || n < 10u + 2u * p[9])
        return 0;
    out[0] = (uint8_t)(11 + 2 * p[9]);
    out[10] = p[9];
    for (uint32_t i = 0; i < p[9]; i++) {
        uint32_t code = p[10 + 2 * i] + 256u * p[11 + 2 * i];
        bool found = !code || code == 0xFFFF;
        for (uint32_t k = 0; k < c->fel.services; k++) {
            card_fel_service_t s = card_fel_service(c, k);
            found |= s.code == code && s.system == system;
        }
        out[11 + 2 * i] = out[12 + 2 * i] = found ? 0x00 : 0xFF;
    }
    return out[0];
}

/* the whole answer, taken in pieces: LEN first, 0: none */
static uint32_t answer(card_fel_side_t *t, const uint8_t *p, uint32_t n, uint8_t out[256], card_fel_said_t *said)
{
    uint8_t *held = malloc(n ? n : 1); /* its exact size for the address sanitizer */
    uint32_t got = 0, k = 0;

    memcpy(held, p, n);
    *said = card_fel_packet(t, held, n, &a);
    free(held);
    if (*said == CARD_FEL_SILENT || *said == CARD_FEL_OTHER)
        return 0;
    do {
        uint32_t most = 1 + (got * 7 + n) % 20;
        uint8_t *piece = malloc(most);
        k = card_fel_next(t, &a, piece, most);
        if (got + k <= 256)
            memcpy(out + got, piece, k);
        got += k;
        CHECK(k == most || !card_fel_left(&a), "a piece too small");
        free(piece);
    } while (k && got <= 256);
    return got;
}

/* the packet's answer is the model's */
static bool same(card_fel_side_t *t, const card_t *c, const uint8_t *p, uint32_t n, const char *what)
{
    uint8_t want[256], got[256];
    card_fel_said_t said;
    uint32_t w = expect(c, p, n, want), g = answer(t, p, n, got, &said);
    bool ok = w == g && !memcmp(want, got, w) &&
              (said == CARD_FEL_READ) == (w > 11 && p[0] == 0x06 && !want[10]) &&
              (said == CARD_FEL_REFUSED) == (w > 11 && p[0] == 0x06 && want[10]);

    CHECK(ok, "%s: %u bytes, %02X %02X, not %u, %02X %02X, said %d", what, (unsigned)g, g > 11 ? got[10] : 0, g > 11 ? got[11] : 0,
          (unsigned)w, w > 11 ? want[10] : 0, w > 11 ? want[11] : 0, said);
    return ok;
}

static void service(card_t *c, uint16_t code, uint8_t system, uint32_t first, uint32_t blocks, bool open)
{
    card_fel_service_t s = {.code = code, .first = (uint16_t)first, .blocks = (uint16_t)blocks, .system = system,
                            .flags = open ? FEL_SV_OPEN : 0};
    card_fel_set(c, c->fel.services++, &s);
}

static void fill(card_t *c, uint32_t block, uint32_t n)
{
    uint8_t d[16];

    for (; n--; block++) {
        for (uint32_t i = 0; i < 16; i++)
            d[i] = (uint8_t)(block * 37 + i * 11 + 5);
        card_put(c, 16 * block, d, 16);
    }
}

/* systems 0003, FE00 and 8008; 090F and 1A8B are in two of them, 1008 is locked; not in order */
static void standard(card_t *c)
{
    make(c, 3, false);
    service(c, 0x1A8B, 1, 0, 20, true);
    service(c, 0x090F, 0, 20, 10, true);
    service(c, 0x1008, 0, 0, 0, false);
    service(c, 0x090F, 2, 30, 1, true);
    service(c, 0x1A8B, 0, 31, 200, true);
    service(c, 0x0049, 0, 231, 0, true);
    fill(c, 0, 231);
}

/* every block that READ takes, MC as from the factory */
static void lite(card_t *c)
{
    make(c, 1, true);
    service(c, 0x0009, 0, 0, 0, true);
    service(c, 0x000B, 0, 0, fel_lite_count, true);
    for (uint32_t i = 0; i < fel_lite_count; i++)
        fill(c, fel_lite_list[i], 1);
    memcpy(c->data + 0x880, "\xFF\xFF\xFF\x00\xFF\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 16);
}

/* Read Without Encryption: one service, blocks of 2 bytes or 3 */
static uint32_t read_of(uint8_t *p, const card_t *c, uint32_t system, uint16_t code, const uint16_t *blocks, uint32_t n, bool three)
{
    uint32_t o = 0;

    p[o++] = 0x06;
    memcpy(p + o, c->fel.sys_idm[system], 8);
    o += 8;
    p[o++] = 1;
    p[o++] = (uint8_t)code;
    p[o++] = (uint8_t)(code >> 8);
    p[o++] = (uint8_t)n;
    for (uint32_t i = 0; i < n; i++) {
        p[o++] = three || blocks[i] > 0xFF ? 0x00 : 0x80;
        p[o++] = (uint8_t)blocks[i];
        if (three || blocks[i] > 0xFF)
            p[o++] = (uint8_t)(blocks[i] >> 8);
    }
    return o;
}

/* a refusal with these flags, or -1: read, -2: no answer */
static int status(card_fel_side_t *t, const uint8_t *p, uint32_t n)
{
    uint8_t got[256];
    card_fel_said_t said;
    uint32_t len = answer(t, p, n, got, &said);

    return !len ? -2 : said == CARD_FEL_READ ? -1 : got[10] << 8 | got[11];
}

static void test_read_standard(void)
{
    static card_t c;
    card_fel_side_t t;
    uint8_t p[256], got[256];
    uint16_t blocks[16];
    card_fel_said_t said;
    uint32_t n;

    standard(&c);
    card_fel_begin(&t, &c);

    /* by hand: two blocks of 1A8B, the second system */
    n = read_of(p, &c, 1, 0x1A8B, (const uint16_t[]){3, 19}, 2, false);
    CHECK(n == 17 && answer(&t, p, n, got, &said) == 45 && said == CARD_FEL_READ && got[0] == 45 && got[1] == 0x07 &&
              !memcmp(got + 2, c.fel.sys_idm[1], 8) && !got[10] && !got[11] && got[12] == 2 &&
              !memcmp(got + 13, c.data + 48, 16) && !memcmp(got + 29, c.data + 19 * 16, 16) && a.after_us == CARD_FEL_SOON_US,
          "two blocks");
    static const struct { uint8_t system; uint16_t code, block; int want; } cases[] = {
        {0, 0x090F, 0, -1},     {0, 0x090F, 9, -1},     {0, 0x090F, 10, 0x01A8}, {1, 0x090F, 0, 0x01A6}, {2, 0x090F, 0, -1},
        {2, 0x090F, 1, 0x01A8}, {2, 0x1A8B, 0, 0x01A6}, {0, 0x1008, 0, 0x01A5},  {0, 0x1009, 0, 0x01A6}, {0, 0x0049, 0, 0x01A8},
        {0, 0x1A8B, 199, -1},   {0, 0x1A8B, 200, 0x01A8}, {0, 0x1A8B, 256, 0x01A8}, {0, 0x1A8B, 0xFFFF, 0x01A8}, {0, 0x0000, 0, 0x01A5},
        {0, 0x1240, 0, 0x01A5}, {0, 0x0001, 0, 0x01A6},   {0, 0xFFFF, 0, 0x01A6},
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (uint32_t three = 0; three < 2; three++) {
            n = read_of(p, &c, cases[i].system, cases[i].code, &cases[i].block, 1, three);
            int s = status(&t, p, n);
            CHECK(s == cases[i].want, "system %u %04X block %u: %04X", cases[i].system, cases[i].code, cases[i].block, s);
        }
    }
    /* 1 to 16 blocks, one again and again; the one in error is told */
    for (uint32_t count = 0; count <= 16; count++) {
        for (uint32_t i = 0; i < 16; i++)
            blocks[i] = (uint16_t)(i % 5 == 4 ? 7 : 199 - i);
        n = read_of(p, &c, 0, 0x1A8B, blocks, count, false);
        CHECK(status(&t, p, n) == (count < 1 || count > 15 ? 0xFFA2 : -1), "%u blocks", (unsigned)count);
        same(&t, &c, p, n, "count");
        for (uint32_t bad = 0; bad < count && count < 16; bad++) {
            uint16_t keep = blocks[bad];
            blocks[bad] = 250;
            n = read_of(p, &c, 0, 0x1A8B, blocks, count, false);
            CHECK(status(&t, p, n) == (int)(1u << bad % 8 << 8 | 0xA8), "block %u of %u", (unsigned)bad, (unsigned)count);
            blocks[bad] = keep;
        }
    }
    /* counts of services, every length of the packet */
    for (uint32_t services = 0; services < 256; services++) {
        memset(p, 0, sizeof p);
        p[0] = 0x06;
        memcpy(p + 1, c.fel.sys_idm[0], 8);
        p[9] = (uint8_t)services;
        for (n = 9; n <= 80; n++)
            same(&t, &c, p, n, "services");
    }
    /* every first byte of an element, one and two services */
    for (uint32_t first = 0; first < 256; first++) {
        for (uint32_t services = 1; services <= 2; services++) {
            const uint8_t head[] = {(uint8_t)services, 0x0F, 0x09, 0x8B, 0x1A};
            memcpy(p + 9, head, 1 + 2 * services);
            n = 10 + 2 * services;
            p[n++] = 2;
            p[n++] = 0x80, p[n++] = 1;
            p[n++] = (uint8_t)first, p[n++] = 9;
            if (first < 0x80)
                p[n++] = 0;
            same(&t, &c, p, n, "element");
            uint32_t mode = first >> 4 & 7, order = first & 15;
            CHECK(status(&t, p, n) == (mode ? 0x02A7 : order >= services ? 0x02A3 : -1), "element %02X, %u services",
                  (unsigned)first, (unsigned)services);
        }
    }
    /* a block that is not known, whole or in part; a service cut by the table */
    for (uint32_t bit = 0; bit < 16; bit++) {
        c.known[2 * 25 + bit / 8] ^= (uint8_t)(1u << bit % 8);
        n = read_of(p, &c, 0, 0x090F, (const uint16_t[]){4, 5, 6}, 3, false);
        CHECK(status(&t, p, n) == 0x02A8 && same(&t, &c, p, n, "unknown byte"), "byte %u not known", (unsigned)bit);
        c.known[2 * 25 + bit / 8] ^= (uint8_t)(1u << bit % 8);
    }
    CHECK(status(&t, p, n) == -1, "known again");
    service(&c, 0x2009, 0, 250, 0xFFFF, true); /* into the table: no file and no READ makes such a one */
    memset(c.known, 0xFF, sizeof c.known);
    card_fel_begin(&t, &c);
    for (uint32_t i = 0; i < 400; i++) {
        n = read_of(p, &c, 0, 0x2009, (const uint16_t[]){(uint16_t)i}, 1, false);
        CHECK(status(&t, p, n) == (250 + i < (4096 - 7 * 8) / 16 ? -1 : 0x01A8), "block %u beside the table", (unsigned)i);
    }
}

static void test_services(void)
{
    static card_t c;
    card_fel_side_t t;
    uint8_t p[64], got[256];
    card_fel_said_t said;

    standard(&c);
    card_fel_begin(&t, &c);
    /* every code of each system, 26 at a time */
    for (uint32_t s = 0; s < 3; s++) {
        uint32_t there = 0;
        for (uint32_t code = 0; code < 0x10000;) {
            uint32_t from = code, k = 0;
            p[0] = 0x02;
            memcpy(p + 1, c.fel.sys_idm[s], 8);
            for (; k < 26 && code < 0x10000; k++, code++) {
                p[10 + 2 * k] = (uint8_t)code;
                p[11 + 2 * k] = (uint8_t)(code >> 8);
            }
            p[9] = (uint8_t)k;
            if (!same(&t, &c, p, 10 + 2 * k, "Request Service"))
                return;
            answer(&t, p, 10 + 2 * k, got, &said);
            for (uint32_t i = 0; i < k; i++) {
                there += !got[11 + 2 * i];
                if (from + i == 0x1008)
                    CHECK(!got[11 + 2 * i] == !s, "a locked one, system %u", (unsigned)s);
            }
        }
        CHECK(there == (s == 0 ? 6 : 3), "system %u: %u nodes", (unsigned)s, (unsigned)there);
    }
    memset(p + 9, 0, sizeof p - 9);
    for (uint32_t count = 0; count < 256; count++) { /* a count that does not fit the length */
        p[9] = (uint8_t)count;
        for (uint32_t n = 9; n <= 63; n++)
            CHECK((card_fel_packet(&t, p, n, &a) == CARD_FEL_ANSWER) == (count && n >= 10 + 2 * count), "%u nodes in %u bytes",
                  (unsigned)count, (unsigned)n);
    }
    lite(&c);
    card_fel_begin(&t, &c);
    memcpy(p + 1, idm, 8);
    p[9] = 1;
    CHECK(card_fel_packet(&t, p, 12, &a) == CARD_FEL_OTHER, "Lite-S");
}

/* What a real Standard card and a real Lite-S answered: the command and the answer without the IDm, of a block or a long
   answer only what is in front. Key versions are 0000 here. Left out: commands over 63 bytes, a Request Service of areas, MAC
   behind S_PAD0 */
static const struct { uint8_t lite, system; const char *what; uint8_t code; const char *ask, *want; } real[] = {
    {0, 0, "good, 008B block 0", 0x06, "018B00018000", "000001"},
    {0, 0, "good, 3-byte element", 0x06, "018B0001000000", "000001"},
    {0, 0, "locked 0048", 0x06, "014800018000", "01A5"},
    {0, 0, "locked 0810 purse", 0x06, "011008018000", "01A5"},
    {0, 0, "unknown 5009", 0x06, "010950018000", "01A6"},
    {0, 0, "unknown 500B", 0x06, "010B50018000", "01A6"},
    {0, 0, "attribute not there: 0089", 0x06, "018900018000", "01A6"},
    {0, 0, "service of the other system 394B", 0x06, "014B39018000", "01A6"},
    {0, 0, "area code 0000", 0x06, "010000018000", "01A5"},
    {0, 0, "beyond: 008B block 1", 0x06, "018B00018001", "01A8"},
    {0, 0, "beyond, entry 2", 0x06, "018B000280008001", "02A8"},
    {0, 0, "beyond, entry 3 of 184B", 0x06, "014B1803800080018024", "04A8"},
    {0, 0, "beyond, entry 9", 0x06, "014B1809800080018002800380048005800680078024", "01A8"},
    {0, 0, "beyond, 3-byte 0100", 0x06, "014B1801000001", "01A8"},
    {0, 0, "index 1 of 1", 0x06, "018B00018100", "01A3"},
    {0, 0, "index 1, entry 2", 0x06, "018B000280008100", "02A3"},
    {0, 0, "mode 1", 0x06, "018B00019000", "01A7"},
    {0, 0, "mode 1, entry 2", 0x06, "018B000280009000", "02A7"},
    {0, 0, "0 services", 0x06, "000180000000", "FFA1"},
    {0, 0, "0 blocks", 0x06, "018B0000", "FFA2"},
    {0, 0, "0 blocks, padded", 0x06, "018B00008000", "FFA2"},
    {0, 0, "2 services, both", 0x06, "028B004B180280008100", "000002"},
    {0, 0, "2 services, second locked, not used", 0x06, "028B004800018000", "000001"},
    {0, 0, "2 services, second unknown", 0x06, "028B000950018000", "000001"},
    {0, 0, "first locked, second unknown", 0x06, "0248000950018000", "01A5"},
    {0, 0, "locked and mode 1", 0x06, "014800019000", "01A7"},
    {0, 0, "locked and index 1", 0x06, "014800018100", "01A3"},
    {0, 0, "unknown and beyond", 0x06, "0109500180FF", "01A6"},
    {0, 0, "index and mode", 0x06, "018B000281009000", "01A3"},
    {0, 0, "one code twice", 0x06, "028B008B000280008100", "000002"},
    {0, 0, "one block twice", 0x06, "018B000280008000", "000002"},
    {0, 0, "4 blocks of 184B", 0x06, "014B18048000800180028003", "000004"},
    {0, 0, "8 blocks of 184B", 0x06, "014B180880008001800280038004800580068007", "000008"},
    {0, 0, "12 blocks of 184B", 0x06, "014B180C8000800180028003800480058006800780088009800A800B", "00000C"},
    {0, 0, "13 blocks of 184B", 0x06, "014B180D8000800180028003800480058006800780088009800A800B800C", "00000D"},
    {0, 0, "14 blocks of 184B", 0x06, "014B180E8000800180028003800480058006800780088009800A800B800C800D", "00000E"},
    {0, 0, "15 blocks of 184B", 0x06, "014B180F8000800180028003800480058006800780088009800A800B800C800D800E", "00000F"},
    {0, 0, "16 blocks of 184B", 0x06, "014B18108000800180028003800480058006800780088009800A800B800C800D800E800F", "FFA2"},
    {0, 0, "data 1 byte short", 0x06, "018B000180", ""},
    {0, 0, "1 byte too long", 0x06, "018B0001800000", "000001"},
    {0, 1, "system 1 by its IDm", 0x06, "014B39018000", "000001"},
    {0, 0, "Request Service open locked area system unknown", 0x02, "058B0048000000FFFF0950", "050000000000000000FFFF"},
    {0, 0, "Request Service of the other system", 0x02, "014B39", "01FFFF"},
    {0, 0, "Request Service, 184B 0810 1108 39C9", 0x02, "044B1810080811C939", "04000000000000FFFF"},
    {0, 1, "Request Service system 1", 0x02, "04C9394B390000FFFF", "040000000000000000"},
    {0, 0, "Request Service 0 nodes", 0x02, "00", ""},
    {0, 0, "Request Service count wrong", 0x02, "028B00", ""},
    {0, 0, "Request Response", 0x04, "", "00"},
    {0, 0, "Request System Code", 0x0C, "", "030003FE0086A7"},
    {0, 0, "Request Response, 1 byte more", 0x04, "00", "00"},
    {0, 0, "entry 1 uses service 2, locked", 0x06, "028B004800018100", "01A5"},
    {0, 0, "entry 2 uses service 2, locked", 0x06, "028B0048000280008100", "02A5"},
    {0, 0, "entry 2 uses service 2, unknown", 0x06, "028B0009500280008100", "02A6"},
    {0, 0, "entry 1 uses service 3, locked", 0x06, "038B004B184800018200", "01A5"},
    {0, 0, "entry 3 uses service 2, locked", 0x06, "028B00480003800080008100", "04A5"},
    {0, 0, "one entry: mode and index", 0x06, "018B00019100", "01A7"},
    {0, 0, "one entry: mode and unknown", 0x06, "010950019000", "01A7"},
    {0, 0, "one entry: mode and beyond", 0x06, "018B00019001", "01A7"},
    {0, 0, "beyond, then mode", 0x06, "018B000280019000", "01A8"},
    {0, 0, "mode, then beyond", 0x06, "018B000290008001", "01A7"},
    {0, 0, "locked, then index", 0x06, "0148000280008100", "01A5"},
    {0, 0, "beyond, then locked", 0x06, "028B0048000280018100", "01A8"},
    {0, 0, "locked, then beyond", 0x06, "028B0048000281008001", "01A5"},
    {0, 0, "beyond, then unknown", 0x06, "028B0009500280018100", "01A8"},
    {0, 0, "beyond twice", 0x06, "018B000280018001", "01A8"},
    {0, 0, "mode twice", 0x06, "018B000290009000", "01A7"},
    {0, 0, "17 services", 0x06, "118B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B00018000", "FFA1"},
    {0, 0, "16 services", 0x06, "108B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B00018000", "000001"},
    {0, 0, "16 services, last used", 0x06, "108B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B00018F00", "000001"},
    {0, 0, "area 0001", 0x06, "010100018000", "01A6"},
    {0, 0, "area 0040, if any", 0x06, "014000018000", "01A5"},
    {0, 0, "area 1000, if any", 0x06, "010010018000", "01A5"},
    {0, 0, "area 5000, unlikely", 0x06, "010050018000", "01A5"},
    {0, 0, "code FFFF", 0x06, "01FFFF018000", "01A6"},
    {0, 0, "attribute 3F", 0x06, "01BF00018000", "01A6"},
    {0, 0, "read, 2 bytes too long", 0x06, "018B000180000000", "000001"},
    {0, 0, "read, 16 too long", 0x06, "018B0001800000000000000000000000000000000000", "000001"},
    {0, 0, "read, list one entry short", 0x06, "018B00028000", ""},
    {0, 0, "Request Service, 1 too long", 0x02, "018B0000", "010000"},
    {0, 0, "Request Service, 2 too long", 0x02, "018B000000", "010000"},
    {0, 0, "System Code, 1 too long", 0x0C, "00", "030003FE0086A7"},
    {0, 0, "Request Service, 26", 0x02, "1A8B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B008B00", "1A00000000000000000000000000000000000000000000000000000000"},
    {0, 0, "Request Service, open and locked", 0x02, "080F098F10CB104B194B238B23C8001008", "0800000000000000000000000000000000"},
    {0, 1, "Request Service, 39CB 39C8 39C9", 0x02, "03CB39C839C939", "03FFFFFFFF0000"},
    {0, 2, "system 3 key versions", 0x02, "040000FFFF4B004800", "040000000000000000"},
    {1, 0, "good, 000B S_PAD0", 0x06, "010B00018000", "000001"},
    {1, 0, "4 blocks", 0x06, "010B000480008001800D8088", "000004"},
    {1, 0, "3-byte element", 0x06, "010B0001000000", "000001"},
    {1, 0, "5 blocks", 0x06, "010B000580008001800280038004", "FFA2"},
    {1, 0, "0 blocks", 0x06, "010B0000", ""},
    {1, 0, "0 blocks, padded", 0x06, "010B00008000", "FFA2"},
    {1, 0, "0 services", 0x06, "000180000000", "FFA1"},
    {1, 0, "2 services", 0x06, "020B000900018000", "FFA1"},
    {1, 0, "17 services", 0x06, "110B000B000B000B000B000B000B000B000B000B000B000B000B000B000B000B000B00018000", "FFA1"},
    {1, 0, "unknown 5009", 0x06, "010950018000", "01A6"},
    {1, 0, "0008, a key service", 0x06, "010800018000", "01A6"},
    {1, 0, "000A", 0x06, "010A00018000", "01A6"},
    {1, 0, "0000", 0x06, "010000018000", "01A6"},
    {1, 0, "no block 0F", 0x06, "010B0001800F", "01A8"},
    {1, 0, "no block 89", 0x06, "010B00018089", "01A8"},
    {1, 0, "no block, entry 3", 0x06, "010B00038000800180A1", "04A8"},
    {1, 0, "3-byte 0100", 0x06, "010B0001000001", "01A8"},
    {1, 0, "index 1", 0x06, "010B00018100", "01A3"},
    {1, 0, "mode 1", 0x06, "010B00019000", "01A7"},
    {1, 0, "mode and index", 0x06, "010B00019100", "01A7"},
    {1, 0, "mode 1, entry 2", 0x06, "010B000280009000", "02A7"},
    {1, 0, "no block, then mode", 0x06, "010B0002800F9000", "01A8"},
    {1, 0, "mode, then no block", 0x06, "010B00029000800F", "01A7"},
    {1, 0, "unknown service and mode", 0x06, "010950019000", "01A7"},
    {1, 0, "unknown service and index", 0x06, "010950018100", "01A3"},
    {1, 0, "RC 80", 0x06, "010B00018080", "000001"},
    {1, 0, "MAC 81 alone", 0x06, "010B00018081", "000001"},
    {1, 0, "MAC_A 91 alone", 0x06, "010B00018091", "01B2"},
    {1, 0, "S_PAD0 and MAC_A 91", 0x06, "010B000280008091", "02B2"},
    {1, 0, "MAC and MAC_A", 0x06, "010B000280818091", "02B0"},
    {1, 0, "CK 87", 0x06, "010B00018087", "000001"},
    {1, 0, "WCNT 90", 0x06, "010B00018090", "000001"},
    {1, 0, "STATE 92", 0x06, "010B00018092", "000001"},
    {1, 0, "CHECK A0", 0x06, "010B000180A0", "000001"},
    {1, 0, "0009: S_PAD0", 0x06, "010900018000", "000001"},
    {1, 0, "0009: D_ID 83, read only", 0x06, "010900018083", "01A8"},
    {1, 0, "0009: MC", 0x06, "010900018088", "000001"},
    {1, 0, "0009: WCNT", 0x06, "010900018090", "01A8"},
    {1, 0, "1 byte short", 0x06, "010B000180", ""},
    {1, 0, "1 byte too long", 0x06, "010B0001800000", "000001"},
    {1, 0, "16 too long", 0x06, "010B0001800000000000000000000000000000000000", "000001"},
    {1, 0, "list one entry short", 0x06, "010B00028000", ""},
    {1, 0, "Request Service", 0x02, "010B00", ""},
    {1, 0, "Request Response", 0x04, "", ""},
    {1, 0, "Request System Code", 0x0C, "", ""},
};

static uint32_t bytes_of(const char *hex, uint8_t *out)
{
    uint32_t n = 0;

    for (unsigned b; *hex && sscanf(hex, "%2x", &b) == 1; hex += 2)
        out[n++] = (uint8_t)b;
    return n;
}

static void test_real(void)
{
    static const struct { uint8_t system; uint16_t code; uint8_t blocks; } there[] = {
        {0, 0x008B, 1}, {0, 0x184B, 36}, {0, 0x090F, 1}, {0, 0x108F, 1}, {0, 0x10CB, 1}, {0, 0x194B, 1}, {0, 0x234B, 1}, {0, 0x238B, 1},
        {1, 0x394B, 1}, {2, 0x004B, 1}, {0, 0x0048, 0}, {0, 0x00C8, 0}, {0, 0x0810, 0}, {0, 0x1108, 0}, {1, 0x39C9, 0}, {2, 0x0048, 0},
    };
    static card_t c[2];
    card_fel_side_t t;
    uint8_t p[80], want[80], got[256];
    card_fel_said_t said;
    uint32_t used = 0;

    make(&c[0], 3, false);
    c[0].fel.sys[0] = 0x0003, c[0].fel.sys[1] = 0xFE00, c[0].fel.sys[2] = 0x86A7;
    for (uint32_t i = 0; i < sizeof there / sizeof there[0]; i++) {
        service(&c[0], there[i].code, there[i].system, used, there[i].blocks, there[i].blocks != 0);
        used += there[i].blocks;
    }
    fill(&c[0], 0, used);
    lite(&c[1]);
    for (uint32_t i = 0; i < sizeof real / sizeof real[0]; i++) {
        card_t *of = &c[real[i].lite];
        card_fel_begin(&t, of);
        p[0] = real[i].code;
        memcpy(p + 1, of->fel.sys_idm[real[i].system], 8);
        uint32_t n = 9 + bytes_of(real[i].ask, p + 9), w = bytes_of(real[i].want, want), len = answer(&t, p, n, got, &said);
        CHECK(n <= 63 && (w ? len >= 10 + w && got[1] == p[0] + 1 && !memcmp(got + 2, p + 1, 8) && !memcmp(got + 10, want, w) : !len),
              "%s: %u bytes, %02X %02X", real[i].what, (unsigned)len, len > 11 ? got[10] : 0, len > 11 ? got[11] : 0);
        if (p[0] == 0x06 || (p[0] == 0x02 && !real[i].lite))
            same(&t, of, p, n, real[i].what);
    }
}

static void test_read_lite(void)
{
    static card_t c;
    card_fel_side_t t;
    uint8_t p[64], got[256];
    card_fel_said_t said;
    uint32_t n;

    lite(&c);
    card_fel_begin(&t, &c);
    n = read_of(p, &c, 0, 0x000B, (const uint16_t[]){0x88, 0x80, 0x87, 0x05}, 4, false);
    CHECK(answer(&t, p, n, got, &said) == 77 && said == CARD_FEL_READ && got[12] == 4 && !memcmp(got + 13, c.data + 0x880, 16) &&
              !memcmp(got + 61, c.data + 0x50, 16),
          "MC, RC, CK, S_PAD5");
    for (uint32_t i = 29; i < 61; i++)
        CHECK(!got[i], "RC and CK read as 00");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){1, 2, 3, 4, 5}, 5, false)) == 0xFFA2, "5 blocks");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){1, 2, 0x81}, 3, false)) == 0x04A8, "MAC");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){1, 0x91}, 2, false)) == 0x02B2, "MAC_A");
    CHECK(answer(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){0x81, 0x81, 1}, 3, false), got, &said) == 61 &&
              said == CARD_FEL_READ && !memcmp(got + 45, c.data + 16, 16),
          "MAC first");
    for (uint32_t i = 13; i < 45; i++)
        CHECK(!got[i], "MAC over nothing is 00");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){0x81, 1, 0x81}, 3, false)) == 0x04A8, "MAC, S_PAD1, MAC");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){0x81, 1, 0x91}, 3, false)) == 0x04B0, "MAC, then MAC_A");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){0x91, 0x81}, 2, false)) == 0x01B2, "MAC_A, then MAC");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x0009, (const uint16_t[]){0x81}, 1, false)) == 0x01A8, "0009: MAC");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x000B, (const uint16_t[]){1, 2, 3, 0x0F}, 4, false)) == 0x08A8, "0F");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x100B, (const uint16_t[]){1}, 1, false)) == 0x01A6, "another service");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x0009, (const uint16_t[]){1, 0x83}, 2, false)) == 0x02A8, "0009: D_ID");
    CHECK(status(&t, p, read_of(p, &c, 0, 0x0009, (const uint16_t[]){0x82, 0x88, 0x92}, 3, false)) == -1, "0009: ID, MC, STATE");
    p[9] = 2;
    CHECK(status(&t, p, 15) == 0xFFA1, "two services");

    /* every block by both services and both forms, for each bit of MC, and MC or all not known */
    for (uint32_t way = 0; way < 8 * 16 + 6; way++) {
        lite(&c);
        memset(c.known + 2 * 0x80, 0xFF, 2 * 0x21); /* a file may list any: MAC, CK and what does not exist */
        if (way < 128)
            c.data[0x880 + way / 8] ^= (uint8_t)(1u << way % 8);
        else if (way == 128)
            memset(c.data + 0x880, 0, 16);
        else if (way == 129)
            c.data[0x882] = 0, c.data[0x885] = 1;
        else if (way == 130)
            c.known[2 * 0x88 + 1] = 0x7F;
        else if (way == 131)
            memset(c.known, 0, sizeof c.known);
        else if (way == 132)
            memset(c.data + 0x880, 0xFF, 16);
        card_fel_begin(&t, &c);
        for (uint32_t code = 0; code < 0x60; code++) {
            for (uint16_t block = 0; block < 0x230; block++) {
                if (code != 9 && code != 11 && block)
                    break;
                n = read_of(p, &c, 0, (uint16_t)code, &block, 1, way & 1);
                if (!same(&t, &c, p, n, "Lite-S block"))
                    return;
            }
        }
        /* NDEF */
        bool ndef = way == 24;
        static const struct { uint16_t asked; uint16_t plain, with; } polls[] = {
            {0xFFFF, 0x88B4, 0x88B4}, {0x88B4, 0x88B4, 0x88B4}, {0xFFB4, 0x88B4, 0x88B4}, {0x88FF, 0x88B4, 0x88B4},
            {0x12FC, 0, 0x12FC},      {0x12FF, 0, 0x12FC},      {0xFFFC, 0, 0x12FC},      {0x0003, 0, 0},
        };
        for (uint32_t i = 0; i < sizeof polls / sizeof polls[0]; i++) {
            uint16_t want = ndef ? polls[i].with : polls[i].plain;
            uint32_t len = answer(&t, BYTES(0, (uint8_t)(polls[i].asked >> 8), (uint8_t)polls[i].asked, 1, 0), got, &said);
            CHECK(want ? said == CARD_FEL_POLLED && len == 20 && !memcmp(got + 2, idm, 8) && (got[18] << 8 | got[19]) == want
                       : said == CARD_FEL_SILENT,
                  "way %u: Polling %04X", (unsigned)way, polls[i].asked);
        }
    }
}

static uint32_t seed = 1;

static uint32_t any(uint32_t below)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % below;
}

/* a card as READ or a file could make it, its services in any order, some twice, some bytes not known */
static void any_card(card_t *c)
{
    if (!any(3)) {
        lite(c);
        for (uint32_t i = any(8); i--;)
            c->data[0x880 + any(13)] = (uint8_t)(any(2) ? any(256) : any(3) ? 0xFF : 1);
        for (uint32_t i = any(3) ? 0 : any(30); i--;)
            c->known[2 * any(0xA1)] = (uint8_t)any(256);
        return;
    }
    make(c, 1 + any(4), false);
    uint32_t services = any(4) ? any(12) : any(161), used = 0;
    for (uint32_t i = 0; i < services; i++) {
        uint32_t room = (4096 - services * 8) / 16 - used, blocks = any(4) ? any(6) : any(80);
        bool open = any(4);
        if (blocks > room || !open)
            blocks = blocks > room ? room : 0;
        service(c, (uint16_t)(any(8) << 6 | (8 + any(16))), (uint8_t)any(c->fel.systems), used, open ? blocks : 0, open);
        if (open)
            fill(c, used, blocks);
        used += open ? blocks : 0;
    }
    for (uint32_t i = any(3) ? 0 : any(20); i--;)
        c->known[any(2 * used + 1)] = (uint8_t)any(256);
}

/* mostly right ones for this card */
static uint32_t any_packet(const card_t *c, uint8_t p[80])
{
    bool is_lite = c->fel.ic == FEL_IC_LITE_S;
    uint32_t o = 0, system = any(c->fel.systems), m = any(8) ? 1 + any(is_lite ? 1 : 4) : any(18);
    uint32_t blocks = any(8) ? 1 + any(is_lite ? 4 : 15) : any(18), of[18];

    p[o++] = any(5) ? 0x06 : 0x02;
    memcpy(p + o, c->fel.sys_idm[system], 8);
    if (!any(20))
        p[1 + any(8)] ^= (uint8_t)(1u << any(8));
    o += 8;
    p[o++] = (uint8_t)m;
    for (uint32_t i = 0; i < m; i++) {
        uint16_t code = is_lite ? (any(2) ? 9 : 11) : (uint16_t)(any(8) << 6 | (8 + any(16)));
        of[i] = 4;
        for (uint32_t k = any(161), tries = 0; !is_lite && c->fel.services && any(12) && tries < 161; k++, tries++) {
            card_fel_service_t s = card_fel_service(c, k % c->fel.services);
            if (s.system == system && s.blocks) {
                code = s.code;
                of[i] = s.blocks;
                break;
            }
        }
        if (!any(40))
            code = (uint16_t)any(0x10000);
        p[o++] = (uint8_t)code;
        p[o++] = (uint8_t)(code >> 8);
    }
    if (p[0] == 0x06) {
        p[o++] = (uint8_t)blocks;
        for (uint32_t i = 0; i < blocks && o < 60; i++) {
            uint32_t order = m && any(50) ? any(m < 16 ? m : 16) : any(16);
            uint32_t block = is_lite ? (!any(30) ? any(256) : any(9) ? fel_lite_list[any(fel_lite_count)] : any(2) ? 0x81 : 0x91) : any(m ? of[order % m] : 1);
            if (!any(60))
                block = any(0x300);
            bool three = block > 0xFF || !any(3);
            p[o++] = (uint8_t)((three ? 0 : 0x80) | (any(100) ? 0 : any(8) << 4) | order);
            p[o++] = (uint8_t)block;
            if (three)
                p[o++] = (uint8_t)(block >> 8);
        }
    }
    if (!any(15)) {
        uint32_t more = any(4);
        memset(p + o, 0xA5, 4);
        o += more - 2;
    }
    return o;
}

static void test_any_read(void)
{
    card_t *c = malloc(sizeof *c);
    card_fel_side_t *t = malloc(sizeof *t);
    uint8_t p[80];
    uint32_t read = 0, refused = 0, silent = 0;

    seed = 7;
    for (uint32_t round = 0; round < 4000; round++) {
        any_card(c);
        card_fel_begin(t, c);
        for (uint32_t k = 0; k < 60; k++) {
            uint32_t n = any_packet(c, p);
            if (!same(t, c, p, n, "random"))
                goto end;
            if (p[0] == 0x06) {
                int s = status(t, p, n);
                read += s == -1;
                refused += s >= 0;
                silent += s == -2;
            }
        }
    }
end:
    CHECK(read > 40000 && refused > 20000 && silent > 5000, "read %u refused %u silent %u", (unsigned)read, (unsigned)refused,
          (unsigned)silent);
    free(t);
    free(c);
}

/* the main loop changes the card between the command and any byte of the answer */
static void test_changing(void)
{
    card_t *c = malloc(sizeof *c), *before = malloc(sizeof *c);
    card_fel_side_t *t = malloc(sizeof *t);
    uint8_t p[80], want[256];
    uint16_t blocks[15];

    for (uint32_t i = 0; i < 15; i++)
        blocks[i] = (uint16_t)(180 + i);
    for (uint32_t way = 0; way < 3; way++) {
        for (uint32_t at = 0; at <= 253; at++) {
            standard(before);
            *c = *before;
            card_fel_begin(t, c);
            uint32_t n = read_of(p, c, 0, 0x1A8B, blocks, 15, false), got = 0;
            CHECK(expect(c, p, n, want) == 253 && card_fel_packet(t, p, n, &a) == CARD_FEL_READ, "15 blocks");
            for (uint8_t b; got <= 256 && card_fel_next(t, &a, &b, 1); got++) {
                CHECK(b == want[got], "byte %u is not the card's", (unsigned)got);
                if (got + 1 != at)
                    continue;
                if (way == 0) { /* another card */
                    memset(c, 0, sizeof *c);
                    c->kind = CARD_CLASSIC;
                    memset(c->known, 0xFF, sizeof c->known);
                } else if (way == 1) { /* emptied */
                    memset(c->known, 0, sizeof c->known);
                } else { /* only the table: the answer stays */
                    memset(c->data + 16 * 231, 0xA5, 4096 - 16 * 231);
                    c->fel.services = 0;
                }
            }
            uint32_t whole = way == 2 || !at || at == 253 ? 253 : at < 13 ? 13 : 13 + (at - 13 + 15) / 16 * 16; /* blocks go whole */
            CHECK(got == whole && !card_fel_left(&a), "way %u, changed after %u: %u bytes", (unsigned)way, (unsigned)at, (unsigned)got);
        }
    }
    /* anything at all in it before the command, and again before the answer */
    seed = 3;
    for (uint32_t round = 0; round < 3000; round++) {
        any_card(c);
        card_fel_begin(t, c);
        *before = *c;
        for (uint32_t k = 0; k < 20; k++) {
            uint32_t n = any_packet(before, p);
            for (uint32_t i = any(3) * 40; i--;)
                c->data[4095 - any(1280)] = (uint8_t)any(256);
            c->fel.services = (uint8_t)any(256);
            c->fel.systems = (uint8_t)any(256);
            memset(c->known, any(2) ? 0xFF : 0, sizeof c->known);
            uint8_t *held = malloc(n ? n : 1);
            memcpy(held, p, n);
            card_fel_said_t s = card_fel_packet(t, held, n, &a);
            free(held);
            if (s == CARD_FEL_SILENT || s == CARD_FEL_OTHER)
                continue;
            for (uint32_t i = 0; i < 40; i++)
                ((uint8_t *)c)[any(sizeof *c)] = (uint8_t)any(256);
            uint32_t got = 0, m;
            uint8_t some[20];
            while ((m = card_fel_next(t, &a, some, 1 + any(20))) != 0)
                got += m;
            CHECK(got && got <= a.len + 1u && a.len <= 252, "%u of %u bytes", (unsigned)got, a.len);
        }
    }
    free(t);
    free(before);
    free(c);
}

/* any card, any packet; both on the heap at their exact size for the address sanitizer */
static void test_hostile(void)
{
    static const uint8_t first[] = {0x00, 0x04, 0x0C, 0x06, 0x08, 0x02, 0xFF};
    card_t *c = malloc(sizeof *c), *before = malloc(sizeof *c);
    card_fel_side_t *t = malloc(sizeof *t);
    card_fel_answer_t *said = malloc(sizeof *said);

    for (uint32_t round = 0; round < 3000; round++) {
        for (uint32_t i = 0; i < sizeof *c; i++)
            ((uint8_t *)c)[i] = (uint8_t)any(256);
        if (round % 2)
            c->fel.systems = (uint8_t)any(6);
        *before = *c;
        card_fel_begin(t, c);
        CHECK(t->systems <= 4 && !memcmp(before, c, sizeof *c), "%u systems", t->systems);
        for (uint32_t k = 0; k < 40; k++) {
            uint32_t n = any(3) ? any(20) : any(255), kept = n < CARD_FEL_COMMAND ? n : CARD_FEL_COMMAND;
            uint8_t *p = malloc(kept ? kept : 1);
            for (uint32_t i = 0; i < kept; i++)
                p[i] = (uint8_t)(any(4) ? any(256) : 0xFF);
            if (kept)
                p[0] = first[any(sizeof first)];
            if (kept >= 9 && any(2))
                memcpy(p + 1, t->idm[any(4)], 8);
            card_fel_said_t s = card_fel_packet(t, p, n, said);
            CHECK(s != CARD_FEL_POLLED || (n >= 5 && !p[0] && (said->len == 17 || said->len == 19)), "polled");
            CHECK(s != CARD_FEL_ANSWER || p[0] == 0x02 || (n >= 9 && n <= 63 && said->len >= 10 && said->len <= 18), "answer");
            CHECK(s != CARD_FEL_ANSWER || p[0] != 0x02 || (n >= said->len && n >= 12), "Request Service");
            CHECK(s != CARD_FEL_REFUSED || (n >= 13 && (p[0] == 0x06 || p[0] == 0x08) && said->len == 11 && said->data[9]),
                  "refused");
            CHECK((s != CARD_FEL_WRITE && s != CARD_FEL_SAME) || (p[0] == 0x08 && n >= 31 && n <= 63 && said->len == 11), "write");
            CHECK(s != CARD_FEL_READ || (p[0] == 0x06 && n >= 15 && said->len == 12 + 16 * said->data[11]), "read");
            free(p);
        }
    }
    free(said);
    free(t);
    free(before);
    free(c);
}

/* ---- writing, alone ---- */

static uint32_t model_touched[8], model_changed; /* since the card's begin */

static void model_begin(void)
{
    memset(model_touched, 0, sizeof model_touched);
    model_changed = 0;
}

static bool model_holds(const card_t *m, uint32_t block, const uint8_t *d)
{
    return known16(m, block) && !memcmp(m->data + 16 * block, d, 16);
}

static void model_put(card_t *m, uint32_t block, const uint8_t *d)
{
    if (m->fel.ic == FEL_IC_LITE_S && !(m->known[2 * block] & 1) && m->fel.services > 1)
        m->data[4096 - 16 + 4]++; /* the count of 000B, in the table's second line */
    memcpy(m->data + 16 * block, d, 16);
    m->known[2 * block] = m->known[2 * block + 1] = 0xFF;
}

static void model_count(uint32_t block)
{
    model_changed += !(model_touched[block / 32] >> block % 32 & 1);
    model_touched[block / 32] |= 1u << block % 32;
}

static int model_service(const card_t *m, uint32_t system, uint32_t code)
{
    for (uint32_t k = 0; k < m->fel.services; k++) {
        card_fel_service_t s = card_fel_service(m, k);
        if (s.code == code && s.system == system)
            return (int)k;
    }
    return -1;
}

static uint32_t le(const uint8_t *p, uint32_t n)
{
    uint32_t v = 0;

    while (n--)
        v = v << 8 | p[n];
    return v;
}

/* LSM table 4-6 and what docs/SIMULATE.md refuses, status 2 of the first entry; *d becomes what is stored */
static uint8_t lite_write_flags(const card_t *m, uint32_t blocks, uint32_t first, uint8_t d[16])
{
    static const uint8_t alone[] = {0x80, 0x82, 0x84, 0x86, 0x87, 0x88, 0x92};
    const uint8_t *mc = m->data + 0x880;
    bool user = first < 14, reg = first == 14, all = mc[2] == 0xFF, listed = user || reg, rw;

    for (uint32_t i = 0; i < sizeof alone; i++)
        listed |= alone[i] == first && (blocks == 1 || first == 0x86 || first == 0x87 || first == 0x92);
    if (!listed)
        return 0xA8;
    if (first == 0x80)
        return 0;
    if (!known16(m, 0x88))
        return 0xA8;
    rw = user || reg       ? le(mc, 2) >> first & 1
         : first == 0x82   ? all
         : first == 0x86 || first == 0x87 ? all || mc[5] == 1 : first == 0x92;
    if (!rw || (blocks == 1 && (first >= 0x84 || ((user || reg) && le(mc + 10, 2) >> first & 1))))
        return 0xA8;
    if (reg && (!known16(m, 14) || le(d, 4) > le(m->data + 0xE0, 4) || le(d + 4, 4) > le(m->data + 0xE4, 4)))
        return 0xA9;
    if ((user || reg) && le(mc + 8, 2) >> first & 1)
        return 0xB1;
    if (first == 0x82)
        memcpy(d, known16(m, 0x82) ? m->data + 0x820 : m->fel.idm, 8);
    return 0;
}

/* the answer to a write, which changes the model. waiting: blocks in the side's queue */
static uint32_t expect_write(card_t *m, const uint8_t *p, uint32_t n, uint32_t waiting, uint8_t out[256], card_fel_said_t *said)
{
    bool lite = m->fel.ic == FEL_IC_LITE_S, changes = false;
    uint32_t sv = p[9], b, at, order[2] = {0}, number[2] = {0};
    int system = -1;
    uint32_t of[2] = {0};
    uint8_t d[2][16];

    *said = CARD_FEL_SILENT;
    for (int i = (int)m->fel.systems - 1; i >= 0 && n > 8; i--) {
        if (!memcmp(p + 1, m->fel.sys_idm[i], 8))
            system = i;
    }
    if (system < 0 || n < (lite ? 15u : 13u) || n > 63)
        return 0;
    out[1] = 0x09;
    memcpy(out + 2, p + 1, 8);
    *said = CARD_FEL_REFUSED;
    if (!sv || sv > (lite ? 1u : 16u))
        return flags(out, 0xFF, 0xA1);
    b = 10 + 2 * sv < n ? p[10 + 2 * sv] : 256;
    if (!b || (b < 256 && b > (lite ? 2u : 15u)))
        return flags(out, 0xFF, 0xA2);
    at = 11 + 2 * sv;
    for (uint32_t i = 0; i < b && at < n; i++) {
        uint32_t size = p[at] >> 7 ? 2 : 3;
        if (i < 2 && at + size <= n) {
            order[i] = p[at];
            number[i] = le(p + at + 1, size - 1);
        }
        at += size;
        if (i + 1 == b && at + 16 * b <= n) /* what follows does not matter */
            memcpy(d, p + at, 16 * b), changes = true;
    }
    if (!changes) {
        *said = CARD_FEL_SILENT;
        return 0;
    }
    changes = false;
    for (uint32_t i = 0; i < b; i++) {
        uint8_t two = order[i] & 0x70 ? 0xA7 : (order[i] & 15) >= sv ? 0xA3 : 0;
        if (!two)
            two = service_expect(m, (uint32_t)system, le(p + 10 + 2 * (order[i] & 15), 2), true, &of[i]);
        if (!two && lite)
            two = !i ? lite_write_flags(m, b, number[0], d[0]) : number[i] == 0x91 ? 0xB2 : 0xA8;
        else if (!two && (number[i] >= card_fel_service(m, of[i]).blocks ||
                          card_fel_service(m, of[i]).first + number[i] >= card_fel_room(m)))
            two = 0xA8;
        if (two)
            return flags(out, bits[i], two);
    }
    if (lite) {
        bool wcnt = number[0] != 0x80 && known16(m, 0x90);
        uint8_t next[16];
        memcpy(next, m->data + 0x900, 16);
        uint32_t v = le(next, 3), top = m->data[0x882] == 0xFF ? 0xFFFFFF : 0xFFFE00;
        bool warn = wcnt && m->data[0x882] != 0xFF && v >= 0x2711;
        v += v < top;
        next[0] = (uint8_t)v, next[1] = (uint8_t)(v >> 8), next[2] = (uint8_t)(v >> 16);
        bool other = number[0] != 0x80 && !model_holds(m, number[0], d[0]), up = wcnt && !model_holds(m, 0x90, next);
        if ((other || up) && waiting + 1 + wcnt > 16)
            return flags(out, 0xFF, 0x70);
        if (other) {
            model_put(m, number[0], d[0]);
            model_count(number[0]);
        }
        if (up)
            model_put(m, 0x90, next);
        *said = other || up ? CARD_FEL_WRITE : CARD_FEL_SAME;
        return warn ? flags(out, 0xFF, 0x71) : flags(out, 0, 0);
    }
    uint32_t where[2][2], shows[2];
    for (uint32_t i = 0; i < b; i++) {
        card_fel_service_t s = card_fel_service(m, of[i]);
        where[i][0] = s.first + number[i];
        shows[i] = 1;
        int ro = model_service(m, (uint32_t)system, s.code + 2u);
        if (ro >= 0 && number[i] < card_fel_service(m, (uint32_t)ro).blocks) {
            where[i][1] = card_fel_service(m, (uint32_t)ro).first + number[i];
            shows[i] = 2;
        }
        for (uint32_t k = 0; k < shows[i]; k++)
            changes |= !model_holds(m, where[i][k], d[i]);
    }
    *said = changes ? CARD_FEL_WRITE : CARD_FEL_SAME;
    if (changes && waiting + b > 16) {
        *said = CARD_FEL_REFUSED;
        return flags(out, 0xFF, 0x70);
    }
    for (uint32_t i = 0; i < b; i++) {
        bool other = false;
        for (uint32_t k = 0; k < shows[i]; k++)
            other |= !model_holds(m, where[i][k], d[i]);
        for (uint32_t k = 0; k < shows[i] && other; k++)
            model_put(m, where[i][k], d[i]);
        if (other)
            model_count(where[i][0]);
    }
    return flags(out, 0, 0);
}

static card_fel_said_t last_said;
static uint32_t last_flags; /* of wrote(); 0 also without an answer */

static uint32_t waiting(const card_fel_side_t *t)
{
    return (uint8_t)(t->puts - t->settled);
}

/* a write to the side and to the model */
static bool wrote(card_fel_side_t *t, card_t *m, const uint8_t *p, uint32_t n, const char *what)
{
    uint8_t want[256], got[256];
    card_fel_said_t said, expected;
    uint32_t w = expect_write(m, p, n, waiting(t), want, &expected), g = answer(t, p, n, got, &said);
    bool ok = w == g && !memcmp(want, got, w) && said == expected && t->changed == model_changed;

    CHECK(ok, "%s: %u bytes, %02X %02X, said %d, %u changed; not %u, %02X %02X, %d, %u", what, (unsigned)g, g > 11 ? got[10] : 0,
          g > 11 ? got[11] : 0, said, t->changed, (unsigned)w, w > 11 ? want[10] : 0, w > 11 ? want[11] : 0, expected,
          (unsigned)model_changed);
    last_said = said;
    last_flags = g > 11 ? (uint32_t)(got[10] << 8 | got[11]) : 0;
    return ok;
}

static void settle_all(card_fel_side_t *t)
{
    while (card_fel_settle(t)) {
    }
}

/* the whole card, byte by byte */
static bool like(card_fel_side_t *t, const card_t *c, const card_t *m, const char *what)
{
    settle_all(t);
    bool ok = !memcmp(c, m, sizeof *c);
    CHECK(ok, "%s: the card is not the model", what);
    return ok;
}

/* Write Without Encryption: one service, blocks of 2 bytes or 3 */
static uint32_t write_of(uint8_t *p, const card_t *c, uint32_t system, uint16_t code, const uint16_t *blocks, uint32_t n, bool three,
                         const uint8_t *data)
{
    uint32_t o = read_of(p, c, system, code, blocks, n, three);

    p[0] = 0x08;
    memcpy(p + o, data, 16 * n);
    return o + 16 * n;
}

static int write_status(card_fel_side_t *t, const uint8_t *p, uint32_t n)
{
    uint8_t got[256];
    card_fel_said_t said;

    return answer(t, p, n, got, &said) ? got[10] << 8 | got[11] : -1;
}

/* systems 0003 and FE00. 1009 and 100B show the same, of 100B a block less is kept; 2009 alone; one of each other kind */
static void overlapping(card_t *c)
{
    make(c, 2, false);
    service(c, 0x1009, 0, 0, 12, true);
    service(c, 0x100B, 0, 12, 11, true);
    service(c, 0x2009, 0, 23, 40, true);
    service(c, 0x3008, 0, 0, 0, false);
    service(c, 0x300A, 0, 0, 0, false);
    service(c, 0x400D, 0, 63, 3, true);
    service(c, 0x400F, 0, 66, 3, true);
    service(c, 0x5011, 0, 69, 1, true);
    service(c, 0x5013, 0, 70, 1, true);
    service(c, 0x5015, 0, 71, 1, true);
    service(c, 0x5017, 0, 72, 1, true);
    service(c, 0x1009, 1, 73, 2, true);
    service(c, 0x100B, 1, 75, 2, true);
    service(c, 0x600B, 0, 77, 1, true);
    fill(c, 0, 12);
    for (uint32_t i = 0; i < 11; i++)
        card_put(c, 16 * (12 + i), c->data + 16 * i, 16);
    fill(c, 23, 55);
}

static void test_write_standard(void)
{
    static card_t c, m;
    card_fel_side_t t;
    uint8_t p[256], d[48];
    uint32_t n;

    for (uint32_t i = 0; i < sizeof d; i++)
        d[i] = (uint8_t)(0xC0 + i);
    overlapping(&c);
    m = c;
    CHECK(card_fel_takes(&c), "takes");
    card_fel_begin(&t, &c);
    model_begin();

    /* by hand: two blocks, in both services at once, while they wait and after it */
    n = write_of(p, &c, 0, 0x1009, (const uint16_t[]){2, 11}, 2, false, d);
    CHECK(n == 49 && write_status(&t, p, n) == 0 && a.len == 11 && a.data[0] == 0x09 && !memcmp(a.data + 1, idm, 8) &&
              a.after_us == CARD_FEL_SOON_US && t.changed == 2,
          "two blocks");
    CHECK(!memcmp(&c, &m, sizeof c), "not before the main loop takes them");
    for (uint32_t after = 0; after < 2; after++) {
        uint8_t got[256];
        card_fel_said_t said;
        n = read_of(p, &c, 0, 0x100B, (const uint16_t[]){2, 3}, 2, false);
        CHECK(answer(&t, p, n, got, &said) == 45 && !memcmp(got + 13, d, 16) && !memcmp(got + 29, c.data + 48, 16), "by 100B");
        n = read_of(p, &c, 0, 0x1009, (const uint16_t[]){11, 2}, 2, false);
        CHECK(answer(&t, p, n, got, &said) == 45 && !memcmp(got + 13, d + 16, 16) && !memcmp(got + 29, d, 16), "by 1009");
        n = read_of(p, &c, 1, 0x1009, (const uint16_t[]){1}, 1, false);
        CHECK(answer(&t, p, n, got, &said) == 29 && !memcmp(got + 13, m.data + 16 * 74, 16), "the other system");
        settle_all(&t);
    }
    memcpy(m.data + 16 * 2, d, 16);
    memcpy(m.data + 16 * 14, d, 16);
    memcpy(m.data + 16 * 11, d + 16, 16);
    CHECK(!memcmp(&c, &m, sizeof c), "the card");

    /* every service, each block and those behind the end */
    static const struct { uint8_t system; uint16_t code; int want; } cases[] = {
        {0, 0x1009, 0}, {0, 0x2009, 0}, {1, 0x1009, 0}, {0, 0x100B, 0x01A5}, {0, 0x3008, 0x01A5}, {0, 0x300A, 0x01A5}, {0, 0x3009, 0x01A6},
        {0, 0x400D, 0x01A5}, {0, 0x400F, 0x01A5}, {0, 0x5011, 0x01A5}, {0, 0x5013, 0x01A5}, {0, 0x5015, 0x01A5}, {0, 0x5017, 0x01A5},
        {0, 0x600B, 0x01A5}, {0, 0x6009, 0x01A6}, {1, 0x2009, 0x01A6}, {0, 0x0000, 0x01A5}, {0, 0xFFFF, 0x01A6}, {0, 0x0009, 0x01A6},
    };
    for (uint32_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (uint32_t block = 0; block < 45; block++) {
            uint16_t number = (uint16_t)(block < 44 ? block : 0x100);
            d[0] = (uint8_t)(i * 45 + block);
            n = write_of(p, &c, cases[i].system, cases[i].code, &number, 1, block & 1, d);
            uint8_t before = t.puts;
            int s = write_status(&t, p, n), beyond = number >= (cases[i].system ? 2 : cases[i].code == 0x1009 ? 12 : 40);
            CHECK(s == (cases[i].want ? cases[i].want : beyond ? 0x01A8 : 0) && (!s || before == t.puts), "%04X block %u: %04X",
                  cases[i].code, number, s);
            uint8_t want[256];
            card_fel_said_t said;
            expect_write(&m, p, n, 0, want, &said);
            settle_all(&t);
        }
        CHECK(!memcmp(&c, &m, sizeof c), "after %04X", cases[i].code);
    }

    /* all or nothing: the second in error; the same block twice; what is there already */
    card_fel_begin(&t, &c);
    model_begin();
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){5, 40}, 2, false, d);
    CHECK(wrote(&t, &m, p, n, "second beyond") && !t.puts && write_status(&t, p, n) == 0x02A8, "second beyond");
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){7, 7}, 2, false, d);
    CHECK(wrote(&t, &m, p, n, "one twice") && t.changed == 1 && like(&t, &c, &m, "one twice") && !memcmp(c.data + 16 * 30, d + 16, 16), "the last one stays");
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){7}, 1, false, d + 16);
    CHECK(wrote(&t, &m, p, n, "the same") && card_fel_packet(&t, p, n, &a) == CARD_FEL_SAME && t.changed == 1 && !waiting(&t), "the same");
    memset(c.data + 16 * 14, 0, 16); /* the two services differ: a file made elsewhere */
    m = c;
    n = write_of(p, &c, 0, 0x1009, (const uint16_t[]){2}, 1, false, c.data + 32);
    CHECK(wrote(&t, &m, p, n, "only the other differs") && t.changed == 2 && like(&t, &c, &m, "only the other differs"), "both");
    /* a block that is not known */
    memset(c.known + 2 * 25, 0, 2);
    m = c;
    n = read_of(p, &c, 0, 0x2009, (const uint16_t[]){2}, 1, false);
    CHECK(status(&t, p, n) == 0x01A8, "not known");
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){2}, 1, false, d);
    CHECK(wrote(&t, &m, p, n, "not known"), "taken");
    for (uint32_t i = 0; i < 2; i++) {
        n = read_of(p, &c, 0, 0x2009, (const uint16_t[]){2}, 1, false);
        CHECK(status(&t, p, n) == -1, "known now");
        like(&t, &c, &m, "known now");
    }

    /* a full queue: nothing of the command is taken, reads and equal writes go on */
    card_fel_begin(&t, &c);
    model_begin();
    for (uint32_t i = 0; i < 15; i++) {
        d[1] = (uint8_t)i;
        n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){(uint16_t)(i % 4)}, 1, false, d);
        CHECK(wrote(&t, &m, p, n, "queue") && waiting(&t) == i + 1, "waits: %u", (unsigned)i);
    }
    CHECK(t.changed == 4, "%u changed", t.changed);
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){20, 21}, 2, false, d);
    CHECK(wrote(&t, &m, p, n, "one place") && write_status(&t, p, n) == 0xFF70 && waiting(&t) == 15, "two do not fit");
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){20}, 1, false, d);
    CHECK(wrote(&t, &m, p, n, "the last place") && waiting(&t) == 16 && write_status(&t, p, n) == 0, "one does, and again");
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){21}, 1, false, d);
    CHECK(write_status(&t, p, n) == 0xFF70, "full");
    for (uint32_t i = 0; i < 4; i++) {
        uint16_t b = (uint16_t)i;
        n = read_of(p, &m, 0, 0x2009, &b, 1, false);
        same(&t, &m, p, n, "the newest of block");
    }
    n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){21}, 1, false, d);
    CHECK(card_fel_settle(&t) && wrote(&t, &m, p, n, "a place again") && waiting(&t) == 16, "a place again");
    like(&t, &c, &m, "the queue");
    CHECK(!card_fel_settle(&t), "empty");

    /* counts, every length, every first byte of an element */
    for (uint32_t services = 0; services < 256; services++) {
        memset(p, 0, sizeof p);
        p[0] = 0x08;
        memcpy(p + 1, c.fel.sys_idm[0], 8);
        p[9] = (uint8_t)services;
        for (n = 9; n <= 80; n++)
            wrote(&t, &m, p, n, "services");
    }
    for (uint32_t blocks = 0; blocks < 256; blocks++) {
        for (uint32_t k = 0; k < 2; k++) {
            n = write_of(p, &c, 0, 0x2009, (const uint16_t[]){1, 2}, 2, k, d);
            p[12] = (uint8_t)blocks;
            for (uint32_t less = 0; less < 40; less++)
                wrote(&t, &m, p, n - less, "blocks");
            settle_all(&t);
        }
    }
    for (uint32_t first = 0; first < 256; first++) {
        for (uint32_t services = 1; services <= 2; services++) {
            const uint8_t head[] = {(uint8_t)services, 0x09, 0x20, 0x09, 0x10};
            memcpy(p + 9, head, 1 + 2 * services);
            n = 10 + 2 * services;
            p[n++] = 2;
            p[n++] = 0x80, p[n++] = 1;
            p[n++] = (uint8_t)first, p[n++] = 9;
            if (first < 0x80)
                p[n++] = 0;
            d[0] = (uint8_t)first;
            memcpy(p + n, d, 32);
            uint32_t mode = first >> 4 & 7, order = first & 15;
            CHECK(wrote(&t, &m, p, n + 32, "element"), "element %02X", (unsigned)first);
            settle_all(&t);
            CHECK(write_status(&t, p, n + 32) == (mode ? 0x02A7 : order >= services ? 0x02A3 : 0), "element %02X, %u services",
                  (unsigned)first, (unsigned)services);
        }
    }
    like(&t, &c, &m, "Standard");

    standard(&c); /* none with 09 but one without blocks */
    CHECK(!card_fel_takes(&c), "nothing to write to");
    make(&c, 2, false);
    CHECK(!card_fel_takes(&c), "no services");
    service(&c, 0x1009, 0, 0, 1, true);
    CHECK(card_fel_takes(&c), "one block");
    c.kind = CARD_NONE;
    CHECK(!card_fel_takes(&c), "no FeliCa");
}

static void test_write_lite(void)
{
    static card_t c, m;
    card_fel_side_t t;
    uint8_t p[64], d[32], got[256];
    card_fel_said_t said;
    uint32_t n;

    for (uint32_t i = 0; i < 32; i++)
        d[i] = (uint8_t)(0x31 + 5 * i);
    lite(&c);
    memcpy(c.data + 0x900, "\x00\xFE\xFF\0\0\0\0\0\0\0\0\0\0\0\0", 16);
    memset(c.data + 0xE0, 0xFF, 16);
    m = c;
    card_fel_begin(&t, &c);
    /* the example of LSM 7.3.7: S_PAD5 */
    n = write_of(p, &c, 0, 0x0009, (const uint16_t[]){5}, 1, false, d);
    CHECK(n == 31 && !memcmp(p + 9, "\x01\x09\x00\x01\x80\x05", 6) && write_status(&t, p, n) == 0 && t.changed == 1 && waiting(&t) == 2, "S_PAD5");
    n = read_of(p, &c, 0, 0x000B, (const uint16_t[]){5, 0x90}, 2, false);
    CHECK(answer(&t, p, n, got, &said) == 45 && !memcmp(got + 13, d, 16) && !memcmp(got + 29, "\x01\xFE\xFF", 4), "it and WCNT");
    settle_all(&t);
    memcpy(m.data + 0x50, d, 16);
    m.data[0x900] = 1;
    CHECK(!memcmp(&c, &m, sizeof c), "the card");
    /* RC: taken, 00 in a read, nothing changes, WCNT neither */
    n = write_of(p, &c, 0, 0x0009, (const uint16_t[]){0x80}, 1, false, d);
    CHECK(card_fel_packet(&t, p, n, &a) == CARD_FEL_SAME && !waiting(&t) && !memcmp(&c, &m, sizeof c), "RC");
    /* ID: IDd stays */
    n = write_of(p, &c, 0, 0x0009, (const uint16_t[]){0x82}, 1, false, d);
    CHECK(!write_status(&t, p, n), "ID");
    settle_all(&t);
    CHECK(!memcmp(c.data + 0x820, m.data + 0x820, 8) && !memcmp(c.data + 0x828, d + 8, 8) && c.data[0x900] == 2, "IDd stays");
    /* REG: down by one, not up; either half */
    static const struct { uint32_t a, b; int want; } regs[] = {
        {0xFFFFFFFF, 0xFFFFFFFE, 0}, {0x01000000, 0x00FFFFFF, 0}, {0x01000001, 0, 0x01A9}, {0, 0x01000000, 0x01A9}, {0x00FFFFFF, 0x00FFFFFF, 0},
        {0x00FFFFFF, 0x00FFFFFF, 0}, {0x000000FF, 0x00FFFFFE, 0}, {0x00000100, 0, 0x01A9}, {0, 0, 0}, {0, 1, 0x01A9}, {1, 0, 0x01A9},
    };
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++) {
        uint8_t r[16] = {(uint8_t)regs[i].a, (uint8_t)(regs[i].a >> 8), (uint8_t)(regs[i].a >> 16), (uint8_t)(regs[i].a >> 24),
                         (uint8_t)regs[i].b, (uint8_t)(regs[i].b >> 8), (uint8_t)(regs[i].b >> 16), (uint8_t)(regs[i].b >> 24), (uint8_t)i};
        n = write_of(p, &c, 0, 0x0009, (const uint16_t[]){0x0E}, 1, false, r);
        int s = write_status(&t, p, n);
        CHECK(s == regs[i].want, "REG %u: %04X", (unsigned)i, s); /* some while the last one waits */
        if (i % 3 == 0)
            settle_all(&t);
        if (!s)
            CHECK(status(&t, p, read_of(p, &c, 0, 0x0009, (const uint16_t[]){0x0E}, 1, false)) == -1 && !memcmp(a.now, r, 16), "REG %u", (unsigned)i);
    }

    /* WCNT: the ends and the warning, MC_ALL FF and 00 */
    static const struct { uint32_t is, then[2]; int says[2]; } counts[] = {
        {0, {1, 1}, {0, 0}}, {0x2710, {0x2711, 0x2711}, {0, 0}}, {0x2711, {0x2712, 0x2712}, {0, 0xFF71}},
        {0xFFFDFF, {0xFFFE00, 0xFFFE00}, {0, 0xFF71}}, {0xFFFE00, {0xFFFE01, 0xFFFE00}, {0, 0xFF71}},
        {0xFFFFFE, {0xFFFFFF, 0xFFFFFE}, {0, 0xFF71}}, {0xFFFFFF, {0xFFFFFF, 0xFFFFFF}, {0, 0xFF71}}, {0x00FFFF, {0x010000, 0x010000}, {0, 0xFF71}},
    };
    for (uint32_t issued = 0; issued < 2; issued++) {
        for (uint32_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
            c.data[0x882] = issued ? 0x00 : 0xFF;
            uint8_t v[16] = {(uint8_t)counts[i].is, (uint8_t)(counts[i].is >> 8), (uint8_t)(counts[i].is >> 16), 7};
            card_put(&c, 0x900, v, 16);
            m = c;
            card_fel_begin(&t, &c);
            model_begin();
            d[0]++;
            n = write_of(p, &c, 0, 0x0009, (const uint16_t[]){3}, 1, false, d);
            CHECK(write_status(&t, p, n) == counts[i].says[issued] && t.changed == 1, "WCNT %06X", (unsigned)counts[i].is);
            settle_all(&t);
            CHECK(le(c.data + 0x900, 3) == counts[i].then[issued] && c.data[0x903] == 7 && !memcmp(c.data + 0x30, d, 16), "WCNT %06X: %06X",
                  (unsigned)counts[i].is, (unsigned)le(c.data + 0x900, 3));
        }
    }

    /* every block, every bit of MC, one block and with a second one; MC, WCNT, ID, REG or all not known */
    for (uint32_t way = 0; way < 13 * 8 + 9; way++) {
        for (uint32_t three = 0; three < 2; three++) {
            lite(&c);
            if (way < 104)
                c.data[0x880 + way / 8] ^= (uint8_t)(1u << way % 8);
            else if (way == 104)
                memset(c.data + 0x880, 0, 16);
            else if (way == 105)
                c.data[0x882] = 0, c.data[0x885] = 1;
            else if (way == 106)
                memset(c.data + 0x880, 0xFF, 16);
            else if (way == 107)
                c.data[0x882] = 0;
            else if (way < 112)
                memset(c.known + 2 * (const uint8_t[]){0x88, 0x90, 0x82, 0x0E}[way - 108], 0, 2);
            else
                memset(c.known, 0, sizeof c.known);
            m = c;
            card_fel_begin(&t, &c);
            model_begin();
            CHECK(card_fel_takes(&c) == (way != 104 && way != 108 && way != 112), "way %u: takes", (unsigned)way);
            for (uint32_t code = 0; code < 0x60; code++) {
                for (uint16_t block = 0; block < 0x230; block++) {
                    if (code != 9 && block)
                        break;
                    uint16_t two[2] = {block, block % 7 ? 0x91 : 0x05};
                    for (uint32_t count = 1; count <= 2; count++) {
                        for (uint32_t i = 0; i < 16; i++)
                            d[i] = (uint8_t)(block + way + count + i);
                        if (block == 0x0E)
                            d[3] = d[7] = 0;
                        n = write_of(p, &c, 0, (uint16_t)code, two, count, three, d);
                        if (!wrote(&t, &m, p, n, "Lite-S block"))
                            return;
                        if (block % 2) /* some while others wait */
                            settle_all(&t);
                    }
                }
            }
            if (!like(&t, &c, &m, "Lite-S"))
                return;
        }
    }
}

/* mostly right ones for this card */
static uint32_t any_write(const card_t *c, uint8_t p[80])
{
    bool is_lite = c->fel.ic == FEL_IC_LITE_S;
    uint32_t o = 0, system = any(c->fel.systems), m = any(12) ? 1 + any(is_lite ? 1 : 3) : any(18), blocks = any(12) ? 1 + (any(3) == 0) : any(5), of[18];
    uint32_t data[2] = {0};

    p[o++] = 0x08;
    memcpy(p + o, c->fel.sys_idm[system], 8);
    if (!any(30))
        p[1 + any(8)] ^= (uint8_t)(1u << any(8));
    o += 8;
    p[o++] = (uint8_t)m;
    uint32_t first[18];
    for (uint32_t i = 0; i < m; i++) {
        uint16_t code = is_lite ? (any(15) ? 9 : 11) : (uint16_t)(any(8) << 6 | (8 + any(16)));
        of[i] = 4;
        first[i] = 0;
        for (uint32_t k = any(161), tries = 0; !is_lite && c->fel.services && tries < 161; k++, tries++) {
            card_fel_service_t s = card_fel_service(c, k % c->fel.services);
            if (s.system == system && s.blocks && (s.code % 64 == 9 || !any(40))) {
                code = s.code;
                of[i] = s.blocks;
                first[i] = s.first;
                break;
            }
        }
        if (!any(40))
            code = (uint16_t)any(0x10000);
        p[o++] = (uint8_t)code;
        p[o++] = (uint8_t)(code >> 8);
    }
    p[o++] = (uint8_t)blocks;
    for (uint32_t i = 0; i < blocks; i++) {
        uint32_t order = m && any(50) ? any(m < 16 ? m : 16) : any(16);
        uint32_t block = is_lite ? (i ? 0x91 : any(8) ? any(15) : any(5) ? fel_lite_list[any(fel_lite_count)] : any(256)) : any(m ? of[order % m] : 1);
        if (!any(60))
            block = any(0x300);
        bool three = block > 0xFF || !any(3);
        p[o++] = (uint8_t)((three ? 0 : 0x80) | (any(100) ? 0 : any(8) << 4) | order);
        p[o++] = (uint8_t)block;
        if (three)
            p[o++] = (uint8_t)(block >> 8);
        if (i < 2)
            data[i] = ((is_lite || !m ? 0 : first[order % m]) + block) % 200;
    }
    for (uint32_t i = 0; i < blocks && i < 3; i++) {
        if (i < 2 && !any(4)) /* what is there */
            memcpy(p + o, c->data + 16 * data[i], 16);
        else
            for (uint32_t k = 0; k < 16; k++)
                p[o + k] = (uint8_t)(any(3) ? any(256) : 0);
        o += 16;
        if (o > 64)
            break;
    }
    if (!any(15))
        o += any(4) - 2;
    return o < 80 ? o : 79;
}

static bool loads(const card_t *c);

static void test_any_write(void)
{
    card_t *c = malloc(sizeof *c), *m = malloc(sizeof *m);
    card_fel_side_t *t = malloc(sizeof *t);
    uint8_t p[96];
    uint32_t wrote_n = 0, equal = 0, refused = 0, full = 0, silent = 0;

    seed = 11;
    for (uint32_t round = 0; round < 4000; round++) {
        any_card(c);
        if (c->fel.ic == FEL_IC_LITE_S) { /* as READ and a file count them */
            card_fel_service_t s = card_fel_service(c, 1);
            s.blocks = (uint16_t)fel_blocks_read(c);
            card_fel_set(c, 1, &s);
        }
        *m = *c;
        bool takes = card_fel_takes(c);
        card_fel_begin(t, c);
        model_begin();
        for (uint32_t k = 0; k < 80; k++) {
            memset(p, 0, sizeof p);
            uint32_t n = any(4) ? any_write(m, p) : any_packet(m, p);
            if (p[0] != 0x08) { /* a read shows what was written, settled or not */
                if (!same(t, m, p, n, "a read between"))
                    goto end;
            } else {
                uint32_t changed = t->changed;
                if (!wrote(t, m, p, n, "random"))
                    goto end;
                silent += last_said == CARD_FEL_SILENT;
                refused += last_said == CARD_FEL_REFUSED;
                full += last_flags == 0xFF70;
                equal += last_said == CARD_FEL_SAME;
                wrote_n += t->changed != changed;
                CHECK(takes || t->changed == changed, "a card that takes nothing");
            }
            for (uint32_t i = any(8) ? any(3) * !(round & 1) : any(20); i-- && card_fel_settle(t);) {
            }
        }
        if (!like(t, c, m, "random"))
            break;
        if (round % 8 == 0)
            CHECK(loads(c), "round %u: the saved file", (unsigned)round);
    }
end:
    CHECK(wrote_n > 10000 && equal > 2000 && refused > 10000 && full > 400 && silent > 3000,
          "changed %u equal %u refused %u full %u silent %u", (unsigned)wrote_n, (unsigned)equal, (unsigned)refused, (unsigned)full,
          (unsigned)silent);
    free(t);
    free(m);
    free(c);
}

/* saved and loaded: the same blocks */
static bool loads(const card_t *c)
{
    static card_t back;
    static cardfile_t f;
    char line[CARDFILE_LINE];
    uint32_t n;

    cardfile_begin(&f, &back, FILE_NFC);
    for (uint32_t i = 0; (n = felica_file_line(c, i, line)) != 0; i++)
        cardfile_feed(&f, (const uint8_t *)line, n);
    const char *why = cardfile_end(&f);
    if (why) {
        printf("  not loaded: %s\n", why);
        return false;
    }
    if (back.fel.services != c->fel.services || fel_blocks_read(&back) != fel_blocks_read(c))
        return false;
    for (uint32_t k = 0, s, b, s2, b2; k < fel_blocks_read(c); k++) {
        const uint8_t *one, *two;
        if (!fel_block_at(c, k, &s, &b, &one) || !fel_block_at(&back, k, &s2, &b2, &two) || s != s2 || b != b2 || memcmp(one, two, 16))
            return false;
    }
    return true;
}

/* the main loop settles while an answer goes out: at each byte, and stopped in the middle of a block */
static void test_settling(void)
{
    static card_t c, m;
    card_fel_side_t t;
    uint8_t p[80], d[32], want[256];
    uint16_t blocks[15];

    for (uint32_t at = 0; at <= 253; at++) {
        for (uint32_t half = 0; half < 2; half++) {
            overlapping(&c);
            m = c;
            card_fel_begin(&t, &c);
            model_begin();
            for (uint32_t i = 0; i < 8; i++) {
                for (uint32_t k = 0; k < 32; k++)
                    d[k] = (uint8_t)(at + 31 * i + 7 * k);
                CHECK(wrote(&t, &m, p, write_of(p, &c, 0, 0x2009, (const uint16_t[]){(uint16_t)(2 * i), (uint16_t)(2 * i + 1)}, 2, false, d), "settling"), "written");
            }
            for (uint32_t i = 0; i < 15; i++)
                blocks[i] = (uint16_t)(14 - i);
            uint32_t n = read_of(p, &c, 0, 0x2009, blocks, 15, false), got = 0;
            CHECK(expect(&m, p, n, want) == 253 && card_fel_packet(&t, p, n, &a) == CARD_FEL_READ, "15 blocks");
            bool good = true;
            for (uint8_t b; got <= 256 && card_fel_next(&t, &a, &b, 1); got++) {
                good &= b == want[got];
                if (got < at)
                    continue;
                if (half && waiting(&t)) { /* the oldest is half in the card */
                    const card_fel_put_t *w = &t.put[t.settled % CARD_FEL_PUTS];
                    card_put(&c, 16u * w->block, w->data, 1 + got % 15);
                    if (got % 4)
                        continue;
                }
                card_fel_settle(&t);
            }
            CHECK(good && got == 253, "from byte %u: a block that is neither old nor new", (unsigned)at);
            like(&t, &c, &m, "settling");
        }
    }

    /* another card in memory: nothing goes into it */
    CHECK(wrote(&t, &m, p, write_of(p, &c, 0, 0x2009, (const uint16_t[]){1, 2}, 2, false, d), "written") && waiting(&t) == 2, "written");
    memset(&c, 0x5A, sizeof c);
    c.kind = CARD_CLASSIC;
    m = c;
    like(&t, &c, &m, "another card");

    /* the table becomes anything after the command: the blocks stay in front of it */
    card_t *h = malloc(sizeof *h), *before = malloc(sizeof *h);
    seed = 5;
    for (uint32_t round = 0; round < 3000; round++) {
        any_card(h);
        card_fel_begin(&t, h);
        *before = *h;
        for (uint32_t k = 0; k < 20; k++) {
            memset(p, 0, sizeof p);
            uint32_t n = any_write(before, p);
            for (uint32_t i = any(3) * 40; i--;)
                h->data[4095 - any(1280)] = (uint8_t)any(256);
            h->fel.services = (uint8_t)any(256);
            uint8_t *held = malloc(n);
            memcpy(held, p, n);
            card_fel_said_t s = card_fel_packet(&t, held, n, &a);
            free(held);
            CHECK(s == CARD_FEL_SILENT || s == CARD_FEL_REFUSED || s == CARD_FEL_WRITE || s == CARD_FEL_SAME, "said %d", s);
            uint8_t table[1280];
            uint32_t from = t.lite ? 0xA10 : 16u * t.room;
            memcpy(table, h->data + 4096 - sizeof table, sizeof table);
            static card_t rest;
            rest = *h;
            settle_all(&t);
            if (!t.lite && from >= 4096 - sizeof table)
                CHECK(!memcmp(table + from - (4096 - sizeof table), h->data + from, 4096 - from), "into the table");
            memcpy(rest.data, h->data, sizeof rest.data);
            memcpy(rest.known, h->known, sizeof rest.known);
            CHECK(!memcmp(&rest, h, sizeof rest), "behind the blocks");
        }
    }
    free(before);
    free(h);
}

/* the app's own reader asks for the numbers */
static void test_round_trip(void)
{
    for (uint32_t systems = 1; systems <= 4; systems++) {
        card_fel_side_t t;
        fel_poll_t p;
        fel_rx_t rx;
        uint16_t got[8];
        uint32_t n = 0;
        uint8_t mode = 9, v;

        make(&card, systems, false);
        card_fel_begin(&t, &card);
        fake_plat_reset();
        fake_rf_reset();
        fake_version = FEL_CHIP;
        fake_now = 1000;
        fake_fel_reset();
        fake_fel.imitated = &t;
        fake_fel.present = true;
        fm_power(0, true);
        for (uint32_t i = 0, on = fake_now; i < 100 && fm_boot_step(0, fake_now, on, &v) != FM_UP; i++)
            fake_now++;
        fm_config(0);
        fel_enter(0, FEL_212);
        fake_now += FEL_FIELD_MS;
        for (uint32_t i = 0; i < systems; i++) {
            fel_card_t c = {.reader = 0};
            CHECK(fel_polling(0, codes[i], 1, 0, &p, &rx) == FEL_OK && !memcmp(p.idm, card.fel.sys_idm[i], 8) &&
                      !memcmp(p.pmm, pmm, 8) && p.has_req && (p.req[0] << 8 | p.req[1]) == codes[i],
                  "Polling %04X", codes[i]);
            memcpy(c.idm, p.idm, 8);
            memcpy(c.pmm, p.pmm, 8);
            fake_now++;
            CHECK(fel_request_response(&c, &mode) == FEL_OK && !mode, "Request Response");
            fake_now++;
            CHECK(fel_request_systems(&c, got, 8, &n) == FEL_OK && n == systems && !memcmp(got, codes, 2 * systems),
                  "Request System Code: %u", (unsigned)n);
            fake_now++;
        }
        CHECK(fel_polling(0, FEL_SYS_ANY, 0, 0, &p, &rx) == FEL_OK && !p.has_req && !memcmp(p.idm, idm, 8), "any system");
        fake_now += 5;
        CHECK(fel_polling(0, 0x1234, 1, 0, &p, &rx) == FEL_NONE, "a system it does not have");
        CHECK(!fake_violations && !fake_fel.violations, "%u violations", (unsigned)fake_violations);
        fm_power(0, false);
    }
}

/* ---- through the chip ---- */

static void run(uint32_t ms) /* the main loop and the interrupt */
{
    for (uint32_t i = 0; i < ms; i++) {
        fake_cm_run(1000);
        app_step(fake_now, true);
        cmd_step();
    }
}

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; cmd_busy() && i < 10000; i++)
        run(1);
    return out;
}

#define HAS(line, part) CHECK(strstr(say(line), part) != NULL, "%s: %s", line, out)
#define OK(line)        HAS(line, "ok\r\n")

static void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    memset(iflash, 0xFF, sizeof iflash);
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_freq_reset();
    fake_now = 1000;
    if (!have) {
        app_init();
        app_setup();
        for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
            app_step(fake_now += 10, true);
        memcpy(made, spi, sizeof made);
        have = true;
    }
    memcpy(spi, made, sizeof made);
    fake_now = 1000;
    fake_card_mode = fake_cm_strict = true;
    app_init();
    cmd_init();
}

static cm_counts_t counts(void)
{
    cm_counts_t k;

    cm_counts(&k);
    return k;
}


static void begin_card(void)
{
    unit();
    *memcard_writable() = card;
    memcard_new();
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && sim_felica() && !sim_iso_a(), "answering");
    CHECK(chip[0].reg[0x12] == 0x92 && chip[0].reg[0x13] == 0x92 && !(chip[0].reg[0x14] & 3), "212, FeliCa, CRC, no field");
    CHECK(chip[0].reg[0x18] == cm_fel_rx.threshold && chip[0].reg[0x19] == cm_fel_rx.demod &&
              chip[0].reg[0x1C] == cm_fel_rx.miller && chip[0].reg[0x26] == cm_fel_rx.rfcfg,
          "receiver");
}

static void begin(uint32_t systems, bool lite)
{
    make(&card, systems, lite);
    begin_card();
}

static void done(const char *what)
{
    CHECK(!memcmp(memcard(), &card, sizeof card), "%s: the card in memory has changed", what);
    OK("simulate stop");
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "%s: still on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

/* a packet of the reader, its end after so many us; the answer (LEN first), NULL: none in 5 ms. All of it: fake_cm_air */
static const fake_cm_sent_t *ask_in(uint32_t us, const uint8_t *p, uint32_t n)
{
    uint8_t f[66];
    uint32_t before = fake_cm_sent_n;

    f[0] = (uint8_t)(n + 1);
    memcpy(f + 1, p, n);
    fake_cm_felica(now_us() + us, f, n + 1, true);
    fake_cm_run(us);
    for (uint32_t i = 0; i < 200 && (fake_cm_sent_n == before ? i < 50 : fake_cm_sending()); i++)
        fake_cm_run(100);
    if (fake_cm_sent_n == before)
        return NULL;
    if (before >= FAKE_CM_SENT) {
        CHECK(0, "too many answers in one test");
        return NULL;
    }
    const fake_cm_sent_t *s = &fake_cm_sent[before];
    CHECK(s->tx_mode == 0x92 && s->data[0] == s->n && !s->bits, "LEN %u of %u, mode %02X", s->data[0], s->n, s->tx_mode);
    return s;
}

static const uint8_t poll_any[5] = {0x00, 0xFF, 0xFF, 0x01, 0x00};
static uint32_t latest_start, latest_end;

/* in the first time slot, late: us the ticks may add */
static bool in_slot(const fake_cm_sent_t *s, uint32_t late)
{
    uint32_t start = s->after_us + CHIP, end = start + (uint32_t)(s->ends - s->us);

    if (start > latest_start)
        latest_start = start;
    if (end > latest_end)
        latest_end = end;
    return start >= SLOT0 && start < SLOT0 + SLOT && end <= SLOT0 + SLOT + late;
}

static void test_answers(void)
{
    begin(4, false);
    const fake_cm_sent_t *s = ask_in(700, poll_any, 5);
    CHECK(s && s->n == 20 && s->data[1] == 0x01 && !memcmp(s->data + 2, idm, 8) && !memcmp(s->data + 10, pmm, 8) &&
              !s->data[18] && s->data[19] == 0x03 && in_slot(s, 0),
          "Polling FFFF");
    s = ask_in(700, BYTES(0x00, 0xFE, 0x0F, 0x00, 0x0F));
    CHECK(s && s->n == 18 && s->data[2] == 0x31 && in_slot(s, 0), "Polling FE0F");
    CHECK(!ask_in(700, BYTES(0x00, 0x88, 0xB4, 0x00, 0x00)), "Polling 88B4");
    uint8_t p[24] = {0x04};
    memcpy(p + 1, card.fel.sys_idm[2], 8);
    s = ask_in(700, p, 9);
    CHECK(s && s->n == 11 && s->data[1] == 0x05 && s->after_us >= 300 && s->after_us < 400, "Request Response");
    p[0] = 0x0C;
    s = ask_in(700, p, 9);
    CHECK(s && s->n == 19 && s->data[1] == 0x0D && s->data[10] == 4 && s->after_us >= 300 && s->after_us < 400, "Request System Code");
    p[1] ^= 0x80;
    CHECK(!ask_in(700, p, 9), "another card's");
    HAS("simulate", "other 0 last -\r\n");

    /* what is not simulated: counted, and the last one named */
    p[1] ^= 0x80;
    p[0] = 0x14;
    CHECK(!ask_in(700, p, 12), "Read, encrypted");
    p[0] = 0x0A;
    CHECK(!ask_in(700, p, 16), "Search Service Code");
    p[0] = 0x04;
    s = ask_in(700, p, 10);
    CHECK(s && s->n == 11 && s->data[1] == 0x05, "a byte too many");
    CHECK(!ask_in(700, p, 8), "a byte too few");
    CHECK(ask_in(700, poll_any, 5) != NULL, "goes on");

    cm_counts_t k = counts();
    CHECK(k.heard == 11 && k.polls == 3 && k.answers == 6 && k.other == 2 && k.last == 0x0A && !k.bad && !k.unsent && !fake_cm_lost,
          "heard %u polls %u answers %u other %u bad %u lost %u", (unsigned)k.heard, (unsigned)k.polls, (unsigned)k.answers,
          (unsigned)k.other, (unsigned)k.bad, (unsigned)fake_cm_lost);
    say("simulate");
    static const char *const parts[] = {"sending\r\n", "card felica 0114223344556677\r\n", "carrier 13560", "chip card mode\r\n",
                                        "unsent 0\r\n", "heard 11\r\n", "polls 3\r\n", "answers 6\r\n", "other 2 last 0A\r\n",
                                        "bad 0\r\n", "frames 6\r\n", "reads 0\r\n", "refused 0\r\n"};
    for (uint32_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        CHECK(strstr(out, parts[i]) != NULL, "%s in %s", parts[i], out);
    CHECK(!strstr(out, "selects") && !strstr(out, "writes"), "%s", out);
    done("Standard");

    HAS("simulate start 125", "FeliCa is 13.56 MHz only");
    CHECK(!sim_busy(), "started at 125 kHz");

    begin(1, true);
    s = ask_in(700, BYTES(0x00, 0x88, 0xB4, 0x01, 0x03));
    CHECK(s && s->n == 20 && s->data[18] == 0x88 && s->data[19] == 0xB4 && in_slot(s, 0), "Lite-S");
    CHECK(!ask_in(700, BYTES(0x00, 0x12, 0xFC, 0x00, 0x00)) && ask_in(700, poll_any, 5), "Lite-S: 12FC, FFFF");
    p[0] = 0x04;
    memcpy(p + 1, idm, 8);
    CHECK(!ask_in(700, p, 9) && counts().other == 1 && counts().last == 0x04, "Lite-S: Request Response");
    done("Lite-S");
}

/* frames with a wrong CRC, a wrong LEN, of the other framing */
static void test_bad(void)
{
    static const uint8_t f[6] = {6, 0x00, 0xFF, 0xFF, 0x00, 0x00};
    uint8_t much[66];

    begin(2, false);
    fake_cm_felica(now_us() + 100, f, 6, false);
    run(6);
    CHECK(!fake_cm_sent_n && counts().bad == 1 && counts().heard == 1, "a wrong CRC");
    for (uint32_t len = 0; len < 256; len++) { /* any LEN for these 6 bytes */
        uint8_t g[6] = {(uint8_t)len, 0x00, 0xFF, 0xFF, 0x00, 0x00};
        if (len == 6 || len == 4) /* 4: two bytes of CRC behind it, a Polling too short */
            continue;
        fake_cm_felica(now_us() + 100, g, 6, true);
        run(1);
    }
    run(6);
    CHECK(!fake_cm_sent_n && counts().bad == 255 && counts().heard == 255, "bad %u", (unsigned)counts().bad);
    for (uint32_t n = 1; n <= 66; n++) { /* any length, LEN right */
        memset(much, 0x0A, sizeof much);
        much[0] = (uint8_t)n;
        fake_cm_felica(now_us() + 100, much, n, true);
        run(1);
    }
    CHECK(!fake_cm_sent_n && counts().bad == 255 + 3 && counts().other == 63, "bad %u other %u", (unsigned)counts().bad,
          (unsigned)counts().other);
    fake_cm_frame(now_us() + 100, BYTES(0x26), 7, false); /* an ISO 14443-A reader */
    run(6);
    CHECK(!fake_cm_sent_n && counts().heard == 255 + 66 && fake_cm_lost == 1, "REQA");
    CHECK(ask_in(700, poll_any, 5) != NULL, "goes on");
    /* the CRC left behind the packet */
    fake_cm_felica(now_us() + 100, BYTES(6, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x09, 0x21), true);
    run(6);
    CHECK(fake_cm_sent_n == 2, "with its CRC in the FIFO");
    done("bad frames");
}

/* a Polling every 5 ms, the counter wrapping all the while; ticks late */
static void test_long(void)
{
    static const struct { uint32_t each, late; } ways[] = {{0, 0}, {37, 200}, {3, 200}, {1, 60}};

    for (uint32_t w = 0; w < sizeof ways / sizeof ways[0]; w++) {
        begin(4, false);
        latest_start = latest_end = 0;
        fake_cm_late_each = ways[w].each;
        fake_cm_late_us = ways[w].late;
        uint32_t good = 0, rounds = 4000;
        for (uint32_t i = 0; i < rounds; i++) {
            uint64_t start = now_us();
            fake_cm_sent_n = 0;
            const fake_cm_sent_t *s = ask_in(700 + i % 61, poll_any, 5);
            good += s && in_slot(s, 2 * ways[w].late) && s->n == 20;
            if (now_us() < start + 5000)
                fake_cm_run((uint32_t)(start + 5000 - now_us()));
            if (i % 16 == 0)
                run(1);
        }
        cm_counts_t k = counts();
        CHECK(good == rounds && k.polls == rounds && !k.unsent && !k.bad && !fake_cm_lost, "late %u: %u good, %u polls, %u lost",
              (unsigned)ways[w].late, (unsigned)good, (unsigned)k.polls, (unsigned)fake_cm_lost);
        CHECK(fake_cm_tick_worst < 100, "a tick of %u us", (unsigned)fake_cm_tick_worst);
        printf("  cardfel: ticks %u us late: answers start by %u us and end by %u us after the command, longest tick %u us\n",
               (unsigned)ways[w].late, (unsigned)latest_start, (unsigned)latest_end, (unsigned)fake_cm_tick_worst);
        fake_cm_late_each = 0;
        done("long");
    }

    /* the counter wraps between the command and the answer, at each 100 us */
    begin(1, false);
    for (uint32_t i = 0; i < 40; i++) {
        uint32_t left = 65536u + 1300u + i * 100u - 4000u - (uint32_t)(now_us() & 0xFFFF);
        fake_cm_run(left);
        CHECK(ask_in(700, poll_any, 5) && in_slot(&fake_cm_sent[fake_cm_sent_n - 1], 0), "wrap %u", (unsigned)i);
    }
    done("wrap");
}

/* ---- blocks through the chip ---- */

/* the answer on air is the model's, each byte */
static const fake_cm_sent_t *ask_same(uint32_t us, const uint8_t *p, uint32_t n, const char *what)
{
    uint8_t want[256];
    uint32_t len = expect(memcard(), p, n, want);
    const fake_cm_sent_t *s;

    fake_cm_sent_n = 0;
    s = ask_in(us, p, n);
    CHECK(len ? s && s->n == len && !memcmp(fake_cm_air, want, len) : !s, "%s: %u bytes, not %u", what, s ? s->n : 0,
          (unsigned)len);
    return len ? s : NULL;
}

static void test_blocks(void)
{
    uint16_t blocks[15];
    uint8_t p[80];
    uint32_t n, longest = 0;

    standard(&card);
    begin_card();
    for (uint32_t i = 0; i < 15; i++)
        blocks[i] = (uint16_t)(199 - 13 * i);
    for (uint32_t count = 1; count <= 15; count++) {
        n = read_of(p, &card, 0, 0x1A8B, blocks, count, count & 1 && count < 14);
        const fake_cm_sent_t *s = ask_same(700, p, n, "blocks");
        CHECK(s && s->n == 13 + 16 * count && s->after_us >= 300 && s->after_us < 360 &&
                  s->ends - s->us == (23 + 16 * count) * 8 * 472 / 100,
              "%u blocks: after %u us, %u us long", (unsigned)count, s ? s->after_us : 0, s ? (unsigned)(s->ends - s->us) : 0);
    }
    cm_counts_t k = counts();
    CHECK(k.reads == 15 && k.answers == 15 && !k.refused && !k.unsent && !k.bad && !k.other && !fake_cm_lost, "15 reads");
    n = read_of(p, &card, 0, 0x1008, blocks, 1, false);
    CHECK(ask_same(700, p, n, "locked") && fake_cm_air[10] == 1 && fake_cm_air[11] == 0xA5, "locked");
    n = read_of(p, &card, 1, 0x1A8B, blocks, 1, false);
    CHECK(ask_same(700, p, n, "beyond") && fake_cm_air[10] == 1 && fake_cm_air[11] == 0xA8, "beyond");
    p[1] ^= 0x80;
    CHECK(!ask_same(700, p, n, "another card's"), "another card's");
    HAS("simulate", "reads 15\r\nrefused 2\r\n");
    p[1] ^= 0x80;
    p[0] = 0x0A;
    CHECK(!ask_in(700, p, n), "Search Service Code");
    HAS("simulate", "other 1 last 0A\r\n");

    /* the longest commands: 26 nodes; 11 services and 15 blocks, which fill the FIFO */
    p[0] = 0x02;
    p[9] = 26;
    for (uint32_t i = 0; i < 52; i++)
        p[10 + i] = (uint8_t)(i & 1 ? 0x1A : 0x80 + i / 2);
    fake_cm_tick_worst = 0;
    const fake_cm_sent_t *s = ask_same(700, p, 62, "26 nodes");
    CHECK(s && s->n == 63, "26 nodes");
    longest = s ? s->after_us : 0;
    p[0] = 0x06;
    memcpy(p + 1, card.fel.sys_idm[0], 8);
    p[9] = 11;
    for (uint32_t i = 0; i < 11; i++)
        p[10 + 2 * i] = i & 1 ? 0x0F : 0x8B, p[11 + 2 * i] = i & 1 ? 0x09 : 0x1A;
    p[32] = 15;
    for (uint32_t i = 0; i < 15; i++)
        p[33 + 2 * i] = (uint8_t)(0x80 | i % 11), p[34 + 2 * i] = (uint8_t)(i % 10);
    s = ask_same(700, p, 63, "15 blocks of 11 services");
    CHECK(s && s->n == 253, "15 blocks of 11 services");
    if (s && s->after_us > longest)
        longest = s->after_us;
    CHECK(longest < 360 && fake_cm_tick_worst < 300, "after %u us, a tick of %u", (unsigned)longest, (unsigned)fake_cm_tick_worst);
    printf("  cardfel: the longest commands: Transmit %u us after the end, longest tick %u us\n", (unsigned)longest,
           (unsigned)fake_cm_tick_worst);
    uint32_t bad = counts().bad;
    CHECK(!ask_in(700, p, 64) && counts().bad == bad + 1, "a byte more than the FIFO");
    CHECK(ask_same(700, p, 63, "after it") != NULL, "goes on");
    done("blocks");

    /* a Lite-S: within the limit its PMm gives, felica.md section 3 */
    lite(&card);
    memcpy(card.fel.pmm, "\x00\xF1\x00\x00\x00\x01\x43\x00", 8);
    begin_card();
    for (uint32_t count = 1; count <= 4; count++) {
        n = read_of(p, &card, 0, 0x000B, (const uint16_t[]){0x82, 0x88, 0x80, 0x0D}, count, false);
        s = ask_same(700, p, n, "Lite-S");
        CHECK(s && s->after_us + CHIP + 8 * 38 < 302 * (count + 2), "%u blocks: too late for the PMm", (unsigned)count);
    }
    n = read_of(p, &card, 0, 0x000B, (const uint16_t[]){0x91}, 1, false);
    CHECK(ask_same(700, p, n, "MAC_A") && counts().refused == 1 && counts().reads == 4, "MAC_A");
    done("Lite-S blocks");
}

/* Polling and reads in turn, for thousands of rounds, ticks late */
static void test_long_reads(void)
{
    static const struct { uint32_t each, late; } ways[] = {{0, 0}, {37, 200}, {3, 200}, {1, 60}};
    uint8_t p[80];
    uint16_t blocks[15];

    standard(&card);
    for (uint32_t w = 0; w < sizeof ways / sizeof ways[0]; w++) {
        begin_card();
        fake_cm_late_each = ways[w].each;
        fake_cm_late_us = ways[w].late;
        uint32_t good = 0, rounds = 1500;
        for (uint32_t i = 0; i < rounds; i++) {
            uint32_t count = 1 + i % 15;
            fake_cm_sent_n = 0;
            const fake_cm_sent_t *s = ask_in(700 + i % 61, poll_any, 5);
            bool polled = s && in_slot(s, 2 * ways[w].late) && s->n == 20;
            for (uint32_t b = 0; b < count; b++)
                blocks[b] = (uint16_t)((i * 7 + b * 31) % 200);
            uint32_t n = read_of(p, &card, 0, 0x1A8B, blocks, count, false);
            s = ask_same(700 + i % 53, p, n, "in turn");
            good += polled && s && s->after_us < 360 + 2 * ways[w].late;
            if (i % 16 == 0)
                run(1);
        }
        cm_counts_t k = counts();
        CHECK(good == rounds && k.polls == rounds && k.reads == rounds && !k.refused && !k.unsent && !k.bad && !fake_cm_lost,
              "late %u: %u good, %u reads, %u unsent, %u lost", (unsigned)ways[w].late, (unsigned)good, (unsigned)k.reads,
              (unsigned)k.unsent, (unsigned)fake_cm_lost);
        CHECK(!fake_violations, "late %u: %u violations", (unsigned)ways[w].late, (unsigned)fake_violations);
        fake_cm_late_each = 0;
        done("long reads");
    }

    /* the interrupt held up too long: the FIFO runs empty, the answer is dropped, the next is whole */
    begin_card();
    uint32_t n = read_of(p, &card, 0, 0x1A8B, blocks, 15, false);
    uint8_t f[64] = {(uint8_t)(n + 1)};
    memcpy(f + 1, p, n);
    fake_cm_felica(now_us() + 100, f, n + 1, true);
    fake_cm_run(2000);
    fake_cm_late_each = 1;
    fake_cm_late_us = 3000;
    fake_cm_run(40);
    fake_cm_late_each = 0;
    fake_cm_run(20000);
    CHECK(counts().unsent == 1 && !fake_violations, "%u unsent, %u violations", (unsigned)counts().unsent, (unsigned)fake_violations);
    ask_same(700, p, n, "after it");
    done("a FIFO that ran empty");

    /* another card in memory in the middle of an answer */
    begin_card();
    fake_cm_felica(now_us() + 100, f, n + 1, true);
    fake_cm_sent_n = 0;
    fake_cm_run(3000);
    memcard_begin(CARD_NONE);
    fake_cm_run(12000);
    CHECK(fake_cm_sent_n == 1 && fake_cm_sent[0].n < 200 && fake_cm_air[0] == 253, "%u bytes of a card that is gone",
          fake_cm_sent[0].n);
    run(3);
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off() && !fake_violations, "a change of the card stops it");
}

/* ---- a simulated card read by the app's own READ ---- */

#define TOLD 9000u
static struct told {
    uint8_t ask[64], answer[64];
    uint8_t n, len;
} *told;
static uint32_t told_n;

static void tell(const uint8_t *tx, uint32_t n, const uint8_t *said, uint32_t len)
{
    CHECK(told_n < TOLD && n <= 64 && len <= 64, "%u commands, %u and %u bytes", (unsigned)told_n, (unsigned)n, (unsigned)len);
    if (told_n >= TOLD || n > 64 || len > 64)
        return;
    memcpy(told[told_n].ask, tx, n);
    memcpy(told[told_n].answer, said, len);
    told[told_n].n = (uint8_t)n;
    told[told_n++].len = (uint8_t)len;
}

static void fresh(void)
{
    write_kill();
    fake_rf_reset();
    fake_plat_reset();
    fake_version = 0x88;
    fake_now = 1000;
    reading_init();
}

static void read_it(const char *what)
{
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 300000 && reading_active(); i++)
        reading_step(++fake_now);
    CHECK(reading_state() == READ_DONE && !reading_partial() && memcard()->kind == CARD_FELICA, "%s: READ", what);
    CHECK(!fake_violations && !fake_fel.violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static void test_read_back(void)
{
    static card_t first;
    static card_fel_side_t side;
    static const char *const names[] = {"Standard", "24 services", "160 services", "Lite-S"};

    told = malloc(TOLD * sizeof *told);
    for (uint32_t i = 0; i < 4; i++) {
        fresh();
        if (i == 0)
            fake_felica_standard();
        else if (i == 3)
            fake_felica_lite();
        else
            fake_felica_many(i == 1 ? 24 : 160, i == 1 ? 40 : 4);
        read_it(names[i]);
        first = *memcard();
        CHECK(fel_blocks_read(&first) == (i == 0 ? 7 : i == 1 ? 240 : i == 2 ? 160 : fel_lite_count), "%s: %u blocks", names[i],
              (unsigned)fel_blocks_read(&first));

        card_fel_begin(&side, &first);
        fresh();
        fake_fel_reset();
        fake_fel.imitated = &side;
        fake_fel.present = true;
        fake_fel.told = tell;
        told_n = 0;
        read_it(names[i]);
        const card_t *c = memcard();
        CHECK(!memcmp(&c->fel, &first.fel, sizeof c->fel) && !memcmp(c->data, first.data, sizeof c->data) &&
                  !memcmp(c->known, first.known, sizeof c->known) && !memcmp(&c->id, &first.id, sizeof c->id),
              "%s: the card read back differs", names[i]);

        /* the same commands through the chip model */
        card = first;
        begin_card();
        uint32_t good = 0;
        for (uint32_t k = 0; k < told_n; k++) {
            fake_cm_sent_n = 0;
            const fake_cm_sent_t *s = ask_in(700, told[k].ask + 1, told[k].n - 1u);
            good += told[k].len ? s && s->n == told[k].len && !memcmp(s->data, told[k].answer, s->n < 32 ? s->n : 32) &&
                                      !memcmp(fake_cm_air, told[k].answer, s->n)
                                : !s;
            if (k % 64 == 0)
                run(1);
        }
        CHECK(good == told_n && told_n > (i == 3 ? 10u : 600u) && !counts().unsent && !counts().bad && !fake_cm_lost,
              "%s: %u of %u answers", names[i], (unsigned)good, (unsigned)told_n);
        printf("  cardfel: %s read back, %u commands\n", names[i], (unsigned)told_n);
        done(names[i]);
    }
    free(told);
}

/* the app's own writing of a Lite-S, onto a simulated one */
static void test_own_write(void)
{
    static card_t c;
    static card_fel_side_t side;
    fel_card_t to = {.reader = 0};
    uint8_t d[16], got[16], st[2], v;
    uint16_t block = 5;

    lite(&c);
    card_fel_begin(&side, &c);
    fresh();
    fake_fel_reset();
    fake_fel.imitated = &side;
    fake_fel.present = true;
    fm_power(0, true);
    for (uint32_t i = 0, on = fake_now; i < 100 && fm_boot_step(0, fake_now, on, &v) != FM_UP; i++)
        fake_now++;
    fm_config(0);
    fel_enter(0, FEL_212);
    fake_now += FEL_FIELD_MS;
    memcpy(to.idm, idm, 8);
    memcpy(to.pmm, pmm, 8);
    memset(d, 0x77, sizeof d);
    fel_lock_open(idm, 0x7FFF);
    CHECK(fel_write(&to, 5, d, st) == FEL_OK && !st[0] && !st[1], "S_PAD5: %02X %02X", st[0], st[1]);
    fake_now++;
    CHECK(fel_read(&to, 0x000B, &block, 1, got, st) == FEL_OK && !st[0] && !memcmp(got, d, 16), "read back");
    fake_now++;
    CHECK(card_fel_settle(&side) && !memcmp(c.data + 0x50, d, 16), "in the card");
    c.data[0x880] = 0xDF; /* S_PAD5 RO */
    card_fel_begin(&side, &c);
    CHECK(fel_write(&to, 5, d, st) == FEL_OK && st[0] == 0x01 && st[1] == 0xA8, "RO: %02X %02X", st[0], st[1]);
    fel_lock_close();
    CHECK(!fake_violations && !fake_fel.violations, "%u violations", (unsigned)fake_violations);
    fm_power(0, false);
}

/* ---- a reader that writes, and the copy ---- */

static void idle(uint32_t ms) /* in rounds of 10 ms */
{
    for (uint32_t i = 0; i < ms; i += 10) {
        fake_cm_run(10000);
        app_step(fake_now, true);
        cmd_step();
    }
}

/* the file has this line; false: no such file or line */
static bool in_file(const char *name, const char *line)
{
    static char text[1 << 15];
    static FIL f;
    char path[64];
    UINT n = 0;

    snprintf(path, sizeof path, "cards/%s", name);
    if (!volume_mount())
        return false;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        volume_unmount();
        return false;
    }
    f_read(&f, text, sizeof text - 1, &n);
    f_close(&f);
    volume_unmount();
    text[n] = 0;
    return strstr(text, line) != NULL;
}

static uint32_t free_kb(void)
{
    uint32_t kb = 0;

    app_drive(&kb);
    return kb;
}

enum { PAIR, LITE, WAYS }; /* a code in blocks 5 and 6 of 1009 and 100B; in S_PAD3 with WCNT */

static uint32_t way, visits, visit_at, in_flash, slowest;
static bool within;

static void code_block(uint32_t n, uint32_t block, uint8_t to[16])
{
    for (uint32_t i = 0; i < 16; i++)
        to[i] = (uint8_t)((n * 2654435761u + block * 77u) >> i % 4 * 8) ^ (uint8_t)(i * 17);
}

/* a command of n bytes; its answer behind LEN, 0: none */
static uint32_t tell_it(const uint8_t *p, uint32_t n)
{
    fake_cm_sent_n = 0;
    const fake_cm_sent_t *s = ask_in(300 + any(400), p, n);
    if (s && p[0] && s->after_us > slowest)
        slowest = s->after_us;
    return s ? s->n : 0;
}

static bool reads(uint16_t code, uint32_t n)
{
    uint8_t p[64], is[16];
    uint16_t blocks[2] = {way == PAIR ? 5 : 3, way == PAIR ? 6 : 0x90};

    if (tell_it(p, read_of(p, &card, 0, code, blocks, 2, false)) != 45 || fake_cm_air[10])
        return false;
    code_block(n, blocks[0], is);
    if (memcmp(fake_cm_air + 13, is, 16))
        return false;
    code_block(n, blocks[1], is);
    return way == PAIR ? !memcmp(fake_cm_air + 29, is, 16) : le(fake_cm_air + 29, 3) == 100 + n;
}

/* a visit: what the last one left, the next one, read back */
static bool visit(void)
{
    uint8_t p[64], next[32];

    if (tell_it(poll_any, 5) != 20 || !reads(way == PAIR && any(2) ? 0x1009 : way == PAIR ? 0x100B : 0x000B, visits))
        return false;
    if (way == PAIR) {
        code_block(visits + 1, 5, next);
        code_block(visits + 1, 6, next + 16);
        if (any(2)) { /* in one command or two */
            if (tell_it(p, write_of(p, &card, 0, 0x1009, (const uint16_t[]){5, 6}, 2, false, next)) != 12 || fake_cm_air[10])
                return false;
        } else {
            for (uint16_t b = 0; b < 2; b++) {
                uint16_t number = (uint16_t)(5 + b);
                if (tell_it(p, write_of(p, &card, 0, 0x1009, &number, 1, true, next + 16 * b)) != 12 || fake_cm_air[10])
                    return false;
            }
        }
    } else {
        code_block(visits + 1, 3, next);
        if (tell_it(p, write_of(p, &card, 0, 0x0009, (const uint16_t[]){3}, 1, false, next)) != 12 || fake_cm_air[10])
            return false;
    }
    visits++;
    return reads(way == PAIR ? 0x100B : 0x000B, visits);
}

static bool saved_as(const char *name, uint32_t n)
{
    char line[80], hex[48];
    uint8_t v[16];

    for (uint32_t i = 0; i < 2; i++) {
        for (uint32_t s = 0; s < 2; s++) {
            code_block(n, way == PAIR ? 5 + i : 3, v);
            card_hex(hex, v, 16, ' ');
            snprintf(line, sizeof line, "Block %u %X: %s\n", (unsigned)(way == PAIR ? s : 1), (unsigned)(way == PAIR ? 5 + i : 3), hex);
            if (way == LITE && i)
                snprintf(line, sizeof line, "Block 1 90: %02X %02X %02X", (unsigned)(uint8_t)(100 + n), (unsigned)(uint8_t)((100 + n) >> 8), 0u);
            if (!in_file(name, line))
                return false;
        }
    }
    return true;
}

static void visit_meanwhile(uint32_t off, bool erase)
{
    (void)off, (void)erase;
    if (within || !fake_cm_ticking() || ++visit_at % 100)
        return;
    within = true;
    CHECK(visit(), "a visit during a save, %u", (unsigned)visits);
    in_flash++;
    within = false;
}

/* the card saved as orig.nfc, SIMULATE from it */
static void begin_saved(void)
{
    uint8_t v[16];

    if (way == PAIR)
        overlapping(&card);
    else
        lite(&card);
    card.fel.ic = way == PAIR ? FEL_IC_OTHER : FEL_IC_LITE_S; /* as from a file */
    for (uint32_t i = 0; i < 2 && way == PAIR; i++) {
        code_block(0, 5 + i, v);
        card_put(&card, 16 * (5 + i), v, 16);
        card_put(&card, 16 * (17 + i), v, 16);
    }
    if (way == LITE) {
        code_block(0, 3, v);
        card_put(&card, 0x30, v, 16);
        memset(card.data + 0x900, 0, 16);
        card.data[0x900] = 100;
    }
    visits = 0;
    unit();
    fake_usb = false;
    memcard_set(&card);
    OK("save orig");
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && sim_blocks() && sim_written(), "answering");
}

static void test_writing(void)
{
    char line[80];
    uint8_t p[64], d[32] = {0};
    uint32_t n;

    seed = 1;
    for (way = 0; way < WAYS; way++) {
        begin_saved();
        fake_cm_tick_worst = 0;
        in_flash = slowest = 0;
        uint32_t kb = 0;
        for (n = 1; n <= 1000; n++) {
            CHECK(visit(), "way %u, visit %u", (unsigned)way, (unsigned)n);
            if (n % 4 == 0) { /* the next ones while the copy is being saved */
                uint32_t saved = visits;
                visit_at = 0;
                fake_on_write = visit_meanwhile;
                for (uint32_t i = 0; !cards_writing() && i < 300; i++)
                    idle(10);
                while (cards_busy())
                    run(1);
                fake_on_write = NULL;
                CHECK(saved_as("orig sim.nfc", saved), "way %u, visit %u: the copy", (unsigned)way, (unsigned)n);
            }
            idle(1300);
            for (uint32_t i = 0; cards_busy() && i < 1000; i++)
                idle(10);
            CHECK(!memcard_changed() && saved_as("orig sim.nfc", visits), "way %u, visit %u: %u is not in the copy", (unsigned)way, (unsigned)n,
                  (unsigned)visits);
            kb = kb ? kb : free_kb();
            if (n % 100 == 0) { /* from the copy */
                cm_counts_t k = counts();
                CHECK(!k.refused && !k.unsent && !k.bad && k.changed == (way == PAIR ? 2 : 1), "%u refused, %u unsent, %u changed",
                      (unsigned)k.refused, (unsigned)k.unsent, (unsigned)k.changed);
                snprintf(line, sizeof line, "refused 0\r\nwrites %u\r\nchanged %u\r\nsaved orig sim.nfc\r\n", (unsigned)k.writes, (unsigned)k.changed);
                HAS("simulate", line);
                static card_t was;
                was = *memcard();
                OK("load orig sim.nfc");
                CHECK(!sim_busy() && !strcmp(cards_file(), "orig sim.nfc") && !memcmp(&was.fel, &memcard()->fel, sizeof was.fel) &&
                          !memcmp(was.data, memcard()->data, sizeof was.data) && !memcmp(was.known, memcard()->known, sizeof was.known),
                      "the copy is not the card that was sent");
                OK("simulate start");
                run(20);
            }
        }
        CHECK(in_flash > 200 && free_kb() == kb, "%u visits in a save, %u KB, %u before", (unsigned)in_flash, (unsigned)free_kb(), (unsigned)kb);
        CHECK(slowest < 360 && fake_cm_tick_worst < 300 && !fake_violations, "Transmit after %u us, a tick of %u us, %u violations",
              (unsigned)slowest, (unsigned)fake_cm_tick_worst, (unsigned)fake_violations);
        printf("  cardfel: %u visits, %u during a save, Transmit %u us after a command, longest tick %u us\n", (unsigned)visits,
               (unsigned)in_flash, (unsigned)slowest, (unsigned)fake_cm_tick_worst);

        /* stopped right after a visit */
        CHECK(visit(), "visit");
        OK("simulate stop");
        CHECK(sim_changed() == (way == PAIR ? 2u : 1u) && memcard_changed(), "%u changed", (unsigned)sim_changed());
        idle(4000);
        CHECK(!memcard_changed() && saved_as("orig sim.nfc", visits), "saved after a stop");
        CHECK(saved_as("orig.nfc", 0), "the original file");
        OK("load orig.nfc");
        CHECK(!memcmp(memcard()->data, card.data, sizeof card.data) && !memcmp(memcard()->known, card.known, sizeof card.known), "orig.nfc");
        sim_save_look(true);
        idle(3000);
        CHECK(sim_save_newer() && !strcmp(sim_save_newer(), "orig sim"), "a newer copy: %s", sim_save_newer() ? sim_save_newer() : "-");
        sim_save_look(false);
    }

    /* what is there already, refusals: nothing to save */
    overlapping(&card);
    begin_card();
    uint32_t edits = memcard_edits();
    n = write_of(p, &card, 0, 0x1009, (const uint16_t[]){4}, 1, false, card.data + 64);
    CHECK(tell_it(p, n) == 12 && !fake_cm_air[10] && !fake_cm_air[11] && counts().writes == 1 && !counts().changes, "the same content");
    static const uint16_t closed[] = {0x100B, 0x3008, 0x400D, 0x400F, 0x5011, 0x5013, 0x5015, 0x5017, 0x7009};
    for (uint32_t i = 0; i < sizeof closed / sizeof closed[0]; i++) {
        n = write_of(p, &card, 0, closed[i], (const uint16_t[]){0}, 1, false, d);
        CHECK(tell_it(p, n) == 12 && fake_cm_air[1] == 0x09 && fake_cm_air[10] == 1 && fake_cm_air[11] == (closed[i] == 0x7009 ? 0xA6 : 0xA5),
              "%04X: %02X", closed[i], fake_cm_air[11]);
        CHECK(ask_same(700, p, read_of(p, &card, 0, 0x1009, (const uint16_t[]){0, 11}, 2, false), "after it") != NULL, "after it");
    }
    run(5);
    CHECK(memcard_edits() == edits && counts().refused == 9 && !counts().other, "nothing is another");
    HAS("simulate", "reads 9\r\nrefused 9\r\nwrites 1\r\nchanged 0\r\nsaved -\r\n");
    /* the longest one: 8 services and two blocks */
    uint8_t want[256];
    card_fel_said_t said;
    static card_t m;
    m = card;
    memset(p, 0x5A, sizeof p);
    p[0] = 0x08;
    memcpy(p + 1, card.fel.sys_idm[0], 8);
    p[9] = 8;
    for (uint32_t i = 0; i < 8; i++)
        p[10 + 2 * i] = 0x09, p[11 + 2 * i] = i % 2 ? 0x10 : 0x20;
    memcpy(p + 26, "\x02\x87\x03\x86\x27", 5);
    fake_cm_tick_worst = 0;
    fake_cm_sent_n = 0;
    const fake_cm_sent_t *s = ask_in(700, p, 63);
    CHECK(expect_write(&m, p, 63, 0, want, &said) == 12 && said == CARD_FEL_WRITE && s && s->n == 12 && !memcmp(fake_cm_air, want, 12), "63 bytes");
    CHECK(s && s->after_us < 360 && fake_cm_tick_worst < 300, "after %u us, a tick of %u", s ? s->after_us : 0, (unsigned)fake_cm_tick_worst);
    printf("  cardfel: the longest write: Transmit %u us after the end, longest tick %u us\n", s ? s->after_us : 0, (unsigned)fake_cm_tick_worst);
    run(2);
    CHECK(!memcmp(memcard()->data, m.data, sizeof m.data) && counts().changed == 2, "63 bytes: the card");
    card = *memcard();
    uint32_t bad = counts().bad;
    CHECK(!ask_in(700, p, 64) && counts().bad == bad + 1, "a byte more than the FIFO");
    done("refusals");

    /* another card in memory before the main loop took the block */
    begin_card();
    CHECK(tell_it(p, write_of(p, &card, 0, 0x2009, (const uint16_t[]){4, 5}, 2, false, d)) == 12, "a write");
    memcard_begin(CARD_NONE);
    static card_t gone;
    gone = *memcard();
    fake_cm_run(5000);
    run(2);
    CHECK(!sim_busy() && !memcmp(memcard(), &gone, sizeof gone) && !fake_violations, "a write went to another card");

    /* S_PAD4 was not read: known from the first write on, in the file too */
    lite(&card);
    memset(card.known + 8, 0, 2);
    card_fel_service_t v = card_fel_service(&card, 1);
    v.blocks--;
    card_fel_set(&card, 1, &v);
    begin_card();
    fake_usb = false;
    n = read_of(p, &card, 0, 0x000B, (const uint16_t[]){4}, 1, false);
    CHECK(tell_it(p, n) == 12 && fake_cm_air[11] == 0xA8, "not known");
    CHECK(tell_it(p, write_of(p, &card, 0, 0x0009, (const uint16_t[]){4}, 1, false, d)) == 12 && !fake_cm_air[10], "written");
    n = read_of(p, &card, 0, 0x000B, (const uint16_t[]){4}, 1, false);
    CHECK(tell_it(p, n) == 29 && !memcmp(fake_cm_air + 13, d, 16), "known");
    OK("simulate stop");
    idle(4000);
    CHECK(sim_saved() && !memcard_changed() && card_byte_known(memcard(), 64) && fel_blocks_read(memcard()) == fel_lite_count, "saved");
    snprintf(line, sizeof line, "load %s", cards_file());
    OK(line);
    CHECK(fel_blocks_read(memcard()) == fel_lite_count && !memcmp(memcard()->data + 64, d, 16), "loaded");
}

/* a whole service as fast as a reader can, the main loop seldom: some refused, then taken */
static void test_fast_writes(void)
{
    uint8_t p[64], d[32];
    uint32_t refused = 0, latest = 0;

    for (uint32_t late = 0; late < 2; late++) {
        overlapping(&card);
        begin_card();
        fake_cm_late_each = late ? 7 : 0;
        fake_cm_late_us = 200;
        for (uint32_t i = 0; i < 2000; i++) {
            uint16_t blocks[2] = {(uint16_t)(i * 2 % 40), (uint16_t)(i * 2 % 40 + 1)};
            for (uint32_t k = 0; k < 32; k++)
                d[k] = (uint8_t)(i * 13 + k * (i / 256 + 1));
            uint32_t n = write_of(p, &card, 0, 0x2009, blocks, 2, false, d), len = 0;
            fake_cm_sent_n = 0;
            uint32_t pause = late ? 700 : 150;
            const fake_cm_sent_t *s = ask_in(pause, p, n);
            if (s && fake_cm_air[10] == 0xFF && fake_cm_air[11] == 0x70) {
                refused++;
                run(1);
                fake_cm_sent_n = 0;
                s = ask_in(pause, p, n);
            }
            len = s ? s->n : 0;
            if (s && s->after_us > latest)
                latest = s->after_us;
            CHECK(len == 12 && !fake_cm_air[10], "write %u: %02X %02X", (unsigned)i, fake_cm_air[10], fake_cm_air[11]);
            card_put(&card, 16 * (23u + blocks[0]), d, 32);
            if (i % 11 == 0)
                run(1);
            if (i % 25 == 0) { /* 15 blocks of it, while the main loop takes some */
                uint8_t want[256], f[64];
                uint16_t of[15];
                for (uint32_t k = 0; k < 15; k++)
                    of[k] = (uint16_t)((i * 2 + 42 - k) % 40);
                n = read_of(p, &card, 0, 0x2009, of, 15, false);
                expect(&card, p, n, want);
                f[0] = (uint8_t)(n + 1);
                memcpy(f + 1, p, n);
                fake_cm_sent_n = 0;
                fake_cm_felica(now_us() + pause, f, n + 1, true);
                for (uint32_t k = 0; k < 14; k++) {
                    fake_cm_run(1000 + i % 7);
                    if (k == 2 + i % 9)
                        run(1);
                }
                CHECK(fake_cm_sent_n == 1 && fake_cm_sent[0].n == 253 && !memcmp(fake_cm_air, want, 253), "a read beside the main loop, %u", (unsigned)i);
            }
        }
        fake_cm_late_each = 0;
        run(3);
        CHECK(counts().changed == 40 && !counts().unsent && !counts().bad && !fake_cm_lost, "%u changed, %u unsent, %u bad", (unsigned)counts().changed,
              (unsigned)counts().unsent, (unsigned)counts().bad);
        done("fast writes");
    }
    CHECK(refused > 100 && latest < 360 + 2 * 200, "%u refused, Transmit after %u us", (unsigned)refused, (unsigned)latest);
    printf("  cardfel: fast writes: %u refused for want of room, Transmit %u us after a command\n", (unsigned)refused, (unsigned)latest);
}

static void test_trouble(void)
{
    begin(2, false);
    fake_cm_stuck = true;
    fake_cm_felica(now_us() + 100, BYTES(6, 0x00, 0xFF, 0xFF, 0x00, 0x00), true);
    run(12);
    fake_cm_stuck = false;
    CHECK(counts().unsent == 1 && ask_in(700, poll_any, 5), "after an answer that hung");
    CHECK(counts().unsent == 1, "%u unsent", (unsigned)counts().unsent);

    /* stopped while an answer is due */
    fake_cm_felica(now_us() + 100, BYTES(6, 0x00, 0xFF, 0xFF, 0x00, 0x00), true);
    fake_cm_run(1000);
    uint32_t sent = fake_cm_sent_n;
    done("an answer due");
    run(20);
    CHECK(fake_cm_sent_n == sent, "sent after the stop");

    /* 5 minutes */
    begin(2, false);
    run(299000);
    CHECK(sim_busy() && ask_in(700, poll_any, 5), "299 s");
    run(2000);
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off() && !fake_violations, "5 minutes");
    HAS("simulate", "ended\r\n");

    /* another card in memory */
    begin(2, false);
    memcard_begin(CARD_NONE);
    CHECK(ask_in(700, poll_any, 5) != NULL, "still the copied numbers");
    run(2);
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off() && !fake_violations, "a change of the card stops it");

    /* without card mode */
    make(&card, 1, false);
    unit();
    fake_card_mode = false;
    fake_version = 0xA1;
    *memcard_writable() = card;
    memcard_new();
    say("simulate start");
    run(100);
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "without card mode");
    HAS("simulate", "no card mode");
    HAS("simulate start", "Needs a reader chip with card mode.");
}

static void test_listen(void)
{
    uint64_t at;

    make(&card, 1, false);
    unit();
    HAS("felica listen", "chip 88\r\nreceive 18=85 19=61 1C=92 26=55\r\nheard 0\r\nok\r\n");
    CHECK(strstr(out, "listening\r\n") && !strstr(out, "frame") && !strstr(out, "gap") && !fake_cm_ticking() && fake_all_off(),
          "%s", out);
    CHECK(!fake_cm_sent_n, "answered");

    at = now_us() + 500000;
    fake_cm_felica(at, BYTES(6, 0x00, 0xFF, 0xFF, 0x00, 0x00), true);
    fake_cm_felica(at + 5000, BYTES(6, 0x00, 0xFF, 0xFF, 0x01, 0x00), false);
    fake_cm_felica(at + 10000, BYTES(1), true);
    uint8_t much[40];
    for (uint32_t i = 0; i < sizeof much; i++)
        much[i] = (uint8_t)(i ? i : sizeof much);
    fake_cm_felica(at + 20000, much, sizeof much, true);
    fake_cm_felica(at + 20000 + 1234567, BYTES(6, 0x00, 0x88, 0xB4, 0x00, 0x03), true);
    uint32_t from = fake_now;
    HAS("felica listen 84 4d 92 48", "receive 18=84 19=4D 1C=92 26=48\r\nheard 5\r\nerror bit 3: 5\r\nerror bit 2: 1\r\n"
                                     "frame level 1 error 08 01\r\n"
                                     "frame level 40 error 08 280102030405060708090A0B0C0D0E0F10111213\r\n"
                                     "frame level 6 error 08 060088B40003\r\ngap 1234");
    CHECK(chip[0].reg[0x12] == 0x92 || !chip[0].npd, "mode");
    CHECK(fake_now - from >= 3000 && fake_now - from < 3200, "%u ms", (unsigned)(fake_now - from));
    CHECK(!fake_cm_sent_n && !fake_cm_ticking() && fake_all_off() && !fake_violations, "after it: %u violations",
          (unsigned)fake_violations);

    /* the values reach the chip; it gives way to DETECT, as any check */
    for (const char *s = "felica listen 01 02 03 04\n"; *s; s++)
        cmd_byte((uint8_t)*s);
    run(200);
    CHECK(fake_cm_ticking() && chip[0].reg[0x18] == 1 && chip[0].reg[0x19] == 2 && chip[0].reg[0x1C] == 3 &&
              chip[0].reg[0x26] == 4 && chip[0].reg[0x13] == 0x92 && !(chip[0].reg[0x14] & 3),
          "the values of this run");
    out_len = 0;
    out[0] = 0;
    reading_detect(fake_now, WHERE_ALL);
    CHECK(!fake_cm_ticking(), "DETECT beside the interrupt");
    run(20);
    CHECK(strstr(out, "stopped") && !cmd_busy(), "DETECT: %s", out);
    say("read stop");
    run(20);
    CHECK(fake_all_off() && !fake_violations, "DETECT: %u violations", (unsigned)fake_violations);

    HAS("felica listen", "receive 18=85 19=61 1C=92 26=55\r\n");
    static const char *const wrong[] = {"felica listen 85", "felica listen 85 61 92", "felica listen 85 61 92 55 00",
                                        "felica listen 85 61 92 5G", "felica listen 212", "felica listen first"};
    for (uint32_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++)
        HAS(wrong[i], "error felica");

    /* not beside a simulation, and one after it is not disturbed */
    *memcard_writable() = card;
    memcard_new();
    OK("simulate start");
    run(20);
    HAS("felica listen", "busy");
    CHECK(sim_busy() && fake_cm_ticking() && ask_in(700, poll_any, 5), "the simulation goes on");
    done("beside listen");
    HAS("felica listen", "heard 0\r\n");

    fake_card_mode = false;
    fake_version = 0xA1;
    HAS("felica listen", "no FM17550");
    CHECK(!fake_cm_ticking() && fake_all_off() && !fake_violations, "without card mode");
}

int card_fel_suite(void)
{
    test_polling();
    test_commands();
    test_read_standard();
    test_services();
    test_real();
    test_read_lite();
    test_any_read();
    test_changing();
    test_hostile();
    test_write_standard();
    test_write_lite();
    test_any_write();
    test_settling();
    test_round_trip();
    test_answers();
    test_bad();
    test_long();
    test_blocks();
    test_long_reads();
    test_read_back();
    test_own_write();
    test_writing();
    test_fast_writes();
    test_trouble();
    test_listen();
    printf("  cardfel: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

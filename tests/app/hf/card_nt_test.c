/* SPDX-License-Identifier: MIT */
/* The tag side of an Ultralight or NTAG (docs/SIMULATE.md): card_nt.c alone, then through the chip model of fake_cm.c
 * with a reader that dumps it. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card_nt.h"
#include "cardmode.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_cm.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "iso14443a.h"
#include "memcard.h"
#include "ntag.h"
#include "sim.h"
#include "sim_save.h"
#include "volume.h"
#include "ff.h"

int card_nt_suite(void);
uint64_t now_us(void); /* fake_rf.c */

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
#define SILENT     (-1)
#define NAK(v)     (-2 - (v))
#define ACK        NAK(0xA)

/* ---- a card ---- */

static const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
static const uint8_t pwd[4] = {0x31, 0x32, 0x33, 0x34}, pack[2] = {0xAB, 0xCD};
static card_t card;

static void put_page(card_t *c, uint32_t page, uint8_t a, uint8_t b, uint8_t d, uint8_t e)
{
    card_put(c, page * 4, (const uint8_t[]){a, b, d, e}, 4);
}

static void forget(card_t *c, uint32_t page)
{
    for (uint32_t i = page * 4; i < page * 4 + 4; i++) {
        c->known[i / 8] &= (uint8_t)~(1u << (i % 8));
        c->data[i] = 0;
    }
}

/* as READ leaves a delivered tag: password and PACK not known */
static void make(card_t *c, nt_type_t type)
{
    const nt_info_t *t = &nt_types[type];

    memset(c, 0, sizeof *c);
    c->kind = CARD_ULTRALIGHT;
    c->id.uid_len = 7;
    memcpy(c->id.uid, uid, 7);
    c->id.atqa[0] = 0x44;
    c->nt.type = (uint8_t)type;
    c->nt.pages = t->pages ? t->pages : 60;
    for (uint32_t p = 0; p < c->nt.pages; p++)
        put_page(c, p, (uint8_t)(p + 1), (uint8_t)(p * 3), (uint8_t)~p, 0x5A);
    if (t->cfg) {
        put_page(c, t->cfg, 0x04, 0, 0, 0xFF);
        put_page(c, t->cfg + 1u, 0, 0, 0, 0);
    }
    if (t->pwd) {
        forget(c, t->pwd);
        forget(c, t->pwd + 1u);
    }
    if (type == NT_ULC) {
        put_page(c, 42, 0x30, 0, 0, 0);
        put_page(c, 43, 0, 0, 0, 0);
        for (uint32_t p = 44; p < 48; p++)
            forget(c, p);
    }
    for (uint32_t i = 0; i < 32; i++)
        c->nt.signature[i] = (uint8_t)(0xC0 + i);
    memcpy(c->nt.version, (const uint8_t[]){0, 4, 4, 2, 1, 0, 0x0F, 3}, 8);
    if (t->flags & NT_SIG)
        c->nt.has = NT_HAS_SIGNATURE | NT_HAS_VERSION;
    for (uint32_t i = 0; i < 3; i++)
        c->nt.counter[i] = 0x010203u * (i + 1);
}

static void protect(card_t *c, uint32_t auth0, uint8_t access)
{
    const nt_info_t *t = &nt_types[c->nt.type];

    put_page(c, t->cfg, 0x04, 0, 0, (uint8_t)auth0);
    put_page(c, t->cfg + 1u, access, 0, 0, 0);
}

static void password(card_t *c)
{
    const nt_info_t *t = &nt_types[c->nt.type];

    card_put(c, 4u * t->pwd, pwd, 4);
    put_page(c, t->pwd + 1u, pack[0], pack[1], 0, 0);
}

/* ---- the module alone ---- */

static uint8_t got[FAKE_CM_AIR];
static card_nt_said_t last;

/* the answer without its CRC_A: its length, SILENT, or NAK(value) */
static int whole(card_nt_side_t *t, card_nt_said_t said)
{
    uint32_t n = 0, k, step = 0;

    last = said;
    if (said == CARD_NT_NAK)
        return NAK(t->nak);
    if (said == CARD_NT_ACK || said == CARD_NT_SAME || said == CARD_NT_WRITE)
        return ACK;
    if (said != CARD_NT_SHORT && said != CARD_NT_READ)
        return SILENT;
    while ((k = card_nt_next(t, got + n, 1u + step++ % 11u)) != 0)
        n += k;
    CHECK(!t->left && iso_crc_ok(got, n), "CRC of %u bytes", (unsigned)n);
    return (int)n - 2;
}

static int ask(card_nt_side_t *t, const uint8_t *cmd, uint32_t n)
{
    uint8_t f[80];
    uint16_t crc = iso_crc_a(cmd, n);

    memcpy(f, cmd, n);
    f[n++] = (uint8_t)crc;
    f[n++] = (uint8_t)(crc >> 8);
    return whole(t, card_nt_frame(t, f, n));
}

/* what the rules of docs/SIMULATE.md say, page by page */
static bool may(const card_t *c, uint32_t page, uint32_t first, bool open)
{
    const nt_info_t *t = &nt_types[c->nt.type];
    bool zero = t->pwd && (page == t->pwd || page == t->pwd + 1u);

    return page < c->nt.pages && (zero || nt_page_known(c, page)) && (page < first || open);
}

static bool page_is(const card_t *c, const uint8_t *p, uint32_t page)
{
    const nt_info_t *t = &nt_types[c->nt.type];

    if (t->pwd && (page == t->pwd || page == t->pwd + 1u))
        return !memcmp(p, "\0\0\0\0", 4);
    return !memcmp(p, c->data + 4 * page, 4);
}

static void every_read(card_nt_side_t *t, const card_t *c, uint32_t first, bool open, const char *what)
{
    for (uint32_t p = 0; p < 256; p++) {
        int n = ask(t, BYTES(0x30, (uint8_t)p));
        t->authed = open; /* a refusal takes it */
        if (!may(c, p, first, open)) {
            CHECK(n == NAK(0), "%s: READ %u gave %d", what, (unsigned)p, n);
            continue;
        }
        CHECK(n == 16, "%s: READ %u gave %d", what, (unsigned)p, n);
        for (uint32_t i = 0, at = p; n == 16 && i < 4; i++) {
            CHECK(page_is(c, got + 4 * i, at), "%s: READ %u, page %u of it is not %u", what, (unsigned)p, (unsigned)i,
                  (unsigned)at);
            at = may(c, at + 1, first, open) ? at + 1 : 0;
        }
    }
}

static void every_fast_read(card_nt_side_t *t, const card_t *c, uint32_t first, bool open, uint32_t step, const char *what)
{
    for (uint32_t a = 0; a < 256; a += step) {
        bool all = true;
        for (uint32_t b = a; b < 256; b++) {
            all = all && may(c, b, first, open);
            if (all && (b - a) % step && b + 2 < c->nt.pages)
                continue;
            int n = ask(t, BYTES(0x3A, (uint8_t)a, (uint8_t)b));
            t->authed = open;
            CHECK(n == (all ? (int)(4 * (b - a + 1)) : NAK(0)), "%s: FAST_READ %u %u gave %d", what, (unsigned)a,
                  (unsigned)b, n);
            for (uint32_t p = a; n > 0 && p <= b; p++) {
                if (!page_is(c, got + 4 * (p - a), p)) {
                    CHECK(0, "%s: FAST_READ %u %u, page %u", what, (unsigned)a, (unsigned)b, (unsigned)p);
                    break;
                }
            }
        }
        CHECK(!a || ask(t, BYTES(0x3A, (uint8_t)a, (uint8_t)(a - 1))) == NAK(0), "backwards");
        t->authed = open;
    }
}

static void test_reads(void)
{
    card_nt_side_t t;

    for (uint32_t type = 0; type < NT_TYPES; type++) {
        const char *what = nt_types[type].name;
        make(&card, (nt_type_t)type);
        CHECK(card_nt_begin(&t, &card), "%s", what);
        card_nt_selected(&t);
        every_read(&t, &card, 256, false, what);
        every_fast_read(&t, &card, 256, false, type == NT_213 ? 1 : 7, what);
    }

    /* the data sheet's example: NTAG213, page 44, then 0, 1, 2 */
    make(&card, NT_213);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, BYTES(0x30, 44)) == 16 && !memcmp(got, "\0\0\0\0", 4) && !memcmp(got + 4, card.data, 12), "roll-over");

    /* pages not read in the middle */
    forget(&card, 10);
    card.known[4 * 20 / 8] &= (uint8_t)~1u; /* a byte is enough */
    card_nt_begin(&t, &card);
    every_read(&t, &card, 256, false, "holes");
    every_fast_read(&t, &card, 256, false, 1, "holes");

    /* nothing known */
    memset(card.known, 0, sizeof card.known);
    CHECK(!card_nt_begin(&t, &card), "no page known");
    CHECK(ask(&t, BYTES(0x30, 0)) == NAK(0), "page 0 not known");
}

static void test_protected(void)
{
    static const uint8_t types[] = {NT_UL11, NT_UL21, NT_213, NT_215, NT_216, NT_FEIJU213};
    static const uint8_t auth[5] = {0x1B, 0x31, 0x32, 0x33, 0x34};
    card_nt_side_t t;

    for (uint32_t i = 0; i < sizeof types; i++) {
        const nt_info_t *info = &nt_types[types[i]];
        for (uint32_t first = 0; first <= info->pages; first += first < 6 || first + 8 > info->pages ? 1 : 13) {
            make(&card, (nt_type_t)types[i]);
            password(&card);
            protect(&card, first, 0x80);
            card_nt_begin(&t, &card);
            every_read(&t, &card, first, false, info->name);
            every_fast_read(&t, &card, first, false, 7, info->name);
            CHECK(ask(&t, auth, 5) == 2 && !memcmp(got, pack, 2) && t.authed, "%s: PWD_AUTH", info->name);
            every_read(&t, &card, first, true, info->name);
            every_fast_read(&t, &card, first, true, 7, info->name);
            CHECK(ask(&t, auth, 5) == 2, "again");
            card_nt_selected(&t);
            CHECK(!t.authed, "a new selection closes it");

            protect(&card, first, 0x00); /* for writing only */
            card_nt_begin(&t, &card);
            every_read(&t, &card, 256, false, info->name);
        }

        /* read without the password: from AUTH0 on nothing is known, the configuration neither */
        make(&card, (nt_type_t)types[i]);
        for (uint32_t p = 9; p < card.nt.pages; p++)
            forget(&card, p);
        card_nt_begin(&t, &card);
        every_read(&t, &card, 9, false, info->name);
        CHECK(ask(&t, BYTES(0x30, info->pwd)) == NAK(0), "%s: the password page behind the unread ones", info->name);
        CHECK(ask(&t, auth, 5) == NAK(0), "%s: password not known", info->name);

        /* AUTH0 known, the access byte behind it not */
        make(&card, (nt_type_t)types[i]);
        put_page(&card, info->cfg, 4, 0, 0, (uint8_t)(info->cfg + 1u));
        forget(&card, info->cfg + 1u);
        card_nt_begin(&t, &card);
        every_read(&t, &card, info->cfg + 1u, false, info->name);
    }

    /* Ultralight C: from page 48 none; for reading too; for writing only */
    make(&card, NT_ULC);
    put_page(&card, 42, 20, 0, 0, 0);
    card_nt_begin(&t, &card);
    every_read(&t, &card, 20, false, "UL C");
    put_page(&card, 43, 1, 0, 0, 0);
    card_nt_begin(&t, &card);
    every_read(&t, &card, 256, false, "UL C, for writing");
}

static void test_password(void)
{
    static const uint8_t good[5] = {0x1B, 0x31, 0x32, 0x33, 0x34}, zero[5] = {0x1B}, bad[5] = {0x1B, 0x31, 0x32, 0x33, 0x35};
    card_nt_side_t t;

    /* not known: neither the 00 a tag shows nor anything else */
    make(&card, NT_213);
    protect(&card, 20, 0x80);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, zero, 5) == NAK(0) && !t.authed, "00 for a password not known");
    CHECK(ask(&t, good, 5) == NAK(0), "a password not known");
    CHECK(ask(&t, BYTES(0x30, 20)) == NAK(0), "still closed");

    /* known, wrong; a wrong one closes what was open, a hundred of them lock nothing */
    password(&card);
    protect(&card, 20, 0x87);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, good, 5) == 2 && ask(&t, BYTES(0x30, 20)) == 16, "open");
    CHECK(ask(&t, bad, 5) == NAK(0) && !t.authed, "wrong");
    for (uint32_t i = 0; i < 100; i++)
        ask(&t, bad, 5);
    CHECK(ask(&t, good, 5) == 2, "locked by wrong ones");
    CHECK(ask(&t, BYTES(0x30, 43)) == 16 && !memcmp(got, "\0\0\0\0\0\0\0\0", 8), "password and PACK are shown");
    CHECK(ask(&t, BYTES(0x3A, 40, 44)) == 20 && !memcmp(got + 12, "\0\0\0\0\0\0\0\0", 8), "by FAST_READ");
    CHECK(ask(&t, BYTES(0x1B, 0x31, 0x32, 0x33)) == NAK(0), "three bytes");

    /* a password of 00 the user gave is one */
    make(&card, NT_213);
    put_page(&card, 43, 0, 0, 0, 0);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, zero, 5) == 2 && !got[0] && !got[1], "00 given; the PACK not known");

    make(&card, NT_UL);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, zero, 5) == NAK(0), "a type without a password");
}

static void test_others(void)
{
    static const uint8_t refused[][8] = {{6, 0xA2, 4, 1, 2, 3, 4}, {2, 0xA0, 4}, {6, 0xA5, 0, 1, 0, 0, 0},
                                         {2, 0x1A, 0}, {2, 0xC2, 0xFF}, {3, 0x30, 4, 0}, {1, 0x30}, {2, 0x3A, 4},
                                         {4, 0x3A, 4, 5, 6}, {2, 0x60, 0}, {2, 0x3C, 1}, {1, 0x3C}, {1, 0x39}, {2, 0x39, 3}};
    static const uint8_t unknown[][8] = {{2, 0xE0, 0x50}, {2, 0x60 + 1, 4}, {2, 0x50, 1}, {3, 0x50, 0, 0}, {2, 0x40, 0},
                                         {1, 0x43}, {2, 0xF0, 0}, {2, 0x93, 0x20}, {5, 0, 0, 0, 0, 0}};
    card_nt_side_t t;
    card_t before;

    make(&card, NT_213);
    password(&card);
    before = card;
    CHECK(card_nt_begin(&t, &card), "begin");
    CHECK(ask(&t, BYTES(0x60)) == 8 && !memcmp(got, card.nt.version, 8), "GET_VERSION");
    CHECK(ask(&t, BYTES(0x3C, 0)) == 32 && !memcmp(got, card.nt.signature, 32), "READ_SIG");
    for (uint32_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
        CHECK(ask(&t, refused[i] + 1, refused[i][0]) == NAK(0), "%02X is not refused", refused[i][1]);
    for (uint32_t i = 0; i < sizeof unknown / sizeof unknown[0]; i++)
        CHECK(ask(&t, unknown[i] + 1, unknown[i][0]) == SILENT, "%02X is answered", unknown[i][1]);
    CHECK(card_nt_frame(&t, BYTES(0x50, 0x00, 0x57, 0xCD)) == CARD_NT_HALT, "HLTA");
    CHECK(whole(&t, card_nt_frame(&t, BYTES(0x30, 0x04, 0x26, 0xEF))) == NAK(1), "a wrong CRC");
    CHECK(whole(&t, card_nt_frame(&t, BYTES(0x50, 0x00, 0x57, 0xCC))) == NAK(1), "HLTA with a wrong CRC");
    CHECK(!memcmp(&before, &card, sizeof card), "the card has changed");

    /* the counter: off, on, behind the password; never counted up */
    CHECK(ask(&t, BYTES(0x39, 2)) == NAK(0), "a counter that is off");
    protect(&card, 0xFF, 0x10);
    card_nt_begin(&t, &card);
    for (uint32_t i = 0; i < 3; i++)
        CHECK(ask(&t, BYTES(0x39, 2)) == 3 && got[0] == 9 && got[1] == 6 && got[2] == 3, "counter 2");
    CHECK(ask(&t, BYTES(0x39, 0)) == NAK(0) && ask(&t, BYTES(0x39, 1)) == NAK(0), "an NTAG has number 2 only");
    protect(&card, 0xFF, 0x18);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, BYTES(0x39, 2)) == NAK(0), "behind the password");
    CHECK(ask(&t, BYTES(0x1B, 0x31, 0x32, 0x33, 0x34)) == 2 && ask(&t, BYTES(0x39, 2)) == 3, "after it");
    forget(&card, 42);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, BYTES(0x39, 2)) == NAK(0), "the configuration not known");
    make(&card, NT_UL11);
    card_nt_begin(&t, &card);
    for (uint8_t i = 0; i < 3; i++)
        CHECK(ask(&t, BYTES(0x39, i)) == 3 && got[0] == 3 * (i + 1), "EV1 counter %u", i);

    /* what the type does not have */
    make(&card, NT_UL);
    card_nt_begin(&t, &card);
    CHECK(ask(&t, BYTES(0x60)) == NAK(0) && ask(&t, BYTES(0x3C, 0)) == NAK(0) && ask(&t, BYTES(0x39, 0)) == NAK(0),
          "a plain Ultralight");
}

static uint32_t seed = 1;

static uint32_t any(uint32_t below)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % below;
}

/* ---- writing ---- */

/* the lock bits of the data sheets: byte and bit, the pages from .. to it closes, byte and bit of its block-locking bit.
 * Page 2: byte 0 is its byte 2 */
typedef struct {
    uint8_t byte, bit, from, to, bl_byte, bl_bit;
} lock_t;

static const lock_t static_locks[] = {{0, 3, 3, 3, 0, 0},   {0, 4, 4, 4, 0, 1},   {0, 5, 5, 5, 0, 1},   {0, 6, 6, 6, 0, 1},
                                      {0, 7, 7, 7, 0, 1},   {1, 0, 8, 8, 0, 1},   {1, 1, 9, 9, 0, 1},   {1, 2, 10, 10, 0, 2},
                                      {1, 3, 11, 11, 0, 2}, {1, 4, 12, 12, 0, 2}, {1, 5, 13, 13, 0, 2}, {1, 6, 14, 14, 0, 2},
                                      {1, 7, 15, 15, 0, 2}};
static const lock_t locks_ul21[] = {{0, 0, 16, 17, 2, 0}, {0, 1, 18, 19, 2, 0}, {0, 2, 20, 21, 2, 1}, {0, 3, 22, 23, 2, 1}, {0, 4, 24, 25, 2, 2},
                                    {0, 5, 26, 27, 2, 2}, {0, 6, 28, 29, 2, 3}, {0, 7, 30, 31, 2, 3}, {1, 0, 32, 33, 2, 4}, {1, 1, 34, 35, 2, 4}};
static const lock_t locks_213[] = {{0, 0, 16, 17, 2, 0}, {0, 1, 18, 19, 2, 0}, {0, 2, 20, 21, 2, 1}, {0, 3, 22, 23, 2, 1},
                                   {0, 4, 24, 25, 2, 2}, {0, 5, 26, 27, 2, 2}, {0, 6, 28, 29, 2, 3}, {0, 7, 30, 31, 2, 3},
                                   {1, 0, 32, 33, 2, 4}, {1, 1, 34, 35, 2, 4}, {1, 2, 36, 37, 2, 5}, {1, 3, 38, 39, 2, 5}};
static const lock_t locks_215[] = {{0, 0, 16, 31, 2, 0}, {0, 1, 32, 47, 2, 0},  {0, 2, 48, 63, 2, 1},   {0, 3, 64, 79, 2, 1},
                                   {0, 4, 80, 95, 2, 2}, {0, 5, 96, 111, 2, 2}, {0, 6, 112, 127, 2, 3}, {0, 7, 128, 129, 2, 3}};
static const lock_t locks_216[] = {{0, 0, 16, 31, 2, 0},   {0, 1, 32, 47, 2, 0},   {0, 2, 48, 63, 2, 1},   {0, 3, 64, 79, 2, 1},
                                   {0, 4, 80, 95, 2, 2},   {0, 5, 96, 111, 2, 2},  {0, 6, 112, 127, 2, 3}, {0, 7, 128, 143, 2, 3},
                                   {1, 0, 144, 159, 2, 4}, {1, 1, 160, 175, 2, 4}, {1, 2, 176, 191, 2, 5}, {1, 3, 192, 207, 2, 5},
                                   {1, 4, 208, 223, 2, 6}, {1, 5, 224, 225, 2, 6}};
static const lock_t locks_ulc[] = {{0, 1, 16, 19, 0, 0}, {0, 2, 20, 23, 0, 0}, {0, 3, 24, 27, 0, 0}, {0, 5, 28, 31, 0, 4}, {0, 6, 32, 35, 0, 4},
                                   {0, 7, 36, 39, 0, 4}, {1, 4, 41, 41, 1, 0}, {1, 5, 42, 42, 1, 1}, {1, 6, 43, 43, 1, 2}, {1, 7, 44, 47, 1, 3}};

static const struct {
    uint8_t type, pages, dyn, dyn_bytes; /* bytes of the dynamic page that are ORed */
    uint8_t cfg, pwd;
    bool at_once; /* lock bits: else from the next selection on */
    const lock_t *locks;
    uint32_t n;
} kinds[] = {{NT_UL, 16, 0, 0, 0, 0, false, NULL, 0},          {NT_UL11, 20, 0, 0, 16, 18, true, NULL, 0},
             {NT_UL21, 41, 36, 3, 37, 39, true, locks_ul21, 10}, {NT_213, 45, 40, 3, 41, 43, true, locks_213, 12},
             {NT_215, 135, 130, 3, 131, 133, true, locks_215, 8}, {NT_216, 231, 226, 3, 227, 229, true, locks_216, 14},
             {NT_ULC, 48, 40, 2, 0, 0, false, locks_ulc, 10}};
#define KINDS (sizeof kinds / sizeof kinds[0])

static card_nt_side_t side;
static card_t served; /* the side's: a copy of card at the start */

static void settle(void)
{
    while (card_nt_settle(&side)) {
    }
}

static void begin_side(void)
{
    served = card;
    CHECK(card_nt_begin(&side, &served), "begin");
    card_nt_selected(&side);
}

/* a delivered one without lock bits */
static void make_open(uint32_t type)
{
    make(&card, (nt_type_t)type);
    put_page(&card, 2, 0x44, 0x48, 0, 0);
    put_page(&card, 3, 0xE1, 0x10, 0x12, 0);
    if (nt_types[type].dyn)
        put_page(&card, nt_types[type].dyn, 0, 0, 0, 0xBD);
    if (type == NT_ULC)
        put_page(&card, 41, 0, 0, 0, 0);
}

static int put(uint32_t page, const uint8_t d[4])
{
    return ask(&side, BYTES(0xA2, (uint8_t)page, d[0], d[1], d[2], d[3]));
}

/* the card after all of it is in the card */
static void same_card(const char *what, uint32_t a, uint32_t b)
{
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "%s %u, %u: the card is another", what, (unsigned)a, (unsigned)b);
}

/* card after a WRITE that is allowed, no lock page */
static void now_has(uint32_t page, const uint8_t d[4])
{
    uint8_t v[4];

    memcpy(v, d, 4);
    if (page == 3) {
        for (uint32_t i = 0; i < 4; i++)
            v[i] |= card.data[12 + i];
    }
    if (card.nt.type == NT_ULC && page == 41) { /* counts from 0 */
        v[2] = card.data[41 * 4 + 2];
        v[3] = card.data[41 * 4 + 3];
    }
    card_put(&card, 4 * page, v, 4);
}

/* a bit of a lock byte: page 2, or the dynamic page */
static uint8_t *lock_at(card_t *c, uint32_t dyn, uint32_t byte)
{
    return c->data + (dyn ? 4 * dyn : 10) + byte;
}

static void test_locks(void)
{
    for (uint32_t k = 0; k < KINDS; k++) {
        const char *what = nt_types[kinds[k].type].name;
        uint32_t rows = 13 + kinds[k].n;
        CHECK(nt_types[kinds[k].type].pages == kinds[k].pages, "%s", what);
        for (uint32_t r = 0; r <= rows; r++) { /* the last: no bit at all */
            const lock_t *l = r < 13 ? &static_locks[r] : r < rows ? &kinds[k].locks[r - 13] : NULL;
            uint32_t dyn = r < 13 ? 0 : kinds[k].dyn;
            for (uint32_t p = 0; p < 256; p++) {
                uint8_t d[4] = {(uint8_t)(p * 7 + 1), (uint8_t)(p + 3), 0x77, 0x20};
                make_open(kinds[k].type);
                if (l)
                    *lock_at(&card, dyn, l->byte) |= (uint8_t)(1u << l->bit);
                if (p == 2 || (kinds[k].dyn && p == kinds[k].dyn))
                    continue; /* below */
                begin_side();
                bool may = p >= 2 && p < kinds[k].pages && !(l && p >= l->from && p <= l->to);
                int v = put(p, d);
                CHECK(v == (may ? ACK : NAK(0)) && (!may || last == CARD_NT_WRITE), "%s: lock %u, page %u: %d", what, (unsigned)r, (unsigned)p, v);
                if (may)
                    now_has(p, d);
                CHECK(side.changed == may, "changed");
                bool shown = p < kinds[k].pages && !(kinds[k].pwd && p >= kinds[k].pwd) && !(kinds[k].type == NT_ULC && p >= 44);
                if (may && shown)
                    CHECK(ask(&side, BYTES(0x30, (uint8_t)p)) == 16 && !memcmp(got, card.data + 4 * p, 4), "%s: page %u read back", what, (unsigned)p);
                same_card(what, r, p);
            }
        }

        /* the lock bytes themselves: any bits onto any others */
        for (uint32_t round = 0; round < 3000; round++) {
            bool of2 = !kinds[k].dyn || round & 1;
            uint32_t bytes = of2 ? 2 : kinds[k].dyn_bytes, dyn = of2 ? 0 : kinds[k].dyn, page = of2 ? 2 : dyn;
            const lock_t *l = of2 ? static_locks : kinds[k].locks;
            uint32_t n = of2 ? 13 : kinds[k].n;
            uint8_t d[4], was[3] = {0}, free[3] = {0xFF, 0xFF, 0xFF};
            make_open(kinds[k].type);
            for (uint32_t i = 0; i < 4; i++)
                d[i] = (uint8_t)(round % 7 ? any(256) : 0xFF);
            for (uint32_t i = 0; i < bytes; i++) {
                was[i] = round % 5 ? (uint8_t)(any(256) & any(256)) : 0;
                *lock_at(&card, dyn, i) = was[i];
            }
            for (uint32_t i = 0; i < n; i++) {
                if (was[l[i].bl_byte] >> l[i].bl_bit & 1)
                    free[l[i].byte] &= (uint8_t)~(1u << l[i].bit);
            }
            begin_side();
            CHECK(put(page, d) == ACK, "%s: the lock bytes at %u", what, (unsigned)page);
            for (uint32_t i = 0; i < bytes; i++)
                *lock_at(&card, dyn, i) |= d[of2 ? 2 + i : i] & free[i];
            CHECK((last == CARD_NT_SAME) == !memcmp(card.data + 4 * page, served.data + 4 * page, 4), "same");

            /* in force at once or from the next selection on, all pages it closes */
            for (uint32_t later = 0; later < 2; later++) {
                for (uint32_t i = 0; i < n; i++) {
                    bool closed = (later || kinds[k].at_once ? *lock_at(&card, dyn, l[i].byte) : was[l[i].byte]) >> l[i].bit & 1;
                    uint32_t p = any(2) ? l[i].from : l[i].to;
                    if (p == 41 && kinds[k].type == NT_ULC)
                        continue; /* its counter: below */
                    if (p == 3 && !closed)
                        CHECK(put(3, (const uint8_t[4]){0}) == ACK, "%s: page 3", what);
                    else
                        CHECK(put(p, card.data + 4 * p) == (closed ? NAK(0) : ACK), "%s: page %u, lock %u, %u", what, (unsigned)p, closed, (unsigned)later);
                    if (kinds[k].type == NT_ULC && p >= 44 && !closed)
                        now_has(p, (const uint8_t[4]){0}); /* known now */
                }
                card_nt_selected(&side);
            }
            same_card(what, 2, round);
        }
    }

    /* lock bytes, or a page whose bits stay, that are not known; types without rules */
    make_open(NT_213);
    forget(&card, 2);
    begin_side();
    for (uint32_t p = 0; p < 16; p++)
        CHECK(put(p, card.data) == NAK(0), "page %u, lock bytes not known", (unsigned)p);
    CHECK(put(16, card.data) == ACK, "page 16");
    make_open(NT_216);
    forget(&card, 3);
    forget(&card, 226);
    begin_side();
    CHECK(put(3, card.data) == NAK(0) && put(226, card.data) == NAK(0) && put(16, card.data) == NAK(0) && put(225, card.data) == NAK(0), "not known");
    CHECK(put(15, card.data) == ACK, "page 15");
    for (uint32_t type = 0; type < NT_TYPES; type++) {
        bool rules = false;
        for (uint32_t k = 0; k < KINDS; k++)
            rules = rules || kinds[k].type == type;
        make_open(type);
        CHECK(card_nt_takes(&card) == rules, "%s", nt_types[type].name);
        if (rules)
            continue;
        begin_side();
        for (uint32_t p = 0; p < 256; p++)
            CHECK(put(p, card.data) == NAK(0) && ask(&side, BYTES(0xA0, (uint8_t)p)) == NAK(0), "%s: page %u", nt_types[type].name, (unsigned)p);
        same_card(nt_types[type].name, 0, 0);
    }
}

/* AUTH0, PROT, CFGLCK, password and PACK: the old ones until the next selection */
static void test_settings(void)
{
    static const uint8_t d[4] = {0x91, 0x92, 0x93, 0x94};

    for (uint32_t k = 0; k < KINDS; k++) {
        const char *what = nt_types[kinds[k].type].name;
        uint32_t cfg = kinds[k].cfg, word = kinds[k].pwd;
        if (!cfg)
            continue;
        for (uint32_t first = 0; first <= kinds[k].pages; first += first < 6 || first + 9 > kinds[k].pages ? 1 : 11) {
            for (uint32_t how = 0; how < 8; how++) { /* PROT, CFGLCK, the password given */
                bool open = how & 4;
                for (uint32_t p = 2; p < kinds[k].pages; p++) {
                    if (p > 6 && p + 9 < kinds[k].pages && p + 1 != first && p != first)
                        continue;
                    make_open(kinds[k].type);
                    password(&card);
                    protect(&card, first, (uint8_t)((how & 1) << 7 | (how & 2) << 5));
                    begin_side();
                    if (open)
                        CHECK(ask(&side, BYTES(0x1B, 0x31, 0x32, 0x33, 0x34)) == 2, "PWD_AUTH");
                    bool may = (p < first || open) && !((p == cfg || p == cfg + 1) && how & 2);
                    uint8_t zero[4] = {0};
                    bool lock = p == 2 || p == kinds[k].dyn;
                    CHECK(put(p, lock ? zero : d) == (may ? ACK : NAK(0)), "%s: AUTH0 %u, %u, page %u", what, (unsigned)first, (unsigned)how, (unsigned)p);
                    if (may && !lock)
                        now_has(p, d);
                    same_card(what, first, p);
                }
            }
        }

        /* new settings by a reader */
        make_open(kinds[k].type);
        begin_side();
        CHECK(ask(&side, BYTES(0x1B, 9, 8, 7, 6)) == NAK(0), "%s: no password known", what);
        card_nt_selected(&side);
        CHECK(put(word, (const uint8_t[]){9, 8, 7, 6}) == ACK && put(word + 1, (const uint8_t[]){0x55, 0x66, 0, 0}) == ACK, "%s: password", what);
        CHECK(ask(&side, BYTES(0x30, (uint8_t)word)) == 16 && !memcmp(got, "\0\0\0\0\0\0\0\0", 8), "%s: not shown", what);
        CHECK(put(cfg + 1, (const uint8_t[]){0xC0, 5, 0, 0}) == ACK && put(cfg, (const uint8_t[]){4, 0, 0, 8}) == ACK, "%s: configuration", what);
        CHECK(put(9, d) == ACK && ask(&side, BYTES(0x30, 9)) == 16 && !memcmp(got, d, 4), "%s: the old ones until the next selection", what);
        CHECK(put(cfg, (const uint8_t[]){4, 0, 0, 9}) == ACK, "%s: CFGLCK too", what);
        card_nt_selected(&side);
        CHECK(ask(&side, BYTES(0x30, 7)) == 16 && !memcmp(got + 8, card.data, 4), "%s: goes on with page 0", what);
        CHECK(put(8, d) == ACK && ask(&side, BYTES(0x30, 9)) == NAK(0), "%s: closed for reading", what);
        card_nt_selected(&side);
        CHECK(put(9, d) == NAK(0), "%s: closed for writing", what);
        card_nt_selected(&side);
        CHECK(ask(&side, BYTES(0x1B, 9, 8, 7, 6)) == 2 && got[0] == 0x55 && got[1] == 0x66, "%s: the new password and PACK", what);
        CHECK(ask(&side, BYTES(0x30, 9)) == 16 && !memcmp(got, d, 4) && put(9, (const uint8_t[]){1, 1, 1, 1}) == ACK, "%s: open", what);
        CHECK(put(word, pwd) == ACK && ask(&side, BYTES(0x1B, 9, 8, 7, 6)) == 2, "%s: the old password until the next selection", what);
        CHECK(put(cfg, d) == NAK(0), "%s: CFGLCK", what);
        card_nt_selected(&side);
        CHECK(ask(&side, BYTES(0x1B, 0x31, 0x32, 0x33, 0x34)) == 2 && put(cfg + 1, d) == NAK(0), "%s: CFGLCK of the other page", what);
        settle();
        CHECK(!memcmp(served.data + 4 * word, pwd, 4) && nt_page_known(&served, word) && served.data[4 * cfg + 3] == 9, "%s: in the card", what);
    }

    /* the NTAG's counter switched on by a reader */
    make_open(NT_213);
    begin_side();
    CHECK(put(42, (const uint8_t[]){0x10, 0, 0, 0}) == ACK && ask(&side, BYTES(0x39, 2)) == NAK(0), "counter still off");
    card_nt_selected(&side);
    CHECK(ask(&side, BYTES(0x39, 2)) == 3 && got[0] == 9, "counter on");

    /* read without the password: writing is closed from the first unread page on; the configuration not known */
    make_open(NT_213);
    for (uint32_t p = 20; p < 45; p++)
        forget(&card, p);
    begin_side();
    CHECK(put(15, d) == ACK && put(16, d) == NAK(0) && put(20, d) == NAK(0) && put(41, d) == NAK(0) && put(43, d) == NAK(0), "behind the unread ones");
    make_open(NT_213);
    forget(&card, 42);
    begin_side();
    CHECK(put(41, d) == NAK(0) && put(42, d) == NAK(0) && put(43, d) == ACK, "CFGLCK not known");
    make_open(NT_UL); /* a page not read is known by a WRITE */
    forget(&card, 9);
    begin_side();
    CHECK(ask(&side, BYTES(0x30, 9)) == NAK(0) && put(9, d) == ACK && ask(&side, BYTES(0x30, 9)) == 16 && !memcmp(got, d, 4), "known by a WRITE");
    now_has(9, d);
    same_card("known", 9, 0);
}

static void test_ulc(void)
{
    static const uint8_t d[4] = {0x91, 0x92, 0x93, 0x94};

    /* AUTH0, whatever AUTH1 says; its login is refused */
    for (uint32_t first = 0; first <= 48; first++) {
        for (uint8_t kind = 0; kind < 2; kind++) {
            make_open(NT_ULC);
            put_page(&card, 42, (uint8_t)first, 0, 0, 0);
            put_page(&card, 43, kind, 0, 0, 0);
            for (uint32_t p = 4; p < 48; p++) {
                if (p == 40 || p == 41)
                    continue;
                begin_side();
                CHECK(put(p, d) == (p < first ? ACK : NAK(0)), "UL C: AUTH0 %u, page %u", (unsigned)first, (unsigned)p);
                settle();
                CHECK(!memcmp(served.data + 4 * p, p < first ? d : card.data + 4 * p, 4), "in the card");
            }
        }
    }
    make_open(NT_ULC); /* protected for reading: 20 and up were not read */
    for (uint32_t p = 20; p < 48; p++)
        forget(&card, p);
    begin_side();
    CHECK(put(15, d) == ACK && put(20, d) == NAK(0) && put(44, d) == NAK(0) && ask(&side, BYTES(0x1A, 0)) == NAK(0), "unread");
    make_open(NT_ULC);
    begin_side();
    CHECK(put(42, (const uint8_t[]){10, 0, 0, 0}) == ACK && put(12, d) == ACK, "until the next selection");
    card_nt_selected(&side);
    CHECK(put(9, d) == ACK && put(12, d) == NAK(0) && ask(&side, BYTES(0x30, 12)) == NAK(0), "a new AUTH0");

    /* the key: taken, never shown, from a file neither */
    make_open(NT_ULC);
    put_page(&card, 45, 1, 2, 3, 4);
    begin_side();
    CHECK(put(44, d) == ACK && ask(&side, BYTES(0x30, 44)) == NAK(0) && ask(&side, BYTES(0x30, 45)) == NAK(0), "the key shown");
    CHECK(ask(&side, BYTES(0x30, 42)) == 16 && !memcmp(got + 8, card.data, 8), "goes on with page 0");
    settle();
    CHECK(!memcmp(served.data + 176, d, 4) && nt_page_known(&served, 44), "the key in the card");

    /* page 41: any value onto 0, then the lower half of byte 0 is added */
    static const struct { uint32_t is; uint8_t d[4]; int v; uint32_t then; } counts[] = {
        {0, {0x34, 0x12, 9, 9}, ACK, 0x1234}, {0, {0, 0, 0, 0}, ACK, 0}, {0, {0xFF, 0xFF, 0, 0}, ACK, 0xFFFF}, {1, {0xF3, 0x12, 9, 9}, ACK, 4},
        {0x00FF, {1, 0, 0, 0}, ACK, 0x0100}, {0xFFF0, {0x0F, 0, 0, 0}, ACK, 0xFFFF}, {0xFFF1, {0x0F, 0, 0, 0}, NAK(0), 0xFFF1},
        {0xFFFF, {1, 0, 0, 0}, NAK(0), 0xFFFF}, {0xFFFF, {0xF0, 0, 0, 0}, ACK, 0xFFFF}};
    for (uint32_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
        make_open(NT_ULC);
        put_page(&card, 41, (uint8_t)counts[i].is, (uint8_t)(counts[i].is >> 8), 0x5A, 0xA5);
        begin_side();
        CHECK(put(41, counts[i].d) == counts[i].v, "UL C counter %u", (unsigned)i);
        put_page(&card, 41, (uint8_t)counts[i].then, (uint8_t)(counts[i].then >> 8), 0x5A, 0xA5);
        same_card("UL C counter", i, 0);
    }
}

/* INCR_CNT of an EV1 */
static void test_counters(void)
{
    static const struct { uint32_t is; uint8_t by[4]; int v; uint32_t then; } counts[] = {
        {0, {1, 0, 0, 0}, ACK, 1}, {0, {1, 2, 3, 0xFF}, ACK, 0x030201}, {0x0000FF, {1, 0, 0, 0}, ACK, 0x100}, {5, {0, 0, 0, 1}, ACK, 5},
        {0, {0xFF, 0xFF, 0xFF, 0}, ACK, 0xFFFFFF}, {0xFFFFFE, {1, 0, 0, 0}, ACK, 0xFFFFFF}, {0xFFFFFE, {2, 0, 0, 0}, NAK(4), 0xFFFFFE},
        {0xFFFFFF, {1, 0, 0, 0}, NAK(4), 0xFFFFFF}, {0xFFFFFF, {0, 0, 0, 0}, ACK, 0xFFFFFF}, {2, {0xFF, 0xFF, 0xFF, 0}, NAK(4), 2}};

    for (uint32_t i = 0; i < 3 * sizeof counts / sizeof counts[0]; i++) {
        uint32_t n = i % 3, k = i / 3;
        const uint8_t *by = counts[k].by;
        make_open(i & 1 ? NT_UL11 : NT_UL21);
        protect(&card, 0, 0x80); /* no matter to it */
        card.nt.counter[n] = counts[k].is;
        begin_side();
        CHECK(ask(&side, BYTES(0xA5, (uint8_t)n, by[0], by[1], by[2], by[3])) == counts[k].v, "INCR_CNT %u", (unsigned)k);
        CHECK(side.changed == (counts[k].then != counts[k].is), "changed");
        card_nt_selected(&side);
        CHECK(ask(&side, BYTES(0x39, (uint8_t)n)) == 3 && (got[0] | (uint32_t)got[1] << 8 | (uint32_t)got[2] << 16) == counts[k].then, "READ_CNT %u",
              (unsigned)k);
        card.nt.counter[n] = counts[k].then;
        same_card("counter", k, n);
    }
    CHECK(ask(&side, BYTES(0xA5, 3, 1, 0, 0, 0)) == NAK(0) && ask(&side, BYTES(0xA5, 0, 1, 0, 0)) == NAK(0), "no such counter");
    for (uint32_t type = 0; type < NT_TYPES; type++) {
        if (type == NT_UL11 || type == NT_UL21)
            continue;
        make_open(type);
        begin_side();
        CHECK(ask(&side, BYTES(0xA5, 2, 1, 0, 0, 0)) == NAK(0) && ask(&side, BYTES(0xA5, 0, 1, 0, 0, 0)) == NAK(0), "%s", nt_types[type].name);
        same_card("no counter", type, 0);
    }
}

/* COMPAT_WRITE, wrong frames, a full queue */
static void test_write_frames(void)
{
    uint8_t d[34], f[40];

    for (uint32_t i = 0; i < sizeof d; i++)
        d[i] = (uint8_t)(0x31 + i);
    make_open(NT_213);
    begin_side();
    CHECK(ask(&side, BYTES(0xA0, 5)) == ACK && last == CARD_NT_ACK && !side.changed, "COMPAT_WRITE");
    CHECK(ask(&side, d, 16) == ACK && last == CARD_NT_WRITE, "its data");
    now_has(5, d);
    CHECK(ask(&side, BYTES(0x30, 5)) == 16 && !memcmp(got, d, 4) && !memcmp(got + 4, card.data + 24, 4), "4 bytes of the 16");
    CHECK(ask(&side, BYTES(0xA0, 5)) == ACK && ask(&side, d, 16) == ACK && last == CARD_NT_SAME && side.changed == 1, "the same again");
    CHECK(put(5, d) == ACK && last == CARD_NT_SAME && put(6, d) == ACK && last == CARD_NT_WRITE && side.changed == 2, "WRITE");
    now_has(6, d);
    CHECK(ask(&side, BYTES(0xA0, 0)) == NAK(0) && ask(&side, BYTES(0xA0, 1)) == NAK(0) && ask(&side, BYTES(0xA0, 45)) == NAK(0) &&
              ask(&side, BYTES(0xA0, 5, 1)) == NAK(0) && ask(&side, BYTES(0xA0)) == NAK(0), "refused at the command");
    CHECK(ask(&side, d, 16) == SILENT, "data without a command");
    for (uint32_t n = 1; n < 34; n++) {
        if (n == 16)
            continue;
        CHECK(ask(&side, BYTES(0xA0, 7)) == ACK, "COMPAT_WRITE");
        CHECK(ask(&side, d, n) == SILENT && !side.compat, "%u bytes of data", (unsigned)n);
        CHECK(ask(&side, d, 16) == SILENT, "the right ones after it");
        if (n < 6 || n > 6) /* A2 with a page and other than 4 bytes */
            CHECK(ask(&side, (memcpy(f + 1, d, 32), f[0] = 0xA2, f[1] = 7, f), n) == (n <= 6 ? NAK(0) : SILENT), "A2, %u bytes", (unsigned)n);
    }
    CHECK(ask(&side, BYTES(0xA0, 7)) == ACK, "COMPAT_WRITE");
    memcpy(f, d, 16);
    f[16] = f[17] = 0;
    CHECK(whole(&side, card_nt_frame(&side, f, 18)) == NAK(1) && ask(&side, d, 16) == SILENT, "data with a wrong CRC");
    CHECK(whole(&side, card_nt_frame(&side, (const uint8_t[]){0xA2, 7, 1, 2, 3, 4, 0, 0}, 8)) == NAK(1), "WRITE with a wrong CRC");
    CHECK(ask(&side, BYTES(0xA0, 7)) == ACK, "COMPAT_WRITE");
    card_nt_selected(&side);
    CHECK(ask(&side, d, 16) == SILENT, "data after a new selection");
    CHECK(ask(&side, BYTES(0xA0, 2)) == ACK && ask(&side, (const uint8_t[16]){1, 2, 0x10, 0}, 16) == ACK && put(4, d) == NAK(0), "lock bits by it");
    card.data[10] = 0x10;
    same_card("frames", 0, 0);

    /* the main loop does not come */
    make_open(NT_UL21);
    begin_side();
    for (uint32_t i = 0; i < CARD_NT_PUTS; i++) {
        uint8_t v[4] = {(uint8_t)i, 0x99, 0x98, 0x97};
        if (i == 7) {
            CHECK(ask(&side, BYTES(0xA5, 1, 1, 0, 0, 0)) == ACK, "counter");
            card.nt.counter[1]++;
            continue;
        }
        CHECK(put(4 + i, v) == ACK, "write %u", (unsigned)i);
        now_has(4 + i, v);
        memset(served.data + 4 * (4 + i), 0xEE, 4); /* as if the main loop were in the middle of it */
    }
    served.nt.counter[1] = 0xEEEEEE;
    every_read(&side, &card, 256, false, "from what waits");
    CHECK(ask(&side, BYTES(0x39, 1)) == 3 && got[0] == (uint8_t)card.nt.counter[1], "the counter from what waits");
    for (uint32_t i = 0; i < 100; i++) { /* takes no more room */
        CHECK(put(8, (const uint8_t[]){(uint8_t)i, 1, 1, 1}) == ACK && ask(&side, BYTES(0xA5, 1, 1, 0, 0, 0)) == ACK, "again %u", (unsigned)i);
        card.nt.counter[1]++;
    }
    now_has(8, (const uint8_t[]){99, 1, 1, 1});
    CHECK(put(30, d) == NAK(5) && side.changed == CARD_NT_PUTS, "one too many");
    CHECK(put(2, (const uint8_t[]){0, 0, 0xF8, 0xFF}) == NAK(5) && put(8, (const uint8_t[]){99, 1, 1, 1}) == ACK, "lock bits that were refused");
    CHECK(card_nt_settle(&side) && put(30, d) == ACK && put(31, d) == NAK(5), "room for one");
    now_has(30, d);
    same_card("queue", 0, 0);
}

/* any type, number of pages, content and frame; the card on the heap at its exact size for the address sanitizer */
static void test_hostile(void)
{
    card_t *c = malloc(sizeof *c), *before = malloc(sizeof *c);
    card_nt_side_t t;
    uint32_t written = 0;

    for (uint32_t round = 0; round < 3000; round++) {
        for (uint32_t i = 0; i < sizeof *c; i++)
            ((uint8_t *)c)[i] = (uint8_t)any(256);
        c->kind = CARD_ULTRALIGHT;
        if (round % 3)
            c->nt.type = any(2) ? kinds[any(KINDS)].type : (uint8_t)any(NT_TYPES);
        c->nt.pages = round % 4 ? (uint16_t)any(260) : c->nt.pages;
        if (round % 2)
            memset(c->known, 0xFF, sizeof c->known);
        if (round % 4 == 1 && c->nt.type < NT_TYPES) { /* open */
            memset(c->data + 10, 0, 2);
            memset(c->data + 4 * nt_types[c->nt.type].dyn, 0, 4);
            memset(c->data + 4 * nt_types[c->nt.type].cfg, 0xFF, 4);
        }
        *before = *c;
        card_nt_begin(&t, c);
        CHECK(t.pages <= CARD_NT_PAGES, "%u pages", t.pages);
        if (round % 5 == 0) { /* another card takes the memory meanwhile */
            memset(c, (int)any(256), sizeof *c);
            *before = *c;
        }
        for (uint32_t k = 0; k < 40; k++) {
            static const uint8_t first[] = {0x30, 0x3A, 0x60, 0x3C, 0x39, 0x1B, 0xA2, 0xA0, 0xA5, 0x1A, 0xC2, 0x50};
            uint32_t n = 1 + any(6);
            uint8_t f[6];
            for (uint32_t i = 0; i < 6; i++)
                f[i] = (uint8_t)any(256);
            f[0] = first[any(sizeof first)];
            f[1] = f[0] == 0xA5 ? f[1] % 4 : any(2) ? f[1] % 50 : f[1];
            if (ask(&t, f, f[0] == 0xA2 || f[0] == 0xA5 ? (any(4) ? 6 : n) : f[0] == 0xA0 && any(4) ? 2 : n) == ACK && last == CARD_NT_ACK) {
                uint8_t sixteen[40];
                for (uint32_t i = 0; i < sizeof sixteen; i++)
                    sixteen[i] = (uint8_t)any(256);
                ask(&t, sixteen, any(4) ? 16 : any(40));
            }
            written += last == CARD_NT_WRITE;
            if (!any(4))
                card_nt_selected(&t);
        }
        CHECK(!memcmp(before, c, sizeof *c), "the card has changed");
        while (card_nt_settle(&t)) {
        }
        CHECK(!memcmp(before->data, c->data, 8) && !memcmp(before->data + 4 * t.pages, c->data + 4 * t.pages, CARD_BYTES - 4 * t.pages),
              "pages 0, 1 or beyond the last one");
        for (uint32_t p = 0; p < 256; p++)
            CHECK(!memcmp(before->data + 4 * p, c->data + 4 * p, 4) || (t.touched[p / 32] >> p % 32 & 1), "page %u", (unsigned)p);
        memcpy(c->data, before->data, sizeof c->data);
        memcpy(c->known, before->known, sizeof c->known);
        memcpy(c->nt.counter, before->nt.counter, sizeof c->nt.counter);
        CHECK(!memcmp(before, c, sizeof *c), "more than pages and counters");
    }
    CHECK(written > 1000, "%u written", (unsigned)written);
    /* lengths beyond what was kept of the frame */
    make(c, NT_213);
    card_nt_begin(&t, c);
    uint8_t *f = malloc(10);
    memset(f, 0x30, 10);
    for (uint32_t n = 0; n <= 64; n++) {
        card_nt_said_t s = card_nt_frame(&t, f, n);
        CHECK(n >= 3 && n <= 8 ? s == CARD_NT_NAK && t.nak == 1 : s == CARD_NT_SILENT, "%u bytes", (unsigned)n);
    }
    free(f);
    c->kind = CARD_CLASSIC;
    CHECK(!card_nt_begin(&t, c), "a Classic");
    free(c);
    free(before);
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

static uint32_t pause_us = 150; /* of the reader, after an answer */

/* a frame of the reader and its answer into got: bytes, SILENT after 3 ms, or NAK(value) */
static int air(const uint8_t *f, uint32_t n, uint8_t bits, bool crc)
{
    uint32_t before = fake_cm_sent_n;

    fake_cm_frame(now_us() + pause_us, f, n, bits, crc);
    for (uint32_t i = 0; fake_cm_sent_n == before && i < 30; i++)
        fake_cm_run(100);
    if (fake_cm_sent_n == before)
        return SILENT;
    while (fake_cm_sending())
        fake_cm_run(100);
    const fake_cm_sent_t *s = &fake_cm_sent[before % FAKE_CM_SENT];
    if (before >= FAKE_CM_SENT) { /* no longer kept: make room */
        CHECK(0, "too many answers in one test");
        return SILENT;
    }
    CHECK(s->tx_mode == 0x00, "mode %02X", s->tx_mode);
    if (s->bits) {
        CHECK(s->n == 1 && s->bits == 4, "%u bytes, %u bits", s->n, s->bits);
        return NAK(s->data[0]);
    }
    memcpy(got, fake_cm_air, s->n < sizeof got ? s->n : sizeof got);
    return s->n;
}

/* with CRC_A both ways: without it */
static int tell(const uint8_t *f, uint32_t n)
{
    int r = air(f, n, 0, true);

    if (r < 0)
        return r;
    CHECK(iso_crc_ok(got, (uint32_t)r), "CRC of %d bytes", r);
    return r - 2;
}

static int wake(uint8_t cmd)
{
    return air(&cmd, 1, 7, false);
}

/* anticollision and select of the 7-byte UID, after an ATQA */
static bool levels(void)
{
    uint8_t s[7] = {0x93, 0x70, 0x88, uid[0], uid[1], uid[2]};

    if (air(BYTES(0x93, 0x20), 0, false) != 5 || memcmp(got, s + 2, 4))
        return false;
    s[6] = got[4];
    if (air(s, 7, 0, true) != 3 || got[0] != 0x04 || air(BYTES(0x95, 0x20), 0, false) != 5 || memcmp(got, uid + 3, 4))
        return false;
    s[0] = 0x95;
    memcpy(s + 2, got, 5);
    return air(s, 7, 0, true) == 3 && !got[0];
}

static bool chosen(void)
{
    return wake(0x26) == 2 && levels();
}

static void begin(const card_t *c)
{
    unit();
    *memcard_writable() = *c;
    memcard_new();
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && sim_pages(), "answering");
}

static void done(const card_t *c, const char *what)
{
    CHECK(!memcmp(memcard(), c, sizeof *c), "%s: the card in memory has changed", what);
    OK("simulate stop");
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "%s: still on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static void test_dump(void)
{
    static const uint8_t types[] = {NT_213, NT_215, NT_216};

    for (uint32_t i = 0; i < sizeof types; i++) {
        const nt_info_t *t = &nt_types[types[i]];
        make(&card, (nt_type_t)types[i]);
        begin(&card);
        fake_cm_late_each = 37; /* every 37th tick 200 us late */
        fake_cm_late_us = 200;
        pause_us = 400; /* or it speaks before the chip listens again */
        CHECK(chosen(), "%s: select", t->name);
        CHECK(tell(BYTES(0x60)) == 8 && !memcmp(got, card.nt.version, 8), "%s: version", t->name);
        uint32_t reads = 0;
        for (uint32_t p = 0; p < t->pages; p++, reads++) {
            int n = tell(BYTES(0x30, (uint8_t)p));
            CHECK(n == 16 && page_is(&card, got, p) && page_is(&card, got + 12, p + 3 < t->pages ? p + 3 : p + 3 - t->pages),
                  "%s: page %u: %d", t->name, (unsigned)p, n);
        }
        for (uint32_t p = 0; p < t->pages; p += 15, reads++) { /* as a reader whose FIFO holds 64 */
            uint32_t last = p + 14 < t->pages ? p + 14 : t->pages - 1u;
            int n = tell(BYTES(0x3A, (uint8_t)p, (uint8_t)last));
            CHECK(n == (int)(4 * (last - p + 1)) && page_is(&card, got, p) && page_is(&card, got + n - 4, last),
                  "%s: FAST_READ %u: %d", t->name, (unsigned)p, n);
        }
        int n = tell(BYTES(0x3A, 0, (uint8_t)(t->pages - 1u)));
        reads++;
        CHECK(n == 4 * t->pages, "%s: all at once: %d", t->name, n);
        for (uint32_t p = 0; p < t->pages; p++)
            CHECK(page_is(&card, got + 4 * p, p), "%s: page %u of all", t->name, (unsigned)p);
        CHECK(tell(BYTES(0x3C, 0)) == 32 && !memcmp(got, card.nt.signature, 32), "%s: signature", t->name);
        cm_counts_t k = counts();
        CHECK(k.reads == reads && !k.refused && !k.unsent && k.selects == 1, "%s: %u reads of %u, %u refused, %u unsent",
              t->name, (unsigned)k.reads, (unsigned)reads, (unsigned)k.refused, (unsigned)k.unsent);
        CHECK(k.react_us < 60, "%s: seen to Transmit %u us", t->name, (unsigned)k.react_us);
        CHECK(fake_cm_tick_worst < 60, "%s: a tick of %u us", t->name, (unsigned)fake_cm_tick_worst);
        CHECK(!fake_cm_lost, "%s: %u frames lost", t->name, (unsigned)fake_cm_lost);
        if (types[i] == NT_216)
            printf("  cardnt: seen to Transmit %u us, longest tick %u us\n", (unsigned)k.react_us,
                   (unsigned)fake_cm_tick_worst);
        pause_us = 150;
        done(&card, t->name);
    }
}

/* silence, the field off and on unseen, halt and wake */
static void test_states(void)
{
    static const uint8_t auth[5] = {0x1B, 0x31, 0x32, 0x33, 0x34};

    make(&card, NT_213);
    password(&card);
    protect(&card, 20, 0x80);
    begin(&card);
    CHECK(chosen() && tell(BYTES(0x30, 4)) == 16, "read");
    run(2000);
    CHECK(tell(BYTES(0x30, 8)) == 16 && page_is(&card, got, 8), "a read after 2 s");
    CHECK(tell(auth, 5) == 2 && !memcmp(got, pack, 2), "password");
    run(2000);
    CHECK(tell(BYTES(0x30, 20)) == 16 && page_is(&card, got, 20), "still open after 2 s");

    /* the field was off: REQA out of the selected state, and closed again */
    CHECK(chosen(), "REQA while selected");
    CHECK(tell(BYTES(0x30, 20)) == NAK(0), "closed after a new selection");
    CHECK(tell(BYTES(0x30, 4)) == SILENT, "after a refusal");
    CHECK(chosen() && tell(BYTES(0x30, 18)) == 16 && page_is(&card, got + 4, 19) && page_is(&card, got + 8, 0),
          "rolls over before the protected page");
    CHECK(wake(0x52) == 2 && levels() && tell(BYTES(0x30, 0)) == 16, "WUPA while selected");

    /* HLTA */
    CHECK(tell(BYTES(0x50, 0x00)) == SILENT && wake(0x26) == SILENT, "halted");
    CHECK(wake(0x52) == 2 && levels() && tell(BYTES(0x30, 0)) == 16, "woken");
    CHECK(tell(BYTES(0x30, 200)) == NAK(0) && wake(0x26) == SILENT, "refused: halted again");
    run(12);
    CHECK(wake(0x26) == 2 && levels(), "the halt forgotten");
    CHECK(tell(BYTES(0x50, 0x00)) == SILENT, "HLTA");
    CHECK(wake(0x52) == 2 && levels(), "woken");
    run(12);
    CHECK(tell(BYTES(0x30, 200)) == NAK(0) && wake(0x26) == 2, "the halt forgotten while selected");
    run(12);
    CHECK(tell(BYTES(0x93, 0x20)) == SILENT, "an anticollision out of turn");

    /* refusals and what comes after */
    CHECK(chosen() && air(BYTES(0x30, 0x04, 0x00, 0x00), 0, false) == NAK(1), "a wrong CRC");
    CHECK(chosen() && tell(BYTES(0x60)) == 8, "whole bytes again after 4 bits");
    CHECK(tell(BYTES(0xE0, 0x50)) == SILENT && tell(BYTES(0x60)) == SILENT, "RATS");
    static const uint8_t writes[][7] = {{6, 0xA2, 4, 1, 2, 3, 4}, {2, 0xA0, 4}, {6, 0xA5, 2, 1, 0, 0, 0}, {2, 0x1A, 0},
                                        {2, 0xC2, 0xFF}};
    for (uint32_t i = 0; i < sizeof writes / sizeof writes[0]; i++)
        CHECK(chosen() && tell(writes[i] + 1, writes[i][0]) == NAK(0), "%02X", writes[i][1]);
    uint8_t much[64];
    memset(much, 0xA2, sizeof much);
    CHECK(chosen() && air(much, 64, 0, false) == SILENT && wake(0x26) == 2, "64 bytes");

    cm_counts_t k = counts();
    char want[24];
    CHECK(k.react_us < 60 && !k.unsent, "seen to Transmit %u us, %u unsent", (unsigned)k.react_us, (unsigned)k.unsent);
    snprintf(want, sizeof want, "reads %u\r\n", (unsigned)k.reads);
    HAS("simulate", want);
    snprintf(want, sizeof want, "refused %u\r\n", (unsigned)k.refused);
    HAS("simulate", want);
    CHECK(k.refused == 9 && k.reads == 6, "%u refused, %u reads", (unsigned)k.refused, (unsigned)k.reads);
    done(&card, "states");
}

/* the interrupt away for too long, a Transmit that hangs, another card in memory */
static void test_trouble(void)
{
    make(&card, NT_216);
    begin(&card);
    CHECK(chosen(), "select");
    uint32_t sent = fake_cm_sent_n;
    fake_cm_frame(now_us() + 150, BYTES(0x3A, 0, 230), 0, true);
    fake_cm_run(5000);
    fake_cm_late_each = 1;
    fake_cm_late_us = 8000;
    fake_cm_run(100);
    fake_cm_late_each = 0;
    fake_cm_run(100000);
    CHECK(fake_cm_sent_n == sent + 1 && counts().unsent == 1 && !fake_cm_sending(), "%u unsent", (unsigned)counts().unsent);
    CHECK(!fake_violations, "bytes after the answer broke off");
    CHECK(tell(BYTES(0x30, 0)) == 16, "goes on");

    fake_cm_stuck = true;
    fake_cm_frame(now_us() + 150, BYTES(0x30, 250), 0, true);
    fake_cm_run(8000);
    fake_cm_stuck = false;
    CHECK(counts().unsent == 2 && chosen() && tell(BYTES(0x30, 0)) == 16, "after a refusal that hung");
    fake_cm_stuck = true;
    fake_cm_frame(now_us() + 150, BYTES(0x3A, 0, 230), 0, true);
    fake_cm_run(8000);
    fake_cm_stuck = false;
    CHECK(counts().unsent == 3 && tell(BYTES(0x30, 0)) == 16, "after a long answer that hung");
    done(&card, "trouble");

    begin(&card);
    CHECK(chosen(), "select");
    fake_cm_frame(now_us() + 150, BYTES(0x3A, 0, 230), 0, true);
    fake_cm_run(20000);
    memcard_begin(CARD_NONE);
    fake_cm_run(100000); /* a long round */
    CHECK(tell(BYTES(0x30, 0)) == 16, "a card gone: still its number of pages");
    run(2);
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off() && !fake_violations, "a change of the card stops it");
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

/* the line of a file that starts like this, past the app; false: no such file or line */
static bool line_of_file(const char *name, const char *start, char out_line[80])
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
    const char *at = strstr(text, start);
    if (!at)
        return false;
    snprintf(out_line, 80, "%.*s", (int)strcspn(at, "\r\n"), at);
    return true;
}

static uint32_t free_kb(void)
{
    uint32_t kb = 0;

    app_drive(&kb);
    return kb;
}

enum { CODE, COUNT, WAYS }; /* a code in pages 6 and 7 of an NTAG213 behind a password; counter 1 of an EV1 */

static uint32_t way, visits, visit_at, in_flash;
static bool within;

static void code_page(uint32_t n, uint32_t page, uint8_t to[4])
{
    n = n * 2654435761u + page; /* all four bytes change */
    for (uint32_t i = 0; i < 4; i++)
        to[i] = (uint8_t)(n >> 8 * i);
}

static bool counter_is(uint32_t v)
{
    return tell(BYTES(0x39, 1)) == 3 && (got[0] | (uint32_t)got[1] << 8 | (uint32_t)got[2] << 16) == v;
}

/* a visit: what the last one left, the next one, read back */
static bool visit(void)
{
    uint8_t is[8], next[16] = {0};

    fake_cm_sent_n = 0;
    if (wake(any(2) ? 0x26 : 0x52) != 2 || !levels())
        return false;
    if (way == COUNT) {
        if (!counter_is(500 + visits) || tell(BYTES(0xA5, 1, 1, 0, 0, 0)) != ACK)
            return false;
        visits++;
        return counter_is(500 + visits);
    }
    code_page(visits, 6, is);
    code_page(visits, 7, is + 4);
    if (tell(BYTES(0x1B, 0x31, 0x32, 0x33, 0x34)) != 2 || tell(BYTES(0x30, 6)) != 16 || memcmp(got, is, 8))
        return false;
    for (uint32_t p = 6; p < 8; p++) {
        code_page(visits + 1, p, next);
        if (any(2)) {
            if (tell(BYTES(0xA2, (uint8_t)p, next[0], next[1], next[2], next[3])) != ACK)
                return false;
        } else if (tell(BYTES(0xA0, (uint8_t)p)) != ACK || tell(next, 16) != ACK) {
            return false;
        }
    }
    visits++;
    code_page(visits, 6, is);
    code_page(visits, 7, is + 4);
    return tell(BYTES(0x30, 6)) == 16 && !memcmp(got, is, 8);
}

static bool saved_as(uint32_t n)
{
    char line[80], want[40];
    uint8_t v[4];

    if (way == COUNT) {
        snprintf(want, sizeof want, "Counter 1: %u", (unsigned)(500 + n));
        return line_of_file("orig sim.nfc", "Counter 1", line) && !strcmp(line, want);
    }
    for (uint32_t p = 6; p < 8; p++) {
        code_page(n, p, v);
        snprintf(want, sizeof want, "Page %u: %02X %02X %02X %02X", (unsigned)p, v[0], v[1], v[2], v[3]);
        if (!line_of_file("orig sim.nfc", p == 6 ? "Page 6:" : "Page 7:", line) || strcmp(line, want))
            return false;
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
static void begin_saved(uint32_t type)
{
    uint8_t v[4];

    make_open(type);
    if (type == NT_213) {
        password(&card);
        protect(&card, 6, 0x80);
        for (uint32_t p = 6; p < 8; p++) {
            code_page(0, p, v);
            card_put(&card, 4 * p, v, 4);
        }
    } else {
        card.nt.counter[1] = 500;
    }
    visits = 0;
    unit();
    fake_usb = false;
    memcard_set(&card);
    OK("save orig");
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && sim_pages() && sim_written(), "answering");
}

static void test_writing(void)
{
    char line[80];

    for (way = 0; way < WAYS; way++) {
        begin_saved(way == CODE ? NT_213 : NT_UL21);
        fake_cm_tick_worst = 0;
        in_flash = 0;
        uint32_t kb = 0, react = 0;
        for (uint32_t n = 1; n <= 1000; n++) {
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
                CHECK(saved_as(saved), "way %u, visit %u: the copy", (unsigned)way, (unsigned)n);
            }
            idle(1300);
            for (uint32_t i = 0; cards_busy() && i < 1000; i++)
                idle(10);
            CHECK(!memcard_changed() && saved_as(visits), "way %u, visit %u: %u is not in the copy", (unsigned)way, (unsigned)n, (unsigned)visits);
            kb = kb ? kb : free_kb();
            if (n % 100 == 0) { /* from the copy */
                cm_counts_t k = counts();
                react = k.react_us > react ? k.react_us : react;
                CHECK(!k.refused && !k.unsent && k.changed == (way == CODE ? 2 : 1), "%u refused, %u unsent, %u changed", (unsigned)k.refused, (unsigned)k.unsent,
                      (unsigned)k.changed);
                snprintf(line, sizeof line, "writes %u\r\nchanged %u\r\nsaved orig sim.nfc\r\n", (unsigned)k.writes, (unsigned)k.changed);
                HAS("simulate", line);
                CHECK(!strstr(out, "slow"), "%s", out);
                OK("load orig sim.nfc");
                CHECK(!sim_busy() && !strcmp(cards_file(), "orig sim.nfc"), "loaded");
                OK("simulate start");
                run(20);
            }
        }
        CHECK(in_flash > 200 && free_kb() == kb, "%u visits in a save, %u KB, %u before", (unsigned)in_flash, (unsigned)free_kb(), (unsigned)kb);
        CHECK(line_of_file("orig.nfc", way == CODE ? "Page 6:" : "Counter 1", line) &&
                  (way == CODE || !strcmp(line, "Counter 1: 500")), "the original: %s", line);
        CHECK(react < 70 && fake_cm_tick_worst < 80 && !fake_violations, "react %u us, a tick of %u us, %u violations", (unsigned)react,
              (unsigned)fake_cm_tick_worst, (unsigned)fake_violations);
        printf("  cardnt: %u visits during a save, seen to Transmit %u us, longest tick %u us\n", (unsigned)in_flash, (unsigned)react,
               (unsigned)fake_cm_tick_worst);

        /* stopped right after a visit; the page left while one waits */
        CHECK(visit(), "visit");
        OK("simulate stop");
        CHECK(sim_changed() == (way == CODE ? 2u : 1u) && memcard_changed(), "%u changed", (unsigned)sim_changed());
        idle(4000);
        CHECK(!memcard_changed() && saved_as(visits), "saved after a stop");
        for (uint32_t i = 0; i < 2; i++) { /* the original is as it was; again: a newer copy, page open */
            OK("load orig.nfc");
            CHECK(way == CODE ? memcard()->data[24] == card.data[24] && !memcmp(memcard()->data, card.data, 45 * 4) : memcard()->nt.counter[1] == 500, "orig.nfc");
        }
        sim_save_look(true);
        idle(3000);
        CHECK(sim_save_newer() && !strcmp(sim_save_newer(), "orig sim"), "a newer copy: %s", sim_save_newer() ? sim_save_newer() : "-");
        sim_save_look(false);
    }

    /* between COMPAT_WRITE and its data: silence, REQA, stop, another card */
    static const uint8_t data[16] = {1, 2, 3, 4, 5, 6, 7, 8};
    make_open(NT_213);
    begin(&card);
    fake_cm_sent_n = 0;
    CHECK(chosen() && tell(BYTES(0xA0, 9)) == ACK, "COMPAT_WRITE");
    run(2000);
    CHECK(tell(data, 16) == ACK && tell(BYTES(0x30, 9)) == 16 && !memcmp(got, data, 4), "data after 2 s");
    card_put(&card, 36, data, 4);
    CHECK(tell(BYTES(0xA0, 10)) == ACK && chosen() && tell(BYTES(0x30, 10)) == 16 && page_is(&card, got, 10), "REQA instead of the data");
    CHECK(tell(BYTES(0xA0, 10)) == ACK && tell(data, 15) == SILENT && wake(0x26) == 2, "short data");
    CHECK(chosen() && tell(BYTES(0xA0, 10)) == ACK && air(BYTES(1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 9), 0, false) == NAK(1) &&
              wake(0x26) == 2, "data with a wrong CRC");
    cm_counts_t k = counts();
    CHECK(k.writes == 1 && k.changed == 1 && k.refused == 1, "%u writes, %u changed, %u refused", (unsigned)k.writes, (unsigned)k.changed, (unsigned)k.refused);
    run(2);
    CHECK(chosen() && tell(BYTES(0xA0, 10)) == ACK, "COMPAT_WRITE");
    done(&card, "stop between command and data");
    begin(&card);
    uint32_t edits = memcard_edits();
    CHECK(chosen() && tell(BYTES(0xA2, 9, 1, 2, 3, 4)) == ACK && counts().writes == 1 && !counts().changed, "the same content");
    run(5);
    CHECK(memcard_edits() == edits, "nothing is another");
    CHECK(tell(BYTES(0xA2, 9, 5, 5, 5, 5)) == ACK, "WRITE");
    fake_cm_frame(now_us() + 150, BYTES(0xA2, 10, 1, 2, 3, 4), 0, true);
    memcard_begin(CARD_NONE);
    card_t gone = *memcard();
    fake_cm_run(5000);
    run(2);
    CHECK(!sim_busy() && !memcmp(memcard(), &gone, sizeof gone) && !fake_violations, "a write went to another card");

    /* a reader writes a whole tag as fast as it can, rounds of 50 ms and all pages */
    make_open(NT_216);
    begin(&card);
    pause_us = 100;
    CHECK(chosen(), "select");
    for (uint32_t p = 4; p < 226; p++) {
        uint8_t v[4] = {(uint8_t)p, 0x11, 0x22, 0x33};
        fake_cm_sent_n = 0;
        CHECK(tell(BYTES(0xA2, (uint8_t)p, v[0], v[1], v[2], v[3])) == ACK, "page %u", (unsigned)p);
        card_put(&card, 4 * p, v, 4);
        if (p % 15 == 0)
            run(1);
    }
    pause_us = 150;
    CHECK(tell(BYTES(0x3A, 0, 225)) == 904 && !memcmp(got, card.data, 904), "all of it");
    run(2);
    CHECK(counts().changed == 222 && !counts().refused, "%u changed", (unsigned)counts().changed);
    done(&card, "a whole tag");
}

/* where nothing is served: no page known, Capture keys */
static void test_not_served(void)
{
    make(&card, NT_213);
    memset(card.known, 0, sizeof card.known);
    unit();
    *memcard_writable() = card;
    memcard_new();
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && !sim_pages(), "up to the selection");
    CHECK(chosen() && tell(BYTES(0x30, 0)) == SILENT, "READ");
    CHECK(chosen(), "select");
    run(20); /* the field counts as off */
    CHECK(tell(BYTES(0x60)) == SILENT && !strstr(say("simulate"), "refused"), "%s", out);
    done(&card, "not served");

    make(&card, NT_213);
    unit();
    *memcard_writable() = card;
    memcard_new();
    OK("capture start");
    run(20);
    static const uint8_t s[7] = {0x93, 0x70, 0xDE, 0xAD, 0xBE, 0xEF, 0x22};
    CHECK(wake(0x26) == 2 && air(BYTES(0x93, 0x20), 0, false) == 5 && air(s, 7, 0, true) == 3, "Capture keys: select");
    CHECK(tell(BYTES(0x30, 0)) == SILENT && !counts().reads, "Capture keys: READ");
    OK("capture stop");
    run(5);
    CHECK(!fake_cm_ticking() && !fake_violations, "Capture keys");
}

int card_nt_suite(void)
{
    test_reads();
    test_protected();
    test_password();
    test_others();
    test_locks();
    test_settings();
    test_ulc();
    test_counters();
    test_write_frames();
    test_hostile();
    test_dump();
    test_states();
    test_trouble();
    test_writing();
    test_not_served();
    printf("  cardnt: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

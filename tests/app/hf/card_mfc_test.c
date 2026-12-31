/* SPDX-License-Identifier: MIT */
/* The card side of a Mifare Classic (docs/SIMULATE.md): card_mfc.c alone, then through the chip model of fake_cm.c.
 * The reader is made here from crypto1.c and checks each parity bit. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card_mfc.h"
#include "cardmode.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_cm.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_rf_int.h"
#include "fake_test_hw.h"
#include "fake_text.h"
#include "ff.h"
#include "iso14443a.h"
#include "memcard.h"
#include "mfc.h"
#include "sectors.h"
#include "sim.h"
#include "sim_save.h"
#include "volume.h"
#undef IN /* windows.h, by ff.h */

int card_mfc_suite(void);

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

static uint32_t seed = 1;

static uint32_t any(uint32_t below)
{
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % below;
}

/* ---- the cipher against its definition, bit by bit on a_i .. a_i+47 ---- */

static uint32_t parity(uint64_t x)
{
    uint32_t p = 0;

    for (; x; x &= x - 1)
        p ^= 1;
    return p;
}

static uint32_t ref_bit(uint64_t *s, uint32_t in, bool enc)
{
    static const uint32_t f[5] = {0xB48E, 0x9E98, 0x9E98, 0xB48E, 0x9E98};
    uint32_t i = 0;

    for (uint32_t n = 0; n < 5; n++) {
        uint32_t x = 0;
        for (uint32_t k = 0; k < 4; k++)
            x |= (uint32_t)(*s >> (9 + 8 * n + 2 * k) & 1) << k;
        i |= (f[n] >> x & 1) << n;
    }
    uint32_t ks = 0xEC57E80Au >> i & 1;
    *s = *s >> 1 | (uint64_t)(parity(*s & 0x0E882B0AD621ull) ^ in ^ (enc ? ks : 0)) << 47;
    return ks;
}

static void test_cipher(void)
{
    for (uint32_t round = 0; round < 2000; round++) {
        uint8_t key[6];
        uint64_t s = 0;
        crypto1_t c, d;
        for (uint32_t i = 0; i < 6; i++) {
            key[i] = (uint8_t)any(256);
            s |= (uint64_t)key[i] << 8 * i;
        }
        crypto1_init(&c, key);
        for (uint32_t i = 0; i < 24; i++) {
            uint8_t in = (uint8_t)any(256), want = 0, bits = 0;
            bool enc = any(2);
            d = c;
            for (uint32_t b = 0; b < 8; b++) {
                want |= (uint8_t)(ref_bit(&s, in >> b & 1, enc) << b);
                bits |= (uint8_t)(crypto1_bit(&d, in >> b & 1, enc) << b);
            }
            uint8_t ks = crypto1_byte(&c, in, enc);
            uint64_t t = s;
            CHECK(ks == want && bits == want && c.e == d.e && c.o == d.o, "key stream %02X, %02X", ks, want);
            CHECK(crypto1_peek(&c) == ref_bit(&t, 0, false), "peek");
        }
    }
    uint32_t x = 0x01200145;
    for (uint32_t n = 0; n < 300; n++) {
        uint32_t y = 0x01200145;
        for (uint32_t i = 0; i < n; i++)
            y = prng_next(y, 1);
        CHECK(prng_next(x, n) == y && prng_valid(y), "%u steps", (unsigned)n);
    }
}

/* ---- a card ---- */

static card_t card;

static uint32_t trailer_of(uint32_t block)
{
    return block < 128 ? block | 3 : block | 15;
}

static uint32_t sector_of(uint32_t block)
{
    return block < 128 ? block / 4 : 32 + (block - 128) / 16;
}

static uint32_t group_of(uint32_t block)
{
    return block < 128 ? block % 4 : block % 16 / 5;
}

/* access bits C1 C2 C3 of the four groups */
static void access(card_t *c, uint32_t sector, const uint8_t cond[4])
{
    uint32_t t = (sector < 32 ? sector * 4 + 3 : 128 + (sector - 32) * 16 + 15) * 16, c1 = 0, c2 = 0, c3 = 0;

    for (uint32_t g = 0; g < 4; g++) {
        c1 |= (cond[g] >> 2 & 1u) << g;
        c2 |= (cond[g] >> 1 & 1u) << g;
        c3 |= (cond[g] & 1u) << g;
    }
    c->data[t + 6] = (uint8_t)((~c2 & 15) << 4 | (~c1 & 15));
    c->data[t + 7] = (uint8_t)(c1 << 4 | (~c3 & 15));
    c->data[t + 8] = (uint8_t)(c3 << 4 | c2);
}

/* random content and keys; trailers 011, data blocks 100: all readable, by both keys */
static void make(card_t *c, uint32_t type, uint32_t uid_len)
{
    static const uint8_t cond[4] = {4, 4, 4, 3};

    memset(c, 0, sizeof *c);
    c->kind = CARD_CLASSIC;
    c->type = (uint8_t)type;
    c->id.uid_len = (uint8_t)uid_len;
    for (uint32_t i = 0; i < uid_len; i++)
        c->id.uid[i] = (uint8_t)(0x10 + any(200));
    if (uid_len == 4 && c->id.uid[0] == 0x88)
        c->id.uid[0] = 0x04;
    c->id.atqa[0] = 0x04;
    c->id.sak = 0x08;
    for (uint32_t i = 0; i < 16u * (mfc_types[type].last_block + 1u); i++) {
        uint8_t b = (uint8_t)any(256);
        card_put(c, i, &b, 1);
    }
    for (uint32_t s = 0; s < mfc_types[type].sectors; s++)
        access(c, s, cond);
    mfc_keys_from_trailers(c);
}

static void forget(card_t *c, uint32_t at)
{
    c->known[at / 8] &= (uint8_t)~(1u << at % 8);
}

/* ---- the reader ---- */

typedef struct {
    uint8_t data[24];
    uint32_t parity, bits; /* bits on air with the parity bits; 0: silence */
} heard_t;

/* a frame to the card and back, parity of byte k in bit k */
static heard_t (*air)(const uint8_t *data, uint32_t n, uint32_t parity);

static crypto1_t rc;
static bool inside;

static heard_t taken(const uint8_t *p, uint32_t len, uint32_t bits, bool raw)
{
    heard_t h = {{0}, 0, 0};

    if (!len)
        return h;
    if (!raw && bits) { /* a NAK */
        h.data[0] = p[0];
        h.bits = bits;
        return h;
    }
    if (!raw) {
        for (uint32_t i = 0; i < len; i++)
            h.parity |= odd_parity8(p[i]) << i;
        memcpy(h.data, p, len);
        h.bits = 9 * len;
        return h;
    }
    h.bits = 8 * len - (bits ? 8 - bits : 0);
    CHECK(h.bits <= 9 * sizeof h.data, "%u bits", (unsigned)h.bits);
    for (uint32_t i = 0; i < h.bits; i++) {
        uint32_t bit = p[i / 8] >> i % 8 & 1u;
        if (i % 9 == 8)
            h.parity |= bit << i / 9;
        else
            h.data[i / 9] |= (uint8_t)(bit << i % 9);
    }
    return h;
}

/* a frame with its CRC, encrypted inside a session; spoil: bits of the CRC turned over */
static heard_t transmit(const uint8_t *p, uint32_t n, uint16_t spoil)
{
    uint8_t f[40];
    uint32_t par = 0;
    uint16_t crc = iso_crc_a(p, n) ^ spoil;

    memcpy(f, p, n);
    f[n++] = (uint8_t)crc;
    f[n++] = (uint8_t)(crc >> 8);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t plain = f[i];
        if (inside)
            f[i] ^= crypto1_byte(&rc, 0, false);
        par |= (odd_parity8(plain) ^ (inside ? crypto1_peek(&rc) : 0)) << i;
    }
    return air(f, n, par);
}

static heard_t command(const uint8_t *p, uint32_t n)
{
    return transmit(p, n, 0);
}

/* the four bits of an ACK or a refusal; -1: silence, -2: something else */
static int four(heard_t h)
{
    int v = 0;

    if (!h.bits)
        return -1;
    CHECK(h.bits == 4 && !(h.data[0] >> 4), "%u bits for four", (unsigned)h.bits);
    if (h.bits != 4)
        return -2;
    for (uint32_t i = 0; i < 4; i++)
        v |= (int)((h.data[0] >> i & 1u) ^ crypto1_bit(&rc, 0, false)) << i;
    return v;
}

typedef enum { IN, NO_NUMBER, NOT_IN } login_t;

static uint32_t last_nt;

/* the card has this key and it is known */
static bool fits(uint32_t slot, uint32_t block, const uint8_t key[6])
{
    uint32_t s = sector_of(block);

    if (slot && card.readable_b[s])
        return !memcmp(key, card.data + 16 * trailer_of(block) + 10, 6);
    return (card.found[s] >> slot & 1) && !memcmp(key, card.key[s][slot], 6);
}

static login_t login(uint32_t slot, uint32_t block, const uint8_t key[6])
{
    const uint8_t *u = card.id.uid + card.id.uid_len - 4;
    uint32_t uid = (uint32_t)u[0] << 24 | (uint32_t)u[1] << 16 | (uint32_t)u[2] << 8 | u[3], nt = 0;
    bool nested = inside, right = fits(slot, block, key);
    heard_t h = command((const uint8_t[]){(uint8_t)(0x60 | slot), (uint8_t)block}, 2);

    inside = false;
    if (!h.bits)
        return NO_NUMBER;
    CHECK(h.bits == 36, "a number of %u bits", (unsigned)h.bits);
    crypto1_init(&rc, key);
    for (uint32_t k = 0; k < 4; k++) {
        uint8_t in = (uint8_t)(uid >> (24 - 8 * k)) ^ h.data[k];
        uint8_t n = h.data[k] ^ (nested ? crypto1_byte(&rc, in, true) : (crypto1_byte(&rc, in, false), 0));
        nt = nt << 8 | n;
        if (right || !nested)
            CHECK((h.parity >> k & 1) == (odd_parity8(n) ^ (nested ? crypto1_peek(&rc) : 0)), "parity of number byte %u", (unsigned)k);
    }
    if (right || !nested)
        CHECK(prng_valid(nt) && nt != last_nt, "number %08X", (unsigned)nt);
    last_nt = nt;
    uint8_t f[8];
    uint32_t par = 0, ar = prng_next(nt, 64), at = 0;
    for (uint32_t k = 0; k < 8; k++) {
        uint8_t p = k < 4 ? (uint8_t)any(256) : (uint8_t)(ar >> (24 - 8 * (k - 4)));
        f[k] = p ^ crypto1_byte(&rc, k < 4 ? p : 0, false);
        par |= (odd_parity8(p) ^ crypto1_peek(&rc)) << k;
    }
    h = air(f, 8, par);
    if (!h.bits)
        return NOT_IN;
    CHECK(h.bits == 36, "an answer of %u bits", (unsigned)h.bits);
    for (uint32_t k = 0; k < 4; k++) {
        uint8_t p = h.data[k] ^ crypto1_byte(&rc, 0, false);
        CHECK((h.parity >> k & 1) == (odd_parity8(p) ^ crypto1_peek(&rc)), "parity of answer byte %u", (unsigned)k);
        at = at << 8 | p;
    }
    CHECK(at == prng_next(nt, 96), "the card's answer");
    inside = true;
    return IN;
}

typedef enum { SILENCE, REFUSED, DATA } got_t;

/* any command inside; 16 bytes back */
static got_t ask(const uint8_t *p, uint32_t n, uint8_t out[16])
{
    heard_t h = command(p, n);

    if (!h.bits)
        return SILENCE;
    if (h.bits == 4) {
        int v = four(h);
        CHECK(v == 4, "a refusal %X", v);
        return REFUSED;
    }
    CHECK(h.bits == 162, "a block of %u bits", (unsigned)h.bits);
    for (uint32_t k = 0; k < 18; k++) {
        h.data[k] ^= crypto1_byte(&rc, 0, false);
        CHECK((h.parity >> k & 1) == (odd_parity8(h.data[k]) ^ crypto1_peek(&rc)), "parity of byte %u", (unsigned)k);
    }
    CHECK(iso_crc_ok(h.data, 18), "CRC");
    memcpy(out, h.data, 16);
    return DATA;
}

static got_t get(uint32_t block, uint8_t out[16])
{
    return ask((const uint8_t[]){0x30, (uint8_t)block}, 2, out);
}

/* WRITE: the answer to the command, and *second to the data */
static int put_to(uint32_t block, const uint8_t data[16], uint16_t spoil, int *second)
{
    int v = four(command((const uint8_t[]){0xA0, (uint8_t)block}, 2));

    *second = v == 0xA ? four(transmit(data, 16, spoil)) : -1;
    return v;
}

static bool put(uint32_t block, const uint8_t data[16])
{
    int second;

    return put_to(block, data, 0, &second) == 0xA && second == 0xA;
}

/* the reference card after such a WRITE */
static void now_has(uint32_t block, const uint8_t data[16], uint32_t mask)
{
    for (uint32_t i = 0; i < 16; i++) {
        if (mask >> i & 1)
            card_put(&card, 16 * block + i, &data[i], 1);
    }
    if (block == trailer_of(block))
        mfc_keys_from_trailer(&card, sector_of(block));
}

#define DEC 0xC0
#define INC 0xC1
#define RES 0xC2

/* DEC, INC or RES: the answer to the command, and *second to the operand, -1: silence, as it has to be */
static int count(uint8_t op, uint32_t block, int32_t by, uint16_t spoil, int *second)
{
    uint32_t u = (uint32_t)by;
    int v = four(command((const uint8_t[]){op, (uint8_t)block}, 2));

    *second = -3;
    if (v == 0xA) {
        heard_t h = transmit((const uint8_t[]){(uint8_t)u, (uint8_t)(u >> 8), (uint8_t)(u >> 16), (uint8_t)(u >> 24)}, 4, spoil);
        *second = h.bits ? four(h) : -1;
    }
    return v;
}

static bool counted(uint8_t op, uint32_t block, int32_t by)
{
    int second;

    return count(op, block, by, 0, &second) == 0xA && second == -1;
}

static int transfer(uint32_t block)
{
    return four(command((const uint8_t[]){0xB0, (uint8_t)block}, 2));
}

static void value_of(int32_t value, uint8_t adr, uint8_t out[16])
{
    uint32_t u = (uint32_t)value;

    for (uint32_t i = 0; i < 12; i++)
        out[i] = (uint8_t)((i / 4 == 1 ? ~u : u) >> i % 4 * 8);
    for (uint32_t i = 12; i < 16; i++)
        out[i] = i % 2 ? (uint8_t)~adr : adr;
}

/* what a card shows of a block that may be read */
static void shown(uint32_t block, uint8_t out[16])
{
    memcpy(out, card.data + 16 * block, 16);
    if (block == trailer_of(block)) {
        memset(out, 0, 6);
        if (!card.readable_b[sector_of(block)])
            memset(out + 10, 0, 6);
    }
}

static bool good_block(uint32_t block)
{
    uint8_t got[16], want[16];

    shown(block, want);
    return get(block, got) == DATA && !memcmp(got, want, 16);
}

/* ---- alone ---- */

static card_mfc_side_t *side;
static card_mfc_said_t said;
static card_t served; /* the side's: a copy of card at the start */
static bool lazy;     /* the main loop does not come round */

static void settle(void)
{
    while (card_mfc_settle(side)) {
    }
}

static heard_t direct(const uint8_t *data, uint32_t n, uint32_t parity)
{
    heard_t h = {{0}, 0, 0};
    card_mfc_answer_t *a = malloc(sizeof *a);
    uint8_t *rx = malloc(CARD_MFC_FRAME);

    (void)parity;
    memcpy(rx, data, n < CARD_MFC_FRAME ? n : CARD_MFC_FRAME);
    for (uint32_t i = any(30); i--;)
        card_mfc_ahead(side);
    said = card_mfc_frame(side, rx, n, a);
    if (!lazy && any(2))
        settle();
    if (said >= CARD_MFC_NAK)
        h = taken(a->data, a->len, a->bits, a->raw);
    free(rx);
    free(a);
    return h;
}

static bool begin_side(void)
{
    air = direct;
    inside = false;
    last_nt = 0;
    served = card;
    if (!card_mfc_begin(side, &served, any(65536)))
        return false;
    card_mfc_selected(side);
    return true;
}

static void again(void)
{
    card_mfc_selected(side);
    inside = false;
}

/* every block of every size by both keys, one session after the other nested */
static void test_all(void)
{
    static const uint8_t lens[] = {4, 7, 10};

    for (uint32_t type = 0; type < MFC_TYPES; type++) {
        make(&card, type, lens[type % 3]);
        card_t before = card;
        CHECK(begin_side(), "begin");
        for (uint32_t slot = 0; slot < 2; slot++) {
            for (uint32_t b = 0; b <= mfc_types[type].last_block; b++) {
                uint32_t s = sector_of(b);
                if (b == 0 || sector_of(b - 1) != s || any(4) == 0)
                    CHECK(login(slot, trailer_of(b) - any(4), card.key[s][slot]) == IN, "%s: login %u, slot %u",
                          mfc_types[type].name, (unsigned)b, (unsigned)slot);
                CHECK(good_block(b), "%s: block %u", mfc_types[type].name, (unsigned)b);
            }
            again();
        }
        CHECK(!memcmp(&before, &served, sizeof card), "the card has changed");
    }
}

/* every condition for data block and trailer, both keys, against the data sheet's table */
static void test_access(void)
{
    static const char *const data_read[8] = {"AB", "AB", "AB", "B", "AB", "B", "AB", ""}; /* by C1 C2 C3 */

    for (uint32_t t = 0; t < 8; t++) {
        for (uint32_t d = 0; d < 8; d++) {
            uint8_t cond[4] = {(uint8_t)d, (uint8_t)((d + 1) % 8), (uint8_t)((d + 5) % 8), (uint8_t)t};
            make(&card, MFC_4K, 4);
            for (uint32_t s = 0; s < 40; s++)
                access(&card, s, cond);
            mfc_keys_from_trailers(&card);
            CHECK(begin_side() && card.readable_b[3] == (t < 3), "begin");
            for (uint32_t slot = 0; slot < 2; slot++) {
                static const uint32_t first[] = {12, 176};
                for (uint32_t f = 0; f < 2; f++) {
                    uint32_t s = sector_of(first[f]), end = trailer_of(first[f]);
                    if (slot && t < 3) { /* key B is data: it logs in, nothing can be read, a login goes on */
                        const uint8_t *b_key = card.data + 16 * end + 10;
                        for (uint32_t b = first[f]; b <= end; b++) {
                            uint8_t got[16];
                            again();
                            CHECK(login(1, b, b_key) == IN && get(b, got) == REFUSED, "a readable key B, block %u", (unsigned)b);
                        }
                        again();
                        CHECK(login(1, end, b_key) == IN && login(0, end, card.key[s][0]) == IN && good_block(end), "out of it");
                        again();
                        CHECK(login(1, end, card.key[s][0]) == NOT_IN && said == CARD_MFC_WRONG, "a wrong one");
                        continue;
                    }
                    for (uint32_t b = first[f]; b <= end; b++) {
                        uint8_t got[16], want[16];
                        bool may = b == end || strchr(data_read[cond[group_of(b)]], slot ? 'B' : 'A') != NULL;
                        again();
                        CHECK(login(slot, b, card.key[s][slot]) == IN, "login");
                        shown(b, want);
                        got_t g = get(b, got);
                        CHECK(g == (may ? DATA : REFUSED) && (!may || !memcmp(got, want, 16)), "condition %u, block %u, key %c: %d",
                              cond[group_of(b)], (unsigned)b, slot ? 'B' : 'A', g);
                    }
                }
            }
        }
    }
}

/* the same for writing: which part, by whom; then the card as a whole, a READ and a login with what is new */
static void test_write_access(void)
{
    static const char *const data_write[8] = {"AB", "", "", "B", "B", "", "B", ""}; /* by C1 C2 C3 */
    static const char *const data_read[8] = {"AB", "AB", "AB", "B", "AB", "B", "AB", ""};
    static const char *const key_write[8] = {"A", "A", "", "B", "B", "", "", ""}; /* key A and key B alike */
    static const char *const bits_write[8] = {"", "A", "", "B", "", "B", "", ""};
    static card_t first;

    make(&first, MFC_4K, 7);
    for (uint32_t t = 0; t < 8; t++) {
        for (uint32_t d = 0; d < 8; d++) {
            uint8_t cond[4] = {(uint8_t)d, (uint8_t)((d + 3) % 8), (uint8_t)((d + 6) % 8), (uint8_t)t};
            for (uint32_t s = 0; s < 40; s++)
                access(&first, s, cond);
            mfc_keys_from_trailers(&first);
            for (uint32_t n = 0; n < 2 * (4 + 16 + 4); n++) {
                uint32_t slot = n & 1, i = n / 2, b = i < 4 ? 4 + i : i < 20 ? 224 + i - 4 : i - 20;
                char who = slot ? 'B' : 'A';
                uint32_t s = sector_of(b), end = trailer_of(b), mask = 0;
                uint8_t data[16], got[16], want[16], key[6];
                int second;
                card = first;
                for (uint32_t k = 0; k < 16; k++)
                    data[k] = (uint8_t)any(256);
                if (b == end) {
                    static card_t bits;
                    uint8_t c2[4] = {(uint8_t)any(8), (uint8_t)any(8), (uint8_t)any(8), (uint8_t)any(8)};
                    bits = card;
                    access(&bits, s, c2);
                    memcpy(data + 6, bits.data + 16 * b + 6, 3);
                    mask = (strchr(key_write[t], who) ? 0xFC3Fu : 0) | (strchr(bits_write[t], who) ? 0x03C0u : 0);
                } else if (b && strchr(data_write[cond[group_of(b)]], who)) {
                    mask = 0xFFFF;
                }
                if (slot && t < 3) /* key B is data */
                    mask = 0;
                CHECK(begin_side(), "begin");
                memcpy(key, slot && t < 3 ? card.data + 16 * end + 10 : card.key[s][slot], 6);
                CHECK(login(slot, end, key) == IN, "login");
                int v = put_to(b, data, 0, &second);
                CHECK(v == (mask ? 0xA : 4) && (!mask || second == 0xA), "trailer %u, block %u is %u, key %c: %X, %X", (unsigned)t,
                      (unsigned)b, cond[group_of(b)], who, (unsigned)v, (unsigned)second);
                if (!mask) {
                    settle();
                    CHECK(!memcmp(&served, &card, sizeof card) && said == CARD_MFC_NAK && get(b, got) == SILENCE, "refused, but");
                    continue;
                }
                CHECK(said == CARD_MFC_WRITE && side->changed == 1, "said %d", said);
                now_has(b, data, mask);
                shown(b, want);
                if (b != end) { /* the session goes on by the old bits */
                    got_t g = get(b, got);
                    bool may = strchr(data_read[cond[group_of(b)]], who) != NULL;
                    CHECK(g == (may ? DATA : REFUSED) && (!may || !memcmp(got, want, 16)), "read back %u", (unsigned)b);
                } else if (card.found[s] & 1) { /* a login inside it with the new key */
                    CHECK(login(0, b, card.key[s][0]) == IN && get(b, got) == DATA && !memcmp(got, want, 16), "the new trailer");
                }
                settle();
                CHECK(!memcmp(&served, &card, sizeof card), "the card, trailer %u, block %u, key %c", (unsigned)t, (unsigned)b, who);
            }
        }
    }
}

static void test_write(void)
{
    uint8_t data[16], got[16], was[16];
    int second;

    for (uint32_t i = 0; i < 16; i++)
        data[i] = (uint8_t)(0x30 + i);
    make(&card, MFC_1K, 4);
    CHECK(begin_side(), "begin");

    /* one session: the key stream goes on through all of it */
    for (uint32_t round = 0; round < 300; round++) {
        uint32_t s = 1 + any(15), b = 4 * s + any(3), next = 1 + any(15);
        again();
        CHECK(login(1, b, card.key[s][1]) == IN && good_block(b), "READ first");
        for (uint32_t n = any(4); n--;) {
            for (uint32_t i = 0; i < 16; i++)
                data[i] = (uint8_t)any(256);
            CHECK(put(b, data), "WRITE");
            now_has(b, data, 0xFFFF);
            CHECK(good_block(b) && good_block(4 * s + any(4)), "READ after it");
        }
        CHECK(login(1, 4 * next, card.key[next][1]) == IN && good_block(4 * next) && put(4 * next, data), "a nested login after a WRITE");
        now_has(4 * next, data, 0xFFFF);
        CHECK(login(0, b, card.key[s][0]) == IN && good_block(b), "the same right after a WRITE");
        settle();
        CHECK(!memcmp(&served, &card, sizeof card), "the card");
    }

    /* what it holds already */
    make(&card, MFC_1K, 4);
    CHECK(begin_side() && login(1, 4, card.key[1][1]) == IN, "login");
    CHECK(put(4, card.data + 64) && said == CARD_MFC_SAME && !side->changed && !card_mfc_settle(side), "the same content");
    CHECK(put(4, data) && said == CARD_MFC_WRITE && put(4, data) && said == CARD_MFC_SAME && side->changed == 1, "twice the same");
    now_has(4, data, 0xFFFF);
    data[0]++;
    CHECK(put(4, data) && side->changed == 1 && put(5, data) && side->changed == 2, "different blocks count");
    now_has(4, data, 0xFFFF);
    now_has(5, data, 0xFFFF);
    memcpy(was, card.data + 16 * 7, 16);
    CHECK(put(7, was) && said == CARD_MFC_SAME, "the same trailer");

    /* a wrong CRC, a wrong length, another frame */
    data[1]++;
    CHECK(put_to(4, data, 0x0100, &second) == 0xA && second == 5 && said == CARD_MFC_NAK, "a wrong CRC");
    CHECK(get(4, got) == SILENCE, "closed after it");
    for (uint32_t n = 0; n < 34; n++) {
        if (n == 16)
            continue;
        uint8_t f[34] = {0};
        memcpy(f, data, 16);
        again();
        CHECK(login(1, 4, card.key[1][1]) == IN && four(command((const uint8_t[]){0xA0, 4}, 2)) == 0xA, "WRITE");
        CHECK(!transmit(f, n, 0).bits && said == CARD_MFC_SILENT && get(4, got) == SILENCE, "data of %u bytes", (unsigned)n);
    }
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "something was stored");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && four(command((const uint8_t[]){0xA0, 4}, 2)) == 0xA, "WRITE");
    again(); /* selected anew instead of the data */
    CHECK(login(1, 4, card.key[1][1]) == IN && good_block(4) && put(4, data), "a new selection between command and data");
    now_has(4, data, 0xFFFF);

    /* where nothing may be written */
    static const uint8_t not_there[] = {0, 8, 64, 200};
    for (uint32_t i = 0; i < sizeof not_there; i++) {
        again();
        uint32_t s = i ? 1 : 0;
        CHECK(login(1, 4 * s, card.key[s][1]) == IN && put_to(not_there[i], data, 0, &second) == 4 && get(4 * s, got) == SILENCE,
              "WRITE to %u", not_there[i]);
    }

    /* unknown blocks, unknown keys in a trailer, access bits unknown or in contradiction */
    make(&card, MFC_1K, 4);
    for (uint32_t i = 0; i < 16; i++)
        forget(&card, 16 * 4 + i);
    for (uint32_t i = 0; i < 6; i++)
        forget(&card, 16 * 11 + i);
    static const uint8_t bits_b[4] = {4, 4, 4, 5}; /* key B changes the access bits only */
    access(&card, 2, bits_b);
    forget(&card, 16 * 15 + 7);
    card.data[16 * 19 + 6] ^= 1;
    CHECK(begin_side(), "begin");
    CHECK(login(1, 4, card.key[1][1]) == IN && get(4, got) == REFUSED, "unknown");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && put(4, data) && get(4, got) == DATA && !memcmp(got, data, 16), "known by a WRITE");
    now_has(4, data, 0xFFFF);
    memcpy(was, card.data + 16 * 11, 16);
    was[9] ^= 0x55;
    CHECK(login(1, 11, card.key[2][1]) == IN && put(11, was), "the byte behind the access bits");
    card_put(&card, 16 * 11, card.key[2][0], 6); /* key A was known by its login only: now in its place too */
    now_has(11, was, 0x03C0);
    CHECK(login(0, 11, card.key[2][0]) == IN && good_block(8), "key A is not forgotten");
    again();
    CHECK(login(1, 12, card.key[3][1]) == IN && put_to(12, data, 0, &second) == 4, "access bits not known");
    again();
    CHECK(login(1, 16, card.key[4][1]) == IN && put_to(19, data, 0, &second) == 4, "access bits that contradict themselves");
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "the card");

    /* such access bits written: the sector is closed */
    again();
    memcpy(was, card.data + 16 * 23, 16);
    memcpy(was, "newkey", 6);
    was[7] ^= 0x10;
    CHECK(login(1, 20, card.key[5][1]) == IN && put(23, was) && good_block(20), "written, and this session goes on");
    now_has(23, was, 0xFFFF);
    CHECK(login(0, 20, (const uint8_t *)"newkey") == IN && get(20, got) == REFUSED, "closed");
    again();
    CHECK(login(1, 20, was + 10) == IN && put_to(20, data, 0, &second) == 4, "closed for writing");

    /* the main loop does not come: the interrupt sees everything new, whatever the card itself holds meanwhile */
    make(&card, MFC_1K, 4);
    CHECK(begin_side(), "begin");
    lazy = true;
    for (uint32_t i = 0; i < CARD_MFC_PUTS; i++) {
        uint32_t s = 1 + i / 2, b = 4 * s + (i & 1 ? 3 : 0);
        CHECK(login(1, b, card.key[s][1]) == IN, "login");
        if (i & 1) {
            memcpy(was, card.data + 16 * b, 16);
            memset(was, 0x40 + (int)i, 6);
            memset(was + 10, 0x50 + (int)i, 6);
        } else {
            memset(was, 0x60 + (int)i, 16);
        }
        CHECK(put(b, was), "write %u", (unsigned)i);
        now_has(b, was, 0xFFFF);
        memset(served.data + 16 * b, 0xEE, 16); /* as if the main loop were in the middle of it */
        if (i & 1)
            memset(served.key[s], 0xEE, 12);
    }
    for (uint32_t s = 1; s <= CARD_MFC_PUTS / 2; s++) {
        CHECK(login(0, 4 * s, card.key[s][0]) == IN && good_block(4 * s) && good_block(4 * s + 3), "sector %u from what waits", (unsigned)s);
        CHECK(login(1, 4 * s, card.key[s][1]) == IN && good_block(4 * s), "by its new key B");
    }
    CHECK(put(4 * (CARD_MFC_PUTS / 2), card.data + 64 * (CARD_MFC_PUTS / 2)) && said == CARD_MFC_SAME, "what waits is what it holds");
    CHECK(put_to(4 * (CARD_MFC_PUTS / 2) + 1, data, 0, &second) == 0xA && second == 4 && side->changed == CARD_MFC_PUTS, "one too many: %X",
          (unsigned)second);
    CHECK(card_mfc_settle(side), "one goes into the card");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && put(4, data) && put_to(5, was, 0, &second) == 0xA && second == 4, "room for one");
    now_has(4, data, 0xFFFF);
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN, "login");
    for (uint32_t i = 0; i < 100; i++) { /* the same block takes no more room */
        data[i % 16]++;
        CHECK(put(4, data) && said == CARD_MFC_WRITE, "again %u", (unsigned)i);
        now_has(4, data, 0xFFFF);
        CHECK(good_block(4), "read back");
    }
    lazy = false;
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "the card");
}

/* value blocks: who may, the whole card compared; in one session with everything else; what is refused */
static void test_value(void)
{
    static const char *const inc[8] = {"AB", "", "", "", "", "", "B", ""}; /* by C1 C2 C3 */
    static const char *const dec[8] = {"AB", "AB", "", "", "", "", "AB", ""}; /* DEC, TRANSFER, RESTORE */
    static card_t first;
    uint8_t v[16], got[16];
    int second;

    make(&first, MFC_4K, 7);
    for (uint32_t b = 0; b < 256; b++) {
        value_of((int32_t)(b * 1000), (uint8_t)(b ^ 0x5A), v);
        if (b != trailer_of(b))
            card_put(&first, 16 * b, v, 16);
    }
    for (uint32_t t = 0; t < 8; t++) {
        for (uint32_t d = 0; d < 8; d++) {
            uint8_t cond[4] = {(uint8_t)d, (uint8_t)((d + 3) % 8), (uint8_t)((d + 6) % 8), (uint8_t)t};
            for (uint32_t s = 0; s < 40; s++)
                access(&first, s, cond);
            mfc_keys_from_trailers(&first);
            for (uint32_t n = 0; n < 2 * 3 * (4 + 16 + 4); n++) {
                static const uint8_t ops[] = {INC, DEC, RES};
                uint8_t op = ops[n / 2 % 3];
                uint32_t slot = n & 1, i = n / 6, b = i < 4 ? 4 + i : i < 20 ? 224 + i - 4 : i - 20, s = sector_of(b), end = trailer_of(b);
                char who = slot ? 'B' : 'A';
                bool open = b && b != end && !(slot && t < 3);
                bool may = open && strchr((op == INC ? inc : dec)[cond[group_of(b)]], who);
                bool to = open && strchr(dec[cond[group_of(b)]], who);
                card = first;
                CHECK(begin_side(), "begin");
                CHECK(login(slot, end, slot && t < 3 ? card.data + 16 * end + 10 : card.key[s][slot]) == IN, "login");
                int a = count(op, b, 7, 0, &second);
                CHECK(a == (may ? 0xA : 4) && (!may || (second == -1 && said == CARD_MFC_VALUE)), "%02X, trailer %u, block %u is %u, key %c: %X, %d",
                      op, (unsigned)t, (unsigned)b, cond[group_of(b)], who, (unsigned)a, second);
                settle();
                CHECK(!memcmp(&served, &card, sizeof card), "changed before the TRANSFER");
                if (!may) {
                    CHECK(get(b, got) == SILENCE, "closed");
                    continue;
                }
                CHECK(to && transfer(b) == 0xA && said == (op == RES ? CARD_MFC_SAME : CARD_MFC_WRITE), "TRANSFER");
                value_of((int32_t)(b * 1000) + (op == INC ? 7 : op == DEC ? -7 : 0), (uint8_t)(b ^ 0x5A), v);
                now_has(b, v, 0xFFFF);
                CHECK(good_block(b), "read back");
                /* into every other block of the card: only where it may be */
                uint32_t other = any(3) ? (b & ~3u) + any(4) : any(256);
                bool there = other && other != trailer_of(other) && sector_of(other) == s && strchr(dec[cond[group_of(other)]], who);
                int x = transfer(other);
                CHECK(x == (there ? 0xA : 0), "TRANSFER to %u: %X", (unsigned)other, (unsigned)x);
                if (there)
                    now_has(other, v, 0xFFFF);
                settle();
                CHECK(!memcmp(&served, &card, sizeof card), "the card, %02X, trailer %u, block %u", op, (unsigned)t, (unsigned)b);
            }
        }
    }

    /* any order in one session: the key stream goes on in the middle of a byte or not */
    static const uint8_t purse[4] = {0, 6, 0, 3};
    for (uint32_t round = 0; round < 400; round++) {
        make(&card, MFC_1K, 4);
        for (uint32_t s = 0; s < 16; s++)
            access(&card, s, purse);
        mfc_keys_from_trailers(&card);
        CHECK(begin_side(), "begin");
        uint32_t s = 1 + any(15);
        bool loaded = false;
        int32_t held = 0;
        uint8_t held_adr = 0;
        CHECK(login(1, 4 * s, card.key[s][1]) == IN, "login");
        for (uint32_t n = 0; n < 60; n++) {
            uint32_t b = 4 * s + any(3), k = any(10);
            const uint8_t *now = card.data + 16 * b;
            int32_t is = (int32_t)(now[0] | now[1] << 8 | now[2] << 16 | (uint32_t)now[3] << 24), by = (int32_t)any(2000) - 1000;
            value_of(is, now[12], v);
            if (k < 2) {
                CHECK(good_block(b) && good_block(4 * s + 3), "round %u, %u: READ", (unsigned)round, (unsigned)n);
            } else if (k == 2 || memcmp(v, now, 16) != 0) {
                value_of((int32_t)(any(65536) << 12) - (1 << 27), (uint8_t)any(256), v);
                CHECK(put(b, v), "round %u, %u: WRITE", (unsigned)round, (unsigned)n);
                now_has(b, v, 0xFFFF);
            } else if (k == 3 && n % 4 == 0) {
                s = 1 + any(15);
                loaded = false;
                CHECK(login(1, 4 * s, card.key[s][1]) == IN, "round %u, %u: login", (unsigned)round, (unsigned)n);
            } else if (k < 8) {
                uint8_t op = (uint8_t)(DEC + any(3));
                CHECK(counted(op, b, by), "round %u, %u: %02X", (unsigned)round, (unsigned)n, op);
                held = is + (op == INC ? by : op == DEC ? -by : 0);
                held_adr = now[12];
                loaded = true;
            } else if (loaded) {
                CHECK(transfer(b) == 0xA, "round %u, %u: TRANSFER", (unsigned)round, (unsigned)n);
                value_of(held, held_adr, v);
                now_has(b, v, 0xFFFF);
            }
        }
        CHECK(!loaded || (put_to(4 * s + 3, v, 0, &second) == 0xA && second == 0xA), "a trailer after it");
        if (loaded)
            now_has(4 * s + 3, v, 0xFC3F | 0x03C0);
        settle();
        CHECK(!memcmp(&served, &card, sizeof card), "round %u: the card", (unsigned)round);
    }

    /* the format: a bit wrong anywhere, a byte not known */
    make(&card, MFC_1K, 4);
    access(&card, 1, purse);
    mfc_keys_from_trailers(&card);
    value_of(-5, 0x33, v);
    CHECK(!memcmp(v, "\xFB\xFF\xFF\xFF\x04\0\0\0\xFB\xFF\xFF\xFF\x33\xCC\x33\xCC", 16), "minus 5");
    card_put(&card, 64, v, 16);
    value_of(1234567, 17, v);
    CHECK(!memcmp(v, "\x87\xD6\x12\x00\x78\x29\xED\xFF\x87\xD6\x12\x00\x11\xEE\x11\xEE", 16), "the data sheet's example");
    CHECK(begin_side() && login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 3) && transfer(6) == 0xA && counted(INC, 6, 9) && transfer(6) == 0xA, "count");
    value_of(1, 0x33, v);
    now_has(6, v, 0xFFFF);
    CHECK(good_block(6) && good_block(4), "through 0");
    for (uint32_t i = 0; i < 128; i++) {
        settle();
        served.data[64 + i / 8] ^= 1u << i % 8;
        again();
        CHECK(login(1, 4, card.key[1][1]) == IN && count((uint8_t)(DEC + i % 3), 4, 1, 0, &second) == 4 && get(4, got) == SILENCE, "bit %u", (unsigned)i);
        served.data[64 + i / 8] ^= 1u << i % 8;
    }
    for (uint32_t i = 0; i < 16; i++) {
        forget(&served, 64 + i);
        again();
        CHECK(login(1, 4, card.key[1][1]) == IN && count(DEC, 4, 1, 0, &second) == 4, "byte %u not known", (unsigned)i);
        served.known[8 + i / 8] |= (uint8_t)(1u << i % 8);
    }

    /* the ends of 32 bits */
    static const struct { int32_t is, by; uint8_t op; bool ok; } ends[] = {
        {INT32_MAX, 1, INC, false}, {INT32_MAX - 1, 1, INC, true}, {INT32_MIN, 1, DEC, false}, {INT32_MIN + 1, 1, DEC, true},
        {INT32_MAX, 0, INC, true}, {0, INT32_MAX, INC, true}, {1, INT32_MAX, INC, false}, {-1, INT32_MAX, DEC, true}, {-2, INT32_MAX, DEC, false},
        {0, INT32_MIN, DEC, false}, {-1, INT32_MIN, DEC, true}, {0, INT32_MIN, INC, true}, {-1, INT32_MIN, INC, false},
        {INT32_MAX, INT32_MAX, RES, true}, {INT32_MIN, INT32_MIN, RES, true}, {INT32_MAX, -1, INC, true}, {INT32_MIN, -1, INC, false}};
    for (uint32_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        value_of(ends[i].is, 1, v);
        card_put(&card, 64, v, 16);
        CHECK(begin_side() && login(1, 4, card.key[1][1]) == IN, "login");
        int a = count(ends[i].op, 4, ends[i].by, 0, &second);
        CHECK(a == 0xA && second == (ends[i].ok ? -1 : 4), "end %u: %d", (unsigned)i, second);
        if (ends[i].ok) {
            int64_t want = ends[i].op == RES ? ends[i].is : ends[i].op == INC ? (int64_t)ends[i].is + ends[i].by : (int64_t)ends[i].is - ends[i].by;
            value_of((int32_t)want, 1, v);
            CHECK(transfer(4) == 0xA && get(4, got) == DATA && !memcmp(got, v, 16), "end %u", (unsigned)i);
        } else {
            CHECK(get(4, got) == SILENCE, "closed");
        }
    }

    /* the transfer buffer: not without a command, not over a login, a selection, a refusal */
    value_of(50, 1, v);
    card_put(&card, 64, v, 16);
    CHECK(begin_side() && login(1, 4, card.key[1][1]) == IN && transfer(4) == 4 && get(4, got) == SILENCE, "nothing to TRANSFER");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 1) && login(1, 4, card.key[1][1]) == IN && transfer(4) == 4, "over a login");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 1), "count");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && transfer(4) == 4, "over a selection");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 1) && four(command((const uint8_t[]){0x30, 9}, 2)) == 0, "a refusal with it loaded");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && transfer(4) == 4, "over a refusal");
    /* its NAKs: 1 and 0 with something in it, 5 and 4 without */
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && count(DEC, 4, 1, 0x0100, &second) == 0xA && second == 5 && get(4, got) == SILENCE, "a wrong CRC");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 1) && count(INC, 4, 1, 1, &second) == 0xA && second == 1, "the same, loaded");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN && counted(DEC, 4, 1) && put_to(4, v, 1, &second) == 0xA && second == 1, "a WRITE, loaded");
    for (uint32_t n = 0; n < 34; n++) { /* operands of another length */
        uint8_t f[34] = {1};
        if (n == 4)
            continue;
        again();
        CHECK(login(1, 4, card.key[1][1]) == IN && four(command((const uint8_t[]){DEC, 4}, 2)) == 0xA, "DEC");
        CHECK(!transmit(f, n, 0).bits && said == CARD_MFC_SILENT && get(4, got) == SILENCE, "an operand of %u bytes", (unsigned)n);
    }
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "the card");

    /* the main loop does not come: no room for a TRANSFER, and what waits is what is counted from */
    lazy = true;
    CHECK(login(1, 4, card.key[1][1]) != IN, "closed");
    again();
    CHECK(login(1, 4, card.key[1][1]) == IN, "login");
    for (uint32_t i = 1; i <= 100; i++)
        CHECK(counted(DEC, 4, 1) && transfer(4) == 0xA, "count %u", (unsigned)i);
    value_of(-50, 1, v);
    CHECK(get(4, got) == DATA && !memcmp(got, v, 16) && memcmp(served.data + 64, v, 16) != 0, "100 times");
    card_put(&card, 64, v, 16);
    lazy = false;
    settle();
    CHECK(!memcmp(&served, &card, sizeof card), "the card");
}

static void test_refusals(void)
{
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 6};
    uint8_t got[16];

    make(&card, MFC_1K, 4);
    CHECK(begin_side(), "begin");

    /* not in clear, nor another sector */
    CHECK(get(4, got) == SILENCE && login(0, 4, card.key[1][0]) == NO_NUMBER, "READ without a login ends the selection");
    again();
    CHECK(login(0, 4, card.key[1][0]) == IN && good_block(5) && get(8, got) == REFUSED, "a block of the next sector");
    inside = false;
    CHECK(login(0, 4, card.key[1][0]) == NO_NUMBER, "closed after a refusal");
    again();
    CHECK(login(0, 4, card.key[1][0]) == IN && get(200, got) == REFUSED, "a block it does not have");

    /* wrong and unknown keys */
    again();
    CHECK(login(0, 4, other) == NOT_IN && said == CARD_MFC_WRONG, "a wrong key");
    CHECK(login(0, 4, card.key[1][0]) == NO_NUMBER, "closed after it");
    again();
    CHECK(login(1, 4, card.key[1][0]) == NOT_IN, "key A as key B");
    card.found[2] = 1;
    CHECK(begin_side(), "begin");
    CHECK(login(1, 8, card.key[2][1]) == NOT_IN && said == CARD_MFC_WRONG, "a key that is not known to work");
    static const uint8_t none[6];
    again();
    CHECK(login(1, 8, none) == NOT_IN, "nor by the 00 used in its place");
    again();
    CHECK(login(0, 8, card.key[2][0]) == IN && login(1, 8, card.key[2][1]) == NOT_IN, "the same inside a session");
    again();
    CHECK(login(0, 8, card.key[2][0]) == IN && login(0, 12, other) == NOT_IN, "a wrong key inside a session");
    again();
    CHECK(login(0, 64, card.key[1][0]) == NO_NUMBER, "a sector it does not have");
    again();
    CHECK(login(0, 8, card.key[2][0]) == IN && login(0, 64, card.key[2][0]) == NO_NUMBER, "the same inside a session");

    /* writing, value blocks, others, HLTA */
    static const uint8_t writes[] = {0xB0, 0xC0, 0xC1, 0xC2};
    for (uint32_t i = 0; i < sizeof writes; i++) {
        again();
        CHECK(login(0, 8, card.key[2][0]) == IN && ask((const uint8_t[]){writes[i], 8}, 2, got) == REFUSED && said == CARD_MFC_NAK,
              "%02X", writes[i]);
        CHECK(get(8, got) == SILENCE, "after %02X", writes[i]);
    }
    for (uint32_t code = 0; code < 256; code++) {
        if (code == 0x30 || code == 0x60 || code == 0x61 || code == 0xA0 || memchr(writes, (int)code, sizeof writes))
            continue;
        again();
        CHECK(login(0, 8, card.key[2][0]) == IN && ask((const uint8_t[]){(uint8_t)code, 0}, 2, got) == SILENCE &&
                  said == (code == 0x50 ? CARD_MFC_HALT : CARD_MFC_SILENT),
              "%02X inside", (unsigned)code);
        CHECK(get(8, got) == SILENCE, "after %02X", (unsigned)code);
        again();
        CHECK(ask((const uint8_t[]){(uint8_t)code, 0}, 2, got) == SILENCE && said == (code == 0x50 ? CARD_MFC_HALT : CARD_MFC_SILENT),
              "%02X in clear", (unsigned)code);
    }
    again(); /* one bit wrong */
    CHECK(login(0, 8, card.key[2][0]) == IN, "login");
    crypto1_bit(&rc, 0, false);
    CHECK(get(8, got) == SILENCE && said == CARD_MFC_SILENT, "out of step");

    /* unknown bytes, access bits that contradict themselves or are not known */
    make(&card, MFC_1K, 7);
    forget(&card, 16 * 5 + 15);
    forget(&card, 16 * 7);          /* key A's place */
    forget(&card, 16 * 7 + 12);     /* key B's */
    forget(&card, 16 * 11 + 9);     /* the byte behind the access bits */
    card.data[16 * 15 + 7] ^= 0x10;
    forget(&card, 16 * 19 + 7);
    CHECK(begin_side(), "begin");
    static const struct { uint8_t block; bool may; } v[] = {{4, 1}, {5, 0}, {6, 1}, {7, 1}, {8, 0}, {11, 0}, {12, 0}, {15, 0}, {16, 0}, {19, 0}, {20, 1}};
    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        again();
        CHECK(login(0, v[i].block, card.key[v[i].block / 4][0]) == IN, "login %u", v[i].block);
        if (v[i].may)
            CHECK(good_block(v[i].block), "block %u", v[i].block);
        else
            CHECK(get(v[i].block, got) == REFUSED, "block %u", v[i].block);
    }

    /* a readable key B: from the trailer, else from the keys; alone it serves nothing */
    static const uint8_t open[4] = {0, 0, 0, 1};
    make(&card, MFC_1K, 4);
    access(&card, 3, open);
    mfc_keys_from_trailers(&card);
    CHECK(begin_side() && login(1, 12, card.data + 16 * 15 + 10) == IN && get(12, got) == REFUSED, "from the trailer");
    forget(&card, 16 * 15 + 12);
    CHECK(begin_side() && login(1, 12, card.data + 16 * 15 + 10) == NOT_IN, "not known");
    memcpy(card.key[3][1], card.data + 16 * 15 + 10, 6);
    card.found[3] |= 2;
    CHECK(begin_side() && login(1, 12, card.key[3][1]) == IN && get(12, got) == REFUSED, "from the keys");
    memset(card.found, 0, sizeof card.found);
    card.found[3] = 2;
    CHECK(!card_mfc_any(&card), "a readable key B alone");

    /* nothing to serve */
    memset(card.found, 0, sizeof card.found);
    CHECK(!card_mfc_any(&card) && !begin_side(), "no key known");
    make(&card, MFC_MINI, 4);
    memset(card.found, 0, 5);
    card.found[5] = 3;
    CHECK(!card_mfc_any(&card), "a key beyond the last sector");
    card.kind = CARD_ULTRALIGHT;
    CHECK(!card_mfc_any(&card), "no Classic");
}

/* any card, any frame; the card and the side on the heap at their exact size for the address sanitizer */
static void test_hostile(void)
{
    card_t *c = malloc(sizeof *c), *before = malloc(sizeof *c);
    card_mfc_answer_t *a = malloc(sizeof *a);

    uint32_t written = 0, values = 0;

    air = direct;
    lazy = true;
    for (uint32_t round = 0; round < 1500; round++) {
        for (uint32_t i = 0; i < sizeof *c; i++)
            ((uint8_t *)c)[i] = (uint8_t)any(256);
        c->kind = CARD_CLASSIC;
        if (round % 5) {
            c->type = (uint8_t)any(MFC_TYPES);
            c->id.uid_len = 7;
        }
        for (uint32_t s = 0; round % 2 && s < CARD_SECTORS; s++) { /* else nearly all are closed */
            uint8_t cond[4] = {(uint8_t)any(8), (uint8_t)any(8), (uint8_t)any(8), (uint8_t)any(8)};
            access(c, s, cond);
            memset(c->known + 2 * trailer_of(s < 32 ? 4 * s : 128 + 16 * (s - 32)), 0xFF, 2);
            c->readable_b[s] = 0;
        }
        if (!card_mfc_begin(side, c, any(65536)))
            continue;
        *before = *c;
        card_mfc_selected(side);
        inside = false;
        card = *c;
        for (uint32_t k = 0; k < 30; k++) {
            uint32_t b = any(2) ? any(256) : any(side->last + 1u), n = any(65);
            if (any(3)) { /* a right login, then a READ of anything */
                uint8_t got[16];
                uint32_t slot = any(2);
                if (login(slot, b, c->key[sector_of(b)][slot]) == IN) {
                    int second;
                    got_t g = any(2) ? get(b, got) : SILENCE;
                    if (g != REFUSED && !any(3)) { /* a value written, counted, put anywhere */
                        uint8_t val[16];
                        value_of((int32_t)(any(65536) << 16), (uint8_t)any(256), val);
                        if (put(b, val) && counted((uint8_t)(DEC + any(3)), b, (int32_t)(any(65536) << 16)) && transfer(b ^ any(4)) == 0xA)
                            values++;
                        card.found[sector_of(b)] = card.readable_b[sector_of(b)] = 0;
                        again();
                        continue;
                    }
                    if (g != REFUSED && put_to(b ^ any(4), got, (uint16_t)!any(4), &second) == 0xA && second == 0xA) {
                        written++;
                        card.found[sector_of(b)] = card.readable_b[sector_of(b)] = 0; /* fits(): its keys may be others now */
                    }
                }
            } else {
                uint8_t *rx = malloc(CARD_MFC_FRAME);
                for (uint32_t i = 0; i < CARD_MFC_FRAME; i++)
                    rx[i] = (uint8_t)any(256);
                card_mfc_frame(side, rx, n, a);
                CHECK(a->len <= CARD_MFC_TX && a->bits < 8, "%u bytes", a->len);
                free(rx);
                inside = false;
            }
            if (any(2))
                again();
            for (uint32_t i = any(40); i--;)
                card_mfc_ahead(side);
        }
        CHECK(!memcmp(before, c, sizeof *c), "the card has changed");
        settle();
        for (uint32_t b = 0; b < 256; b++) {
            bool other = memcmp(c->data + 16 * b, before->data + 16 * b, 16) || memcmp(c->known + 2 * b, before->known + 2 * b, 2);
            CHECK(!other || (side->touched[b / 8] >> b % 8 & 1), "block %u has changed", (unsigned)b);
        }
        CHECK(c->kind == before->kind && !memcmp(&c->id, &before->id, sizeof c->id) && !memcmp(&c->chip, &before->chip, sizeof *c - offsetof(card_t, chip)),
              "more than blocks and keys");
    }
    CHECK(written > 100 && values > 20, "%u written, %u counted", (unsigned)written, (unsigned)values);
    lazy = false;
    free(a);
    free(before);
    free(c);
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

static heard_t wait_answer(uint32_t before)
{
    for (uint32_t i = 0; fake_cm_sent_n == before && i < 20; i++)
        fake_cm_run(100);
    if (fake_cm_sent_n == before)
        return (heard_t){{0}, 0, 0};
    while (fake_cm_sending())
        fake_cm_run(50);
    const fake_cm_sent_t *s = &fake_cm_sent[before];
    CHECK(!s->tx_mode, "mode %02X", s->tx_mode);
    return taken(fake_cm_air, s->n, s->bits, s->raw);
}

static heard_t by_chip(const uint8_t *data, uint32_t n, uint32_t parity)
{
    fake_cm_sent_n = 0;
    fake_cm_parity(now_us() + pause_us, data, n, parity);
    fake_cm_run(pause_us);
    return wait_answer(0);
}

static heard_t plainly(const uint8_t *data, uint32_t n, uint32_t bits, bool crc)
{
    fake_cm_sent_n = 0;
    fake_cm_frame(now_us() + pause_us, data, n, (uint8_t)bits, crc);
    fake_cm_run(pause_us);
    return wait_answer(0);
}

static bool chosen(uint8_t wake)
{
    static const uint8_t sel[2] = {0x93, 0x95};

    inside = false;
    if (plainly(&wake, 1, 7, false).bits != 18)
        return false;
    for (uint32_t l = 0; l < (card.id.uid_len == 7 ? 2u : 1u); l++) {
        uint8_t f[7] = {sel[l], 0x20};
        heard_t h = plainly(f, 2, 0, false);
        if (h.bits != 45)
            return false;
        f[1] = 0x70;
        memcpy(f + 2, h.data, 5);
        if (plainly(f, 7, 0, true).bits != 27)
            return false;
    }
    return true;
}

static void begin(void)
{
    air = by_chip;
    last_nt = 0;
    unit();
    *memcard_writable() = card;
    memcard_new();
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && fake_cm_ticking() && sim_sectors(), "answering");
}

static void done(const char *what)
{
    CHECK(!memcmp(memcard(), &card, sizeof card), "%s: the card in memory has changed", what);
    OK("simulate stop");
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "%s: still on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static void test_chip(void)
{
    for (uint32_t way = 0; way < 2; way++) { /* ticks late or not */
        make(&card, way ? MFC_4K : MFC_1K, way ? 7 : 4);
        begin();
        fake_cm_late_each = way ? 37 : 0;
        fake_cm_late_us = 200;
        pause_us = way ? 400 : 150;
        uint32_t reads = 0, logins = 0;
        CHECK(chosen(0x26), "select");
        for (uint32_t slot = 0; slot < 2; slot++) {
            for (uint32_t b = 0; b <= mfc_types[card.type].last_block; b++, reads++) {
                if (b == 0 || sector_of(b - 1) != sector_of(b)) {
                    CHECK(login(slot, b, card.key[sector_of(b)][slot]) == IN, "way %u: login %u", (unsigned)way, (unsigned)b);
                    logins++;
                }
                CHECK(good_block(b), "way %u: block %u", (unsigned)way, (unsigned)b);
            }
        }
        cm_counts_t k = counts();
        CHECK(k.reads == reads && k.logins == logins && !k.wrong && !k.refused && !k.unsent && k.selects == 1 && !fake_cm_lost,
              "way %u: %u reads, %u logins, %u wrong, %u refused, %u unsent, %u lost", (unsigned)way, (unsigned)k.reads,
              (unsigned)k.logins, (unsigned)k.wrong, (unsigned)k.refused, (unsigned)k.unsent, (unsigned)fake_cm_lost);
        CHECK(k.react_us < 60 && k.slow_us < 150 && fake_cm_tick_worst < 150, "%u us, %u us, a tick of %u us", (unsigned)k.react_us,
              (unsigned)k.slow_us, (unsigned)fake_cm_tick_worst);
        printf("  cardmfc: selection %u us, session %u us from seen to Transmit, longest tick %u us (SPI2 alone)\n",
               (unsigned)k.react_us, (unsigned)k.slow_us, (unsigned)fake_cm_tick_worst);

        /* the same content written: nothing has changed */
        CHECK(login(1, 4, card.key[1][1]) == IN && put(4, card.data + 64) && good_block(4) && counts().writes == 1 && !counts().changed,
              "the same content");
        uint32_t edits = memcard_edits(), end = mfc_types[card.type].last_block;
        run(5);
        CHECK(memcard_edits() == edits && sim_busy(), "changed by it");
        CHECK(login(1, end, card.key[sector_of(end)][1]) == IN, "login");

        /* 2 s of silence, REQA in the middle, a refusal, HLTA and WUPA */
        uint8_t got[16];
        run(2000);
        CHECK(good_block(mfc_types[card.type].last_block), "a READ after 2 s");
        CHECK(chosen(0x26) && login(0, 4, card.key[1][0]) == IN && good_block(4), "REQA in a session");
        CHECK(ask((const uint8_t[]){0xC0, 4}, 2, got) == REFUSED && get(4, got) == SILENCE, "a value command");
        CHECK(chosen(0x52) && plainly((const uint8_t[]){0x60, 4}, 2, 0, true).bits == 36 && chosen(0x26), "WUPA instead of {nr}{ar}");
        CHECK(login(0, 4, (const uint8_t[]){9, 9, 9, 9, 9, 9}) == NOT_IN && chosen(0x26), "a wrong key");
        CHECK(login(1, 4, card.key[1][1]) == IN && ask((const uint8_t[]){0x50, 0}, 2, got) == SILENCE, "HLTA in a session");
        CHECK(!chosen(0x26) && chosen(0x52) && login(0, 8, card.key[2][0]) == IN && good_block(9), "halted, woken");
        CHECK(counts().refused == 1 && counts().wrong == 1, "%u refused, %u wrong", (unsigned)counts().refused, (unsigned)counts().wrong);

        /* what the command says */
        say("simulate");
        char want[80];
        snprintf(want, sizeof want, "logins %u\r\nwrong 1\r\nreads %u\r\nrefused 1\r\nwrites 1\r\nchanged 0\r\nsaved -\r\nslow ", (unsigned)counts().logins,
                 (unsigned)counts().reads);
        CHECK(strstr(out, want) != NULL, "%s", out);

        /* a Transmit that hangs */
        fake_cm_stuck = true;
        command((const uint8_t[]){0x30, 9}, 2);
        run(10);
        fake_cm_stuck = false;
        CHECK(counts().unsent == 1 && chosen(0x26) && login(0, 8, card.key[2][0]) == IN && good_block(8), "after an answer that hung");
        done("chip");
    }
    pause_us = 150;

    /* no key known: up to the selection, as before */
    make(&card, MFC_1K, 4);
    memset(card.found, 0, sizeof card.found);
    unit();
    *memcard_writable() = card;
    memcard_new();
    OK("simulate start");
    run(20);
    CHECK(!sim_sectors() && chosen(0x26) && !plainly((const uint8_t[]){0x60, 4}, 2, 0, true).bits, "no key known");
    CHECK(!strstr(say("simulate"), "logins"), "%s", out);
    done("no key");
}

/* the main loop is in the SPI flash meanwhile: a visit in the middle of a save */
static uint32_t visits, visit_at, visit_every;
static bool within;

static void code_of(uint32_t n, uint8_t out[16])
{
    for (uint32_t i = 0; i < 16; i++)
        out[i] = (uint8_t)(n >> i % 4 * 8);
}

/* reads the code, writes the next one, reads it back */
static bool visit(uint32_t block)
{
    uint8_t want[16], next[16];

    code_of(visits, want);
    code_of(visits + 1, next);
    if (!chosen(visits & 1 ? 0x26 : 0x52) || login(1, block, card.key[sector_of(block)][1]) != IN)
        return false;
    bool good = !memcmp(card.data + 16 * block, want, 16) && good_block(block) && put(block, next);
    now_has(block, next, 0xFFFF);
    visits++;
    return good && good_block(block);
}

static void flash_written(uint32_t off, bool erase)
{
    (void)off, (void)erase;
    if (within || !fake_cm_ticking() || ++visit_at % visit_every)
        return;
    within = true;
    CHECK(visit(20), "visit %u during a save", (unsigned)visits);
    within = false;
}

/* the block in a file of cards/: whole, and one of the codes */
static uint32_t code_in_file(const char *name, uint32_t block)
{
    char line[80];
    uint32_t v = 0;
    card_t now = *memcard();

    snprintf(line, sizeof line, "load %s ok", name);
    OK(line);
    const uint8_t *p = memcard()->data + 16 * block;
    for (uint32_t i = 0; i < 4; i++)
        v |= (uint32_t)p[i] << 8 * i;
    uint8_t want[16];
    code_of(v, want);
    CHECK(!memcmp(p, want, 16), "%s: half a block", name);
    *memcard_writable() = now;
    memcard_edited();
    return v;
}

static void test_rolling(void)
{
    static const char *const files[] = {"one", "two"};
    uint8_t first[16];

    for (uint32_t way = 0; way < 2; way++) {
        make(&card, way ? MFC_4K : MFC_1K, way ? 7 : 4);
        visits = 0;
        code_of(0, first);
        now_has(20, first, 0xFFFF);
        begin();
        fake_cm_late_each = way ? 41 : 0;
        fake_cm_late_us = 200;
        pause_us = way ? 400 : 150;
        uint32_t edits = memcard_edits();
        for (uint32_t n = 0; n < 1000; n++) {
            CHECK(visit(20), "visit %u", (unsigned)n);
            if (any(4))
                run(1 + any(30));
        }
        run(2);
        cm_counts_t k = counts();
        CHECK(k.writes == 1000 && k.changed == 1 && k.logins == 1000 && !k.refused && !k.wrong && !k.unsent, "%u writes, %u changed, %u refused",
              (unsigned)k.writes, (unsigned)k.changed, (unsigned)k.refused);
        CHECK(memcard_edits() != edits && memcard_changed() && !memcmp(memcard(), &card, sizeof card), "the card in memory");
        CHECK(strstr(say("simulate"), "writes 1000\r\nchanged 1\r\n") != NULL, "%s", out);
        CHECK(fake_cm_tick_worst < 200, "a tick of %u us", (unsigned)fake_cm_tick_worst);
        printf("  cardmfc: writing: session %u us, longest tick %u us (SPI2 alone)\n", (unsigned)k.slow_us, (unsigned)fake_cm_tick_worst);

        /* saved while a reader writes */
        char line[40];
        uint32_t from = visits;
        snprintf(line, sizeof line, "save %s", files[way]);
        visit_every = way ? 1 : 3;
        visit_at = 0;
        fake_on_write = flash_written;
        OK(line);
        for (uint32_t i = 0; cards_busy() && i < 10000; i++)
            run(1);
        fake_on_write = NULL;
        uint32_t to = visits;
        CHECK(to > from + 10, "only %u visits during the save", (unsigned)(to - from));
        run(5);
        CHECK(memcard_changed() && !counts().refused && !memcmp(memcard(), &card, sizeof card), "written since the copy was made");
        done("rolling code");
        CHECK(sim_changed() == 1, "%u changed", (unsigned)sim_changed());
        snprintf(line, sizeof line, "%s.nfc", files[way]);
        uint32_t v = code_in_file(line, 20);
        CHECK(v == from, "code %u in the file, %u when it was begun", (unsigned)v, (unsigned)from);

        /* stopped before the main loop came round: nothing is lost */
        begin();
        CHECK(visit(20) && visit(20) && memcmp(memcard(), &card, sizeof card), "not in the card yet");
        OK("simulate stop");
        done("stop right after a WRITE");

        /* between command and data */
        begin();
        CHECK(chosen(0x26) && login(1, 20, card.key[5][1]) == IN && four(command((const uint8_t[]){0xA0, 20}, 2)) == 0xA, "WRITE");
        done("stop between command and data");
        run(20);
        begin();
        CHECK(chosen(0x26) && login(1, 20, card.key[5][1]) == IN && four(command((const uint8_t[]){0xA0, 20}, 2)) == 0xA, "WRITE");
        run(2000);
        CHECK(!transmit(first, 15, 0).bits && !counts().writes, "short data after 2 s");
        CHECK(visit(20), "the next visit");
        run(1);
        CHECK(chosen(0x26) && login(1, 20, card.key[5][1]) == IN && four(command((const uint8_t[]){0xA0, 20}, 2)) == 0xA, "WRITE");
        CHECK(chosen(0x26) && visit(20) && counts().writes == 2, "REQA instead of the data");
        run(1);

        /* another card takes the place */
        OK("save three");
        CHECK(chosen(0x26) && login(1, 20, card.key[5][1]) == IN && four(command((const uint8_t[]){0xA0, 20}, 2)) == 0xA, "WRITE");
        OK("load three.nfc ok");
        card_t loaded = *memcard();
        CHECK(!transmit(first, 16, 0).bits && !sim_busy(), "still there");
        run(20);
        CHECK(!memcmp(memcard(), &loaded, sizeof loaded) && !memcard_changed(), "a write went to another card");
        CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    }
    fake_cm_late_each = 0;
    pause_us = 150;
}

/* ---- the copy saved by itself ---- */

static void idle(uint32_t ms) /* in rounds of 10 ms */
{
    for (uint32_t i = 0; i < ms; i += 10) {
        fake_cm_run(10000);
        app_step(fake_now, true);
        cmd_step();
    }
}

/* a block of a file, past the app; false: no such file or not whole */
static bool block_of_file(const char *name, uint32_t block, uint8_t out[16])
{
    static char text[1 << 15];
    static FIL f;
    char path[64], *at;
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
    snprintf(path, sizeof path, "Block %u: ", (unsigned)block);
    at = strstr(text, path);
    if (!at)
        return false;
    at += strlen(path);
    for (uint32_t i = 0; i < 16; i++, at += 3) {
        unsigned b;
        if (sscanf(at, "%2x", &b) != 1)
            return false;
        out[i] = (uint8_t)b;
    }
    return true;
}

/* the code in block 20 of it; ~0: none */
static uint32_t code_of_file(const char *name)
{
    uint8_t b[16], code[16];

    if (!block_of_file(name, 20, b))
        return ~0u;
    uint32_t v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    code_of(v, code);
    return !memcmp(b, code, 16) ? v : ~0u;
}

static uint32_t free_kb(void)
{
    uint32_t kb = 0;

    app_drive(&kb);
    return kb;
}

/* the card saved as orig.nfc, SIMULATE from it */
static void begin_saved(uint32_t type, uint32_t uid_len)
{
    uint8_t first[16];

    make(&card, type, uid_len);
    visits = 0;
    code_of(0, first);
    now_has(20, first, 0xFFFF);
    air = by_chip;
    last_nt = 0;
    unit();
    fake_usb = false;
    memcard_set(&card);
    OK("save orig");
    OK("simulate start");
    run(20);
    CHECK(sim_card_mode() && sim_sectors(), "answering");
}

static bool saved_as(const char *file, uint32_t code)
{
    return sim_saved() && !strcmp(TX(sim_saved()), file) && cards_file() && !strcmp(TX(cards_file()), file) && !memcard_changed() &&
           !sim_not_saved() && code_of_file(file) == code;
}

static uint8_t pc_sector[DRIVE_SECTOR_SIZE];

static uint32_t tries_in(uint32_t ms)
{
    uint32_t n = 0;

    for (uint32_t i = 0; i < ms; i += 10) {
        bool was = cards_copying();
        idle(10);
        n += cards_copying() && !was;
    }
    return n;
}

static void test_saving(void)
{
    /* a thousand visits, some while the copy of the last one is being written */
    begin_saved(MFC_1K, 4);
    CHECK(visit(20), "the first visit");
    idle(900);
    CHECK(!cards_copying() && memcard_changed() && code_of_file("orig sim.nfc") == ~0u, "before 1 s of quiet");
    idle(1500);
    CHECK(saved_as("orig sim.nfc", 1), "the first copy: %s", sim_not_saved() ? TX(sim_not_saved()) : "-");
    CHECK(sim_busy() && strstr(say("simulate"), "changed 1\r\nsaved orig sim.nfc\r\nslow ") != NULL, "%s", out);
    uint32_t kb = free_kb(), in_save = 0;
    fake_cm_tick_worst = 0;
    while (visits < 1000) {
        uint32_t from = visits;
        CHECK(visit(20), "visit %u", (unsigned)visits);
        if (from % 5 == 0) { /* the next ones come while it is saved */
            visit_every = 40;
            visit_at = 0;
            fake_on_write = flash_written;
            uint32_t was = visits;
            for (uint32_t i = 0; !cards_writing() && i < 300; i++)
                idle(10);
            while (cards_busy())
                run(1);
            fake_on_write = NULL;
            in_save += visits - was;
            CHECK(memcard_changed() == (visits != was), "visit %u: changed", (unsigned)visits);
            CHECK(code_of_file("orig sim.nfc") == was, "visit %u: the copy holds %u", (unsigned)was,
                  (unsigned)code_of_file("orig sim.nfc"));
        }
        idle(1300);
        for (uint32_t i = 0; cards_busy() && i < 1000; i++)
            idle(10);
        CHECK(saved_as("orig sim.nfc", visits), "visit %u: %u in the copy", (unsigned)visits, (unsigned)code_of_file("orig sim.nfc"));
        if (sim_seconds() > 200) { /* a new run, from the copy */
            OK("simulate stop");
            OK("simulate start");
            run(20);
        }
    }
    cm_counts_t k = counts();
    CHECK(in_save > 200 && k.react_us < 60 && k.slow_us < 150 && fake_cm_tick_worst < 150 && !k.unsent && !k.refused,
          "%u visits in a save, %u us, %u us, a tick of %u us", (unsigned)in_save, (unsigned)k.react_us, (unsigned)k.slow_us,
          (unsigned)fake_cm_tick_worst);
    printf("  cardmfc: saving: %u of 1000 visits during a save, session %u us, longest tick %u us (SPI2 alone)\n", (unsigned)in_save,
           (unsigned)k.slow_us, (unsigned)fake_cm_tick_worst);
    CHECK(free_kb() == kb && code_of_file("orig.nfc") == 0 && code_of_file("orig sim 2.nfc") == ~0u && code_of_file("orig sim sim.nfc") == ~0u,
          "%u KB free, %u before", (unsigned)free_kb(), (unsigned)kb);
    CHECK(!memcmp(memcard(), &card, sizeof card), "the card in memory");
    OK("simulate stop");

    /* every end of a run */
    begin_saved(MFC_4K, 7);
    CHECK(visit(20), "visit");
    OK("simulate stop");
    CHECK(sim_save_last() && cards_copying(), "at the stop");
    idle(3000);
    CHECK(saved_as("orig sim.nfc", 1) && !sim_save_last(), "after a stop");
    OK("simulate start");
    run(20);
    idle(SIM_LIMIT_MS - 200);
    CHECK(sim_busy() && visit(20), "visit");
    idle(3000);
    CHECK(sim_state() == SIM_ENDED && saved_as("orig sim.nfc", 2), "after 5 minutes");
    OK("simulate start");
    run(20);
    CHECK(visit(20), "visit");
    OK("load orig.nfc ok"); /* another card: the copy first */
    CHECK(!strcmp(TX(cards_file()), "orig.nfc") && !sim_saved() && code_of_file("orig sim.nfc") == 3 && code_of_file("orig.nfc") == 0,
          "before a load");
    for (uint32_t way = 0; way < 2; way++) { /* switched off, restarted: right after a WRITE */
        begin_saved(MFC_1K, 4);
        CHECK(visit(20) && visit(20), "visits");
        fake_offs = fake_reboots = 0;
        app_later(way == 1 ? ACTION_REBOOT : ACTION_OFF);
        for (uint32_t i = 0; i < 2000 && !fake_offs && !fake_reboots; i++)
            idle(10);
        CHECK(fake_offs + fake_reboots == 1 && code_of_file("orig sim.nfc") == 2, "off with %u in the copy", (unsigned)code_of_file("orig sim.nfc"));
    }
    begin_saved(MFC_1K, 4); /* format: onto the new drive */
    CHECK(visit(20) && !app_format(), "format");
    for (uint32_t i = 0; i < 3000 && (job_running() != JOB_NONE || cards_busy() || memcard_changed()); i++)
        idle(10);
    idle(50);
    CHECK(!sim_busy() && saved_as("orig sim.nfc", 1) && code_of_file("orig.nfc") == ~0u, "after a format");

    /* edited after the run: that is the user's to save */
    begin_saved(MFC_1K, 4);
    CHECK(visit(20), "visit");
    fake_usb = true;
    CHECK(app_usb_write(1500, pc_sector), "the PC");
    OK("simulate stop");
    CHECK(cards_waiting(), "waits");
    memcard_writable()->data[16 * 20] = 0x77;
    memcard_edited();
    idle(20000);
    CHECK(memcard_changed() && code_of_file("orig sim.nfc") == 1 && !cards_busy(), "%u: saved an edited card",
          (unsigned)code_of_file("orig sim.nfc"));

    /* another card simulated while the copy of the first waits for the PC */
    begin_saved(MFC_1K, 4);
    CHECK(visit(20), "visit");
    fake_usb = true;
    CHECK(app_usb_write(1500, pc_sector), "the PC");
    OK("simulate stop");
    CHECK(cards_waiting(), "waits");
    make(&card, MFC_1K, 4);
    visits = 7;
    uint8_t seven[16];
    code_of(7, seven);
    now_has(20, seven, 0xFFFF);
    last_nt = 0;
    memcard_set(&card);
    OK("simulate start");
    run(20);
    CHECK(cards_waiting() && visit(20) && !sim_saved(), "the second card");
    idle(1500);
    CHECK(!sim_saved(), "the first copy is not the second card's");
    idle(12000);
    char second_name[32];
    snprintf(second_name, sizeof second_name, "1K %02X%02X%02X%02X sim.nfc", card.id.uid[0], card.id.uid[1], card.id.uid[2], card.id.uid[3]);
    CHECK(code_of_file("orig sim.nfc") == 1 && saved_as(second_name, 8), "each into its own: %u, %u", (unsigned)code_of_file("orig sim.nfc"),
          (unsigned)code_of_file(second_name));
    fake_usb = false;
    idle(20);
    OK("simulate stop");

    /* the PC writes to the drive */
    begin_saved(MFC_1K, 4);
    fake_usb = true;
    CHECK(visit(20), "visit");
    for (uint32_t i = 0; i < 40; i++) {
        pc_sector[0]++;
        CHECK(app_usb_write(1500, pc_sector), "the PC");
        idle(500);
        if (i % 10 == 5)
            CHECK(visit(20), "visit %u", (unsigned)visits);
    }
    CHECK(sim_not_saved() && !strcmp(TX(sim_not_saved()), "the PC is using the drive") && memcard_changed() && sim_busy(), "told");
    CHECK(strstr(say("simulate"), "saved -\r\nnot saved: the PC is using the drive\r\n") != NULL, "%s", out);
    idle(12000);
    CHECK(saved_as("orig sim.nfc", visits) && sim_busy(), "once the PC is quiet");
    fake_usb = false;
    idle(20);
    OK("simulate stop");

    /* the drive full, then not */
    begin_saved(MFC_1K, 4);
    static uint8_t fill[1 << 15];
    char path[32];
    for (uint32_t i = 0, size = sizeof fill; size >= 4096; i++) {
        static FIL f;
        UINT n = 0;
        snprintf(path, sizeof path, "logs/%u", (unsigned)i);
        CHECK(volume_mount(), "mount");
        bool put_it = f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK && f_write(&f, fill, size, &n) == FR_OK && n == size;
        f_close(&f);
        if (!put_it)
            size = size > 4096 ? 4096 : 0;
        volume_unmount();
    }
    CHECK(visit(20), "visit");
    idle(2500);
    CHECK(sim_not_saved() && strstr(TX(sim_not_saved()), "full") && memcard_changed() && sim_busy() && !strcmp(TX(cards_file()), "orig.nfc"),
          "full");
    CHECK(visit(20), "it goes on");
    uint32_t soon = tries_in(3000), then = tries_in(15000);
    CHECK(!soon && then == 3, "%u and %u tries, not one every 5 s", (unsigned)soon, (unsigned)then);
    OK("simulate stop");
    uint32_t tries = tries_in(100000);
    CHECK(tries >= 10 && tries <= 12 && !tries_in(60000) && memcard_changed(), "%u tries after the end", (unsigned)tries);
    OK("simulate start");
    run(20);
    CHECK(volume_mount() && f_unlink("logs/0") == FR_OK, "room");
    volume_unmount();
    CHECK(visit(20), "visit");
    idle(8000);
    CHECK(saved_as("orig sim.nfc", visits) && code_of_file("orig.nfc") == 0, "once there is room");
    OK("simulate stop");

    /* saved by the user during the run: nothing more to do */
    begin_saved(MFC_1K, 4);
    CHECK(visit(20), "visit");
    run(5);
    OK("save mine");
    idle(3000);
    CHECK(code_of_file("mine sim.nfc") == ~0u && code_of_file("orig sim.nfc") == ~0u && saved_as("mine.nfc", 1), "saved twice");
    CHECK(visit(20), "visit");
    idle(3000);
    CHECK(saved_as("mine sim.nfc", 2) && code_of_file("mine.nfc") == 1, "then a copy of that");
    OK("simulate stop");
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
}

/* ---- value blocks as counters ---- */

#define PURSE  20u
#define BACKUP 21u

enum { DOWN, UP, WITH_BACKUP, WALKS_OFF, COUNTERS };

static uint32_t counter;
static int32_t balance;

static bool holds(uint32_t block, int32_t value)
{
    uint8_t want[16], got[16];

    value_of(value, (uint8_t)block, want);
    return get(block, got) == DATA && !memcmp(got, want, 16);
}

static bool enter(void)
{
    /* an increment needs key B */
    return chosen(any(2) ? 0x26 : 0x52) && login(counter == UP, PURSE, card.key[5][counter == UP]) == IN && holds(PURSE, balance);
}

static bool counter_visit(void)
{
    if (counter == WALKS_OFF) { /* once without the TRANSFER, after the operand or before it */
        if (!enter() || !(any(2) ? counted(DEC, PURSE, 1) : four(command((const uint8_t[]){DEC, PURSE}, 2)) == 0xA))
            return false;
        if (any(4) == 0)
            fake_cm_run(200000);
    }
    if (!enter() || !counted(counter == UP ? INC : DEC, PURSE, 1) || transfer(PURSE) != 0xA)
        return false;
    balance += counter == UP ? 1 : -1;
    if (!holds(PURSE, balance))
        return false;
    /* the copy keeps its own address byte only by a WRITE: the TRANSFER brings that of block 20 */
    return counter != WITH_BACKUP || (counted(RES, PURSE, 0) && transfer(BACKUP) == 0xA && get(BACKUP, (uint8_t[16]){0}) == DATA && holds(PURSE, balance));
}

static bool file_holds(uint32_t block, int32_t value)
{
    uint8_t want[16], got[16];

    value_of(value, PURSE, want);
    return block_of_file("orig sim.nfc", block, got) && !memcmp(got, want, 16);
}

static uint32_t in_flash;

static void counted_meanwhile(uint32_t off, bool erase)
{
    (void)off, (void)erase;
    if (within || !fake_cm_ticking() || ++visit_at % visit_every)
        return;
    within = true;
    CHECK(counter_visit(), "a visit during a save, %d", (int)balance);
    in_flash++;
    within = false;
}

static void test_counters(void)
{
    static const uint8_t cond[4] = {6, 6, 4, 3};
    uint32_t slow = 0;

    for (counter = 0; counter < COUNTERS; counter++) {
        uint8_t v[16];
        begin_saved(MFC_1K, counter & 1 ? 7 : 4);
        OK("simulate stop");
        balance = counter == UP ? -500 : 500; /* through 0 */
        access(&card, 5, cond);
        mfc_keys_from_trailers(&card);
        value_of(balance, PURSE, v);
        now_has(PURSE, v, 0xFFFF);
        now_has(BACKUP, v, 0xFFFF);
        *memcard_writable() = card;
        memcard_edited();
        OK("save replace");
        OK("simulate start");
        run(20);
        in_flash = 0;
        uint32_t kb = 0;
        for (uint32_t n = 1; n <= 1000; n++) {
            CHECK(counter_visit(), "counter %u, visit %u, %d", (unsigned)counter, (unsigned)n, (int)balance);
            if (n % 4 == 0) { /* the next one right after it, while the copy is being saved */
                int32_t saved = balance;
                visit_every = 100;
                visit_at = 0;
                fake_on_write = counted_meanwhile;
                for (uint32_t i = 0; !cards_writing() && i < 300; i++)
                    idle(10);
                while (cards_busy())
                    run(1);
                fake_on_write = NULL;
                CHECK(file_holds(PURSE, saved) && (counter != WITH_BACKUP || file_holds(BACKUP, saved)), "counter %u, visit %u: the copy",
                      (unsigned)counter, (unsigned)n);
            } else if (any(3) == 0) { /* or before the save begins */
                idle(any(900));
                CHECK(counter_visit(), "counter %u, after visit %u", (unsigned)counter, (unsigned)n);
            }
            idle(1300);
            for (uint32_t i = 0; cards_busy() && i < 1000; i++)
                idle(10);
            CHECK(!memcard_changed() && file_holds(PURSE, balance) && (counter != WITH_BACKUP || file_holds(BACKUP, balance)),
                  "counter %u, visit %u: %d is not in the copy", (unsigned)counter, (unsigned)n, (int)balance);
            if (!kb)
                kb = free_kb();
            if (n % 50 == 0) { /* from the copy */
                slow = counts().slow_us > slow ? counts().slow_us : slow;
                OK("load orig sim.nfc");
                value_of(balance, PURSE, v);
                CHECK(!sim_busy() && !memcmp(memcard()->data + 16 * PURSE, v, 16), "counter %u, visit %u: loaded", (unsigned)counter, (unsigned)n);
                OK("simulate start");
                run(20);
            }
        }
        CHECK(in_flash > 300 && free_kb() == kb && !counts().refused && !counts().unsent && !counts().wrong, "%u visits in a save, %u KB, %u before",
              (unsigned)in_flash, (unsigned)free_kb(), (unsigned)kb);
        uint8_t orig[16];
        value_of(counter == UP ? -500 : 500, PURSE, v);
        CHECK(block_of_file("orig.nfc", PURSE, orig) && !memcmp(orig, v, 16), "the original");
        OK("simulate stop");
    }
    printf("  cardmfc: counters: session %u us, longest tick %u us (SPI2 alone)\n", (unsigned)slow, (unsigned)fake_cm_tick_worst);
    CHECK(fake_cm_tick_worst < 150 && !fake_violations, "a tick of %u us", (unsigned)fake_cm_tick_worst);
}

int card_mfc_suite(void)
{
    side = malloc(sizeof *side);
    test_cipher();
    test_all();
    test_access();
    test_write_access();
    test_write();
    test_value();
    test_refusals();
    test_hostile();
    test_chip();
    test_rolling();
    test_saving();
    test_counters();
    free(side);
    printf("  cardmfc: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

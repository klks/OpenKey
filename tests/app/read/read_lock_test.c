/* SPDX-License-Identifier: MIT */
/* The locks against writing: keys and the lists of allowed commands. */
#include "read_test.h"

/* ---- the calculated key: the values of ql88_huid.md ---- */

void test_uid_key(void)
{
    static const uint8_t made_up[6] = {0x10, 0x32, 0x54, 0x76, 0x98, 0xBA},
                         huid[6] = {0x44, 0x3A, 0x4B, 0xCC, 0xDC, 0x8E},
                         ql88[6] = {0x33, 0xA3, 0xB4, 0x66, 0xCD, 0xE8},
                         source[6] = {0x15, 0x85, 0x92, 0x81, 0x29, 0x05};
    static const struct {
        const uint8_t *fixed;
        uint8_t uid[4], key[6];
    } v[] = {
        {made_up, {0x01, 0x02, 0x03, 0x04}, {0x12, 0x21, 0x45, 0x73, 0xE3, 0x59}},
        {made_up, {0xDE, 0xAD, 0xBE, 0xEF}, {0xFD, 0xF1, 0x4E, 0xC6, 0x4F, 0xF5}},
        {made_up, {0xAA, 0x55, 0xC3, 0x96}, {0x45, 0x87, 0x67, 0xF0, 0x3D, 0x87}},
        {made_up, {0x04, 0xA1, 0xB2, 0xC3}, {0x18, 0x36, 0xC1, 0x03, 0x73, 0xC9}},
        {made_up, {0x00, 0x00, 0x00, 0x00}, {0x10, 0x22, 0x76, 0x00, 0x98, 0x22}},
        {made_up, {0x33, 0x44, 0x55, 0x66}, {0x23, 0xB1, 0xB0, 0xA0, 0xB0, 0x0A}}, /* 7 bytes, the last four */
        {ql88, {0x30, 0x93, 0x3C, 0x61}, {0x03, 0xF9, 0x06, 0x76, 0x46, 0xAE}},
        {ql88, {0x20, 0x59, 0x32, 0x61}, {0x23, 0x52, 0xC5, 0xB5, 0x6D, 0x85}},
        {ql88, {0x01, 0x02, 0x03, 0x04}, {0x31, 0x93, 0x17, 0x31, 0xF4, 0x1C}},
        {huid, {0x01, 0x02, 0x03, 0x04}, {0x46, 0x7D, 0x06, 0x8A, 0x5E, 0xD0}},
        {source, {0x01, 0x02, 0x03, 0x04}, {0x17, 0x93, 0x31, 0xF0, 0xD1, 0xD4}},
    };

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        uint8_t k[6];
        mfc_uid_key(v[i].uid, v[i].fixed, k);
        CHECK(!memcmp(k, v[i].key, 6), "key value %u: %02X%02X%02X%02X%02X%02X", i, k[0], k[1], k[2], k[3], k[4], k[5]);
    }
    const uint8_t *const table[MFC_CALC] = {source, huid, ql88};
    for (uint32_t i = 0; i < MFC_CALC; i++) {
        const mfc_key_t *k = &mfc_keys[MFC_SOURCE_LINE + i];
        CHECK(!memcmp(k->key, table[i], 6) && k->use == KEY_CALC && k->source == KEY_VENDOR, "fixed key %u", i);
    }
}

/* ---- the list of allowed commands ---- */

/* the frame as bits: 10, password, lock bit, data, block */
static uint32_t field(const t55_frame_t *f, uint32_t at, uint32_t n)
{
    uint32_t v = 0;

    for (uint32_t i = at; i < at + n; i++)
        v = v << 1 | (f->bits[i / 8] >> (i % 8) & 1u);
    return v;
}

/* the fixed lines of docs/WRITE.md */
static bool in_table(uint32_t c, uint32_t n)
{
    return (n == 2 && (c == 0x00148040u || c == 0x00088040u || c == 0x00048040u)) ||
           (n == 3 && c == 0x00107060u) || (n == 4 && c == 0x00098080u);
}

/* T5577 content: written out again, from lf_formats.md section 2 */
static bool is_content(uint32_t c, uint32_t n)
{
    uint32_t rate = c >> 18 & 7, unnamed = c & 0xFFE20306u;

    return !unnamed && !(c & 0x10u) && (c >> 12 & 31) == 8 && rate >= 1 && rate <= 5 && n >= 1 && (c >> 5 & 7) == n;
}

/* the lock opens for those and nothing else */
static void test_lock_table(void)
{
    static const uint32_t config[] = {0x00148040u, 0x00088040u, 0x00048040u, 0x00107060u, 0x00098080u,
                                      0x000880E0u, 0x000880E8u, 0x00148C48u, 0x000C8020u, 0x001080A8u,
                                      0x000480C1u};
    static const uint32_t data[8] = {0x11111111u, 0x22222222u, 0x33333333u, 0x44444444u,
                                     0x55555555u, 0x66666666u, 0x77777777u, 0x88888888u};
    /* password mode, master key, other rates and codings, no blocks */
    static const uint32_t others[] = {0x00148050u, 0x000880F0u, 0x600880E0u, 0x90088040u, 0x000080E0u, 0x001880E0u,
                                      0x001C80E0u, 0x000810E0u, 0x000800E0u, 0x00107070u, 0x00107040u, 0x00098090u,
                                      0x000A80E0u, 0x000881E0u, 0x903F0082u, 0x00148000u, 0, 0xFFFFFFFFu};
    t55_frame_t fr;

    for (uint32_t i = 0; i < sizeof config / sizeof config[0]; i++) {
        uint32_t taken = 0;
        for (uint32_t bit = 0; bit <= 32; bit++) { /* 32: unchanged */
            uint32_t c = bit < 32 ? config[i] ^ 1u << bit : config[i];
            for (uint32_t n = 0; n <= 8; n++) {
                bool want = in_table(c, n) || is_content(c, n);
                bool got = t55_lock_open(c, data, n);
                CHECK(got == want, "%08X with %u blocks: %d", c, n, got);
                CHECK(t55_write_frame(0, c, NULL, &fr) == want, "%08X with %u: block 0", c, n);
                if (!got)
                    continue;
                taken += bit == 32;
                for (uint32_t block = 0; block < 10; block++) {
                    uint32_t word = block ? data[(block - 1) % 8] : c;
                    bool ok = block <= n;
                    CHECK(t55_write_frame(block, word, NULL, &fr) == ok, "%08X: block %u", c, block);
                    if (ok)
                        CHECK(fr.n == 38 && field(&fr, 0, 2) == 2 && !field(&fr, 2, 1) && field(&fr, 3, 32) == word &&
                                  field(&fr, 35, 3) == block,
                              "%08X: frame of block %u", c, block);
                    CHECK(!t55_write_frame(block, word ^ 1u, NULL, &fr), "%08X: other data, block %u", c, block);
                    for (uint32_t p = 0; p < T55_PASSWORDS; p++) {
                        bool sent = t55_write_frame(block, word, &t55_passwords[p], &fr);
                        CHECK(sent == !block, "%08X: password, block %u", c, block);
                        if (sent)
                            CHECK(fr.n == 70 && field(&fr, 0, 2) == 2 && field(&fr, 2, 32) == t55_passwords[p] &&
                                      !field(&fr, 34, 1) && field(&fr, 35, 32) == word && !field(&fr, 67, 3),
                                  "%08X: frame with password", c);
                        uint32_t bad = t55_passwords[p] ^ 1u;
                        CHECK(!t55_write_frame(block, word, &bad, &fr), "unknown password");
                    }
                }
            }
        }
        CHECK(taken == 1, "%08X: taken %u times", config[i], taken);
    }
    for (uint32_t i = 0; i < sizeof others / sizeof others[0]; i++) {
        for (uint32_t n = 0; n <= 8; n++)
            CHECK(!t55_lock_open(others[i], data, n) && !t55_write_frame(0, others[i], NULL, &fr) &&
                      !t55_write_frame(1, data[0], NULL, &fr),
                  "%08X with %u blocks", others[i], n);
    }
    t55_lock_close();
}

void test_allowed(void)
{
    uint8_t f[16] = {0};
    uint32_t passed = 0;

    for (uint32_t c = 0; c < 256; c++) {
        for (uint32_t len = 0; len <= 16; len++) {
            for (uint32_t bits = 0; bits < 8; bits++) {
                for (uint32_t second = 0; second < 256; second += 1) {
                    f[0] = (uint8_t)c;
                    f[1] = (uint8_t)second;
                    bool login = iso_allowed(f, len, (uint8_t)bits, true);
                    CHECK(login == (len == 12 && !bits && (c == 0x60 || c == 0x61)), "login %02X %u", c, len);
                    if (!iso_allowed(f, len, (uint8_t)bits, false))
                        continue;
                    passed++;
                    bool sel = c == 0x93 || c == 0x95 || c == 0x97;
                    /* NVB 20..67: whole bytes in the high digit, bits in the low one */
                    bool anti = sel && second >= 0x20 && second <= 0x67 && (second & 15) <= 7 &&
                                bits == (second & 15) && len == (second >> 4) + (bits != 0);
                    CHECK((bits == 7 && len == 1 && (c == 0x26 || c == 0x52)) || anti ||
                              (!bits && len == 7 && sel && second == 0x70) ||
                              (!bits && len == 2 && c == 0x50 && !second) ||
                              (!bits && len == 2 && (c == 0x60 || c == 0x61 || c == 0x64 || c == 0x65 || c == 0x30)),
                          "allowed %02X %02X, %u bytes, %u bits", c, second, len, bits);
                }
            }
        }
    }
    CHECK(passed == 2 * 256 + 3 * 5 * 8 + 3 + 1 + 5 * 256, "%u frames pass", passed);
}

/* ---- the locks against writing ---- */

/* a factory 1K on reader 0, selected */
static iso_id_t blank_card(uint32_t uid_len)
{
    iso_find_t find;
    iso_found_t got;

    fake_classic(16, 0, uid_len);
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fm_power(0, true);
    fake_now += 5;
    fm_config(0);
    fake_now += 10;
    iso_find_begin(&find, 0, true);
    while ((got = iso_find_step(&find)) == ISO_MORE) {
    }
    CHECK(got == ISO_CARD, "no card");
    return find.id;
}

static iso_plan_t plan_for(const iso_id_t *id, bool gen1a)
{
    iso_plan_t p = {.reader = 0, .uid_len = id->uid_len, .gen1a = gen1a};

    memcpy(p.uid, id->uid, sizeof p.uid);
    p.blocks[0] = 0xFF; /* sector 0 and 1 */
    return p;
}

static bool login(const iso_id_t *id, uint32_t block)
{
    static const uint8_t ff[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    return iso_reselect(0, id) && iso_login(0, 0, (uint8_t)block, ff, id->uid + id->uid_len - 4);
}

void test_lock(void)
{
    static const uint8_t data[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t block0[16] = {0x11, 0x22, 0x33, 0x44, 0x11 ^ 0x22 ^ 0x33 ^ 0x44, 8, 4, 0};
    uint8_t trailer[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07,
                           0x80, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    /* closed at start */
    fresh();
    iso_id_t id = blank_card(4);
    CHECK(login(&id, 4), "login");
    CHECK(iso_write(0, 4, data) == ISO_LOCKED && !iso_gen1a_wake(0) && !iso_lock_block0(block0) && !fake_writes &&
              !fake_wakes,
          "open at start");

    /* opened: only the plan, only that reader, only that card */
    iso_plan_t p = plan_for(&id, false);
    iso_lock_open(&p);
    CHECK(!iso_gen1a_wake(0) && !fake_wakes, "a wake-up for an ordinary blank");
    CHECK(login(&id, 4) && iso_write(0, 4, data) == ISO_WRITTEN && !memcmp(fake_card.data + 64, data, 16), "write");
    CHECK(login(&id, 8) && iso_write(0, 8, data) == ISO_LOCKED, "outside the plan");
    CHECK(login(&id, 4) && iso_write(1, 4, data) == ISO_LOCKED, "another reader");
    CHECK(login(&id, 0) && iso_write(0, 0, block0) == ISO_LOCKED, "block 0 without its own opening");
    CHECK(iso_reselect(0, &id) && iso_write(0, 4, data) == ISO_LOCKED, "without a login");
    /* a trailer that contradicts itself */
    trailer[7] = 0x08;
    CHECK(login(&id, 4) && iso_write(0, 7, trailer) == ISO_LOCKED, "bad access bits");
    trailer[7] = 0x07;
    CHECK(login(&id, 4) && iso_write(0, 7, trailer) == ISO_WRITTEN, "a good trailer");

    /* block 0: a wrong check byte, then one frame and no second, whatever the answer */
    block0[4] ^= 1;
    CHECK(!iso_lock_block0(block0), "bad check byte");
    block0[4] ^= 1;
    CHECK(iso_lock_block0(block0), "armed");
    uint8_t other[16];
    memcpy(other, block0, 16);
    other[15] ^= 1;
    CHECK(login(&id, 0) && iso_write(0, 0, other) == ISO_LOCKED, "other bytes than armed");
    CHECK(login(&id, 0) && iso_write(0, 0, block0) == ISO_REFUSED && fake_block0_writes == 1, "refused: %u",
          fake_block0_writes);
    CHECK(login(&id, 0) && iso_write(0, 0, block0) == ISO_LOCKED && fake_block0_writes == 1, "a second time");

    /* another card in its place */
    fake_card.uid[3] ^= 0x10;
    iso_id_t swapped = id;
    swapped.uid[3] ^= 0x10;
    CHECK(login(&swapped, 4) && iso_write(0, 4, data) == ISO_LOCKED, "another card");

    /* closed again by every other job */
    fake_card.uid[3] ^= 0x10;
    iso_lock_open(&p);
    reading_stop();
    CHECK(login(&id, 4) && iso_write(0, 4, data) == ISO_LOCKED, "after another job");
    iso_lock_open(&p);
    iso_lock_close();
    CHECK(login(&id, 4) && iso_write(0, 4, data) == ISO_LOCKED, "after closing");
    CHECK(!fake_violations, "violations");

    /* the card programs for longer than the chip waits by itself: the exchange waits longer */
    fake_card.block0 = FAKE_ONCE;
    fake_block0_writes = 0;
    iso_lock_open(&p);
    CHECK(iso_lock_block0(block0) && login(&id, 0) && iso_write(0, 0, block0) == ISO_WRITTEN &&
              fake_card.uid[0] == 0x11,
          "block 0 once");
    /* the new UID is the blank's now */
    iso_id_t changed = id;
    memcpy(changed.uid, block0, 4);
    CHECK(login(&changed, 4) && iso_write(0, 4, data) == ISO_WRITTEN, "after the UID changed");
    CHECK(!fake_violations, "violations");

    /* Gen1a: the wake-up in step 1 and while writing, no other time */
    fresh();
    id = blank_card(4);
    fake_card.gen1a = true;
    iso_lock_look(1);
    CHECK(!iso_gen1a_wake(0) && !fake_wakes, "look: another reader");
    iso_lock_look(0);
    iso_halt(0);
    CHECK(iso_gen1a_wake(0) && fake_wakes == 1, "look: wake");
    CHECK(iso_write(0, 4, data) == ISO_LOCKED && !iso_lock_block0(block0), "look: no write");
    p = plan_for(&id, true);
    iso_lock_open(&p);
    CHECK(iso_write(0, 4, data) == ISO_LOCKED, "not woken");
    CHECK(iso_reselect(0, &id) && iso_gen1a_wake(0) && iso_write(0, 4, data) == ISO_WRITTEN, "Gen1a write");
    CHECK(iso_lock_block0(block0) && iso_write(0, 0, block0) == ISO_WRITTEN && iso_write(0, 0, block0) == ISO_WRITTEN,
          "Gen1a block 0 twice");
    CHECK(!fake_violations, "violations");

    /* 41, E0, E1, F0 to FE: nothing builds them, and the list refuses them in any form */
    static const uint8_t never[] = {0x41, 0xE0, 0xE1, 0xF0, 0xF1, 0xF6, 0xF8, 0xF9, 0xFE};
    for (uint32_t i = 0; i < sizeof never; i++) {
        uint8_t f[18] = {never[i]};
        for (uint32_t len = 1; len <= 18; len++)
            for (uint32_t bits = 0; bits < 8; bits++)
                CHECK(!iso_allowed(f, len, (uint8_t)bits, false), "allowed %02X", never[i]);
    }

    /* T5577: closed, then only what it was opened with */
    fresh();
    t55_frame_t fr;
    uint32_t pw = t55_passwords[0], wrong = 0x12345678u, id1 = 0xFF8CA64Au, id2 = 0x98F8C802u;
    const uint32_t ids[2] = {id1, id2};
    CHECK(!t55_write_frame(0, t55_em4100_config(64), NULL, &fr), "open at start");
    CHECK(!t55_lock_open(0x00148050u, ids, 2) && !t55_write_frame(1, id1, NULL, &fr), "another block 0");
    CHECK(t55_lock_open(t55_em4100_config(64), ids, 2), "open");
    CHECK(t55_write_frame(1, id1, NULL, &fr) && fr.n == 38 && t55_write_frame(2, id2, NULL, &fr) &&
              t55_write_frame(0, 0x00148040u, NULL, &fr) && t55_write_frame(0, 0x00148040u, &pw, &fr) && fr.n == 70,
          "frames");
    for (uint32_t block = 0; block < 16; block++)
        CHECK(!t55_write_frame(block, 0x55555555u, NULL, &fr), "data not opened, block %u", block);
    CHECK(!t55_write_frame(3, id1, NULL, &fr) && !t55_write_frame(7, id2, NULL, &fr), "block 3, 7");
    CHECK(!t55_write_frame(1, id1, &pw, &fr) && !t55_write_frame(0, 0x00148040u, &wrong, &fr), "password");
    t55_lock_close();
    CHECK(!t55_write_frame(1, id1, NULL, &fr), "closed");
    reading_stop();

    /* the frames of spec/lf_125k.md for ID 12 34 56 78 90 */
    static const char *const want[3] = {"10011111111100011001010011001001010001", "10010011000111110001100100000000010010",
                                        "10000000000000101001000000001000000000"};
    static const uint32_t block[3] = {1, 2, 0};
    const uint32_t word[3] = {id1, id2, 0x00148040u};
    t55_lock_open(word[2], word, 2);
    for (uint32_t i = 0; i < 3; i++) {
        CHECK(t55_write_frame(block[i], word[i], NULL, &fr) && fr.n == 38, "frame %u", i);
        for (uint32_t b = 0; b < 38; b++)
            CHECK(t55_segment_us(&fr, 1 + 2 * b) == (want[i][b] == '1' ? 400u : 160u) &&
                      t55_segment_us(&fr, 2 + 2 * b) == 144,
                  "frame %u bit %u", i, b);
    }
    t55_lock_close();
    test_lock_table();
}

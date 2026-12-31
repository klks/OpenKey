/* SPDX-License-Identifier: MIT */
/* The reading job: sizes, keys, blanks, other cards, removed and cancelled. */
#include "read_test.h"

void test_sizes(void)
{
    static const struct {
        uint32_t sectors, uid, side, type;
    } v[] = {{16, 4, 0, 3}, {16, 4, 1, 3}, {40, 4, 0, 0}, {32, 4, 1, 1}, {18, 4, 0, 2}, {5, 4, 0, 4},
             {16, 7, 1, 3}, {40, 7, 0, 0}};

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        char what[40];
        snprintf(what, sizeof what, "%u sectors, uid %u", v[i].sectors, v[i].uid);
        fresh();
        fake_classic(v[i].sectors, v[i].side, v[i].uid);
        fake_card.sak = i & 1 ? 0x00 : 0x20; /* wrong: the size is asked */
        CHECK(run(30000), "%s: no end", what);
        const card_t *c = memcard();
        CHECK(reading_state() == READ_DONE && c->kind == CARD_CLASSIC && c->type == v[i].type, "%s: type %u", what,
              c->type);
        CHECK(c->side == v[i].side && c->id.uid_len == v[i].uid && !memcmp(c->id.uid, fake_card.uid, v[i].uid) &&
                  c->id.sak == fake_card.sak,
              "%s: uid and side", what);
        CHECK(mfc_sectors_read(c) == v[i].sectors, "%s: %u sectors read", what, mfc_sectors_read(c));
        /* a transport card: key B is data, so it is not a key that was found */
        CHECK(mfc_keys_found(c) == v[i].sectors && mfc_keys_readable(c) == v[i].sectors, "%s: %u keys", what,
              mfc_keys_found(c));
        uint32_t bytes = (mfc_first_block(v[i].sectors - 1) + mfc_blocks(v[i].sectors - 1)) * 16;
        CHECK(known_bytes() == bytes, "%s: %u bytes of %u", what, known_bytes(), bytes);
        nothing_invented(what);
        ended_well(what);
    }
}

static void mixed_card(void)
{
    uint8_t never[3], split[3];

    fake_classic(16, 0, 4);
    fake_sector(1, mad, hidden_b, common_b);
    fake_sector(2, secret_a, hidden_b, secret_b); /* unknown */
    fake_sector(3, secret_a, hidden_b, common_b); /* only B is known */
    fake_sector(4, mad, b_only, common_b);
    access_bytes(7, 0, 3, 3, never);
    fake_sector(5, mad, never, common_b); /* block 0 never, block 2 only with B */
    fake_sector(6, mad, b_only, secret_b); /* needs B, which is unknown */
    memset(split, 0x00, 3);                /* contradicts itself: the sector is blocked */
    fake_sector(7, NULL, split, NULL);
    uint8_t k[6];
    mfc_uid_key(fake_card.uid + fake_card.uid_len - 4, mfc_keys[MFC_SOURCE_LINE].key, k);
    fake_sector(8, k, hidden_b, k);
}

static void check_mixed(const char *what)
{
    const card_t *c = memcard();
    static const uint8_t found[16] = {1, 3, 0, 2, 3, 3, 1, 1, 3, 1, 1, 1, 1, 1, 1, 1};

    for (uint32_t s = 0; s < 16; s++)
        CHECK(c->found[s] == found[s], "%s: sector %u keys %u", what, s, c->found[s]);
    CHECK(mfc_sectors_read(c) == 16 - 4, "%s: %u sectors", what, mfc_sectors_read(c));
    for (uint32_t i = 2 * 64; i < 3 * 64; i++)
        CHECK(!card_byte_known(c, i), "%s: unknown sector byte %u", what, i);
    CHECK(!card_byte_known(c, 3 * 64 + 48) && card_byte_known(c, 3 * 64 + 48 + 10) && card_byte_known(c, 3 * 64),
          "%s: trailer of the B sector", what);
    CHECK(!card_byte_known(c, 5 * 64) && card_byte_known(c, 5 * 64 + 16) && card_byte_known(c, 5 * 64 + 32),
          "%s: a block that is never readable", what);
    CHECK(!card_byte_known(c, 6 * 64) && card_byte_known(c, 6 * 64 + 48 + 6) && !card_byte_known(c, 6 * 64 + 58),
          "%s: B-only data without B", what);
    CHECK(!card_byte_known(c, 7 * 64), "%s: blocked sector", what);
    nothing_invented(what);
}

void test_keys_and_access(void)
{
    fresh();
    mixed_card();
    CHECK(run(30000), "mixed: no end");
    CHECK(reading_state() == READ_DONE, "mixed: state %d", reading_state());
    check_mixed("mixed");
    ended_well("mixed");

    /* the 18-sector keys: only on such a card, and there first on sectors 16 and 17 */
    fresh();
    fake_classic(18, 0, 4);
    fake_sector(16, mfc_keys[10].key, hidden_b, mfc_keys[11].key);
    fake_sector(17, mfc_keys[6].key, hidden_b, mfc_keys[7].key);
    fake_sector(3, mfc_keys[8].key, hidden_b, mfc_keys[9].key);
    CHECK(run(30000), "18: no end");
    CHECK(mfc_keys_found(memcard()) == 15 + 6 && mfc_sectors_read(memcard()) == 18, "18: %u keys",
          mfc_keys_found(memcard()));
    nothing_invented("18");
    ended_well("18");
    fresh();
    fake_classic(16, 0, 4);
    fake_sector(3, mfc_keys[8].key, hidden_b, mfc_keys[9].key);
    CHECK(run(30000), "16: no end");
    CHECK(mfc_sectors_read(memcard()) == 15 && !memcard()->found[3], "not tried on a 16-sector card");

    /* large sectors: access bits per five blocks */
    fresh();
    fake_classic(40, 0, 4);
    uint8_t a[3];
    access_bytes(0, 7, 3, 3, a);
    fake_sector(35, mad, a, common_b);
    CHECK(run(60000), "4K access: no end");
    const card_t *c = memcard();
    uint32_t at = mfc_first_block(35) * 16;
    CHECK(card_byte_known(c, at) && !card_byte_known(c, at + 5 * 16) && !card_byte_known(c, at + 9 * 16) &&
              card_byte_known(c, at + 10 * 16) && card_byte_known(c, at + 14 * 16) && c->found[35] == 3,
          "groups of five");
    nothing_invented("4K access");
    ended_well("4K access");

    /* every key unknown */
    fresh();
    fake_classic(16, 1, 4);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, secret_a, hidden_b, secret_b);
    CHECK(run(60000), "locked: no end");
    CHECK(reading_state() == READ_DONE && !known_bytes() && !mfc_keys_found(memcard()), "locked card");
    ended_well("locked");
}

/* ql88_huid.md: one key A for every sector, from the blank's UID */
void test_blanks(void)
{
    static const uint8_t huid[6] = {0x44, 0x3A, 0x4B, 0xCC, 0xDC, 0x8E},
                         ql88[6] = {0x33, 0xA3, 0xB4, 0x66, 0xCD, 0xE8},
                         a17[6] = {0x26, 0x12, 0xC6, 0xDE, 0x84, 0xCA}, b17[6] = {0x70, 0x7B, 0x11, 0xFC, 0x14, 0x81};
    uint8_t k[6];

    /* QL88: sector 16 is left as from the factory, 17 has the public keys */
    fresh();
    fake_classic(18, 0, 4);
    mfc_uid_key(fake_card.uid, ql88, k);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, k, hidden_b, k);
    fake_sector(17, a17, hidden_b, b17);
    CHECK(run(30000), "QL88: no end");
    const card_t *c = memcard();
    CHECK(mfc_sectors_read(c) == 18 && mfc_keys_found(c) == 35 && mfc_keys_readable(c) == 1, "QL88: %u, %u",
          mfc_sectors_read(c), mfc_keys_found(c));
    CHECK(known_bytes() == 72 * 16 && !memcmp(c->key[0][0], k, 6) && !memcmp(c->key[15][1], k, 6), "QL88: all");
    /* once found it is tried first: little more than two logins a sector */
    CHECK(fake_logins < 100, "QL88: %u logins", fake_logins);
    nothing_invented("QL88");
    ended_well("QL88");

    fresh();
    fake_classic(16, 0, 4);
    mfc_uid_key(fake_card.uid, huid, k);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, k, hidden_b, k);
    CHECK(run(30000), "HUID: no end");
    c = memcard();
    CHECK(mfc_sectors_read(c) == 16 && mfc_keys_found(c) == 32 && known_bytes() == 1024, "HUID: %u, %u",
          mfc_sectors_read(c), mfc_keys_found(c));
    CHECK(fake_logins < 100, "HUID: %u logins", fake_logins);
    nothing_invented("HUID");
    ended_well("HUID");

    /* no key at all: how long it takes */
    static const struct {
        uint32_t sectors, uid, per_sector;
    } v[] = {{16, 4, 18}, {18, 4, 30}, {40, 4, 18}, {16, 7, 14}};
    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        fresh();
        fake_classic(v[i].sectors, 0, v[i].uid);
        for (uint32_t s = 0; s < v[i].sectors; s++)
            fake_sector(s, secret_a, hidden_b, secret_b);
        CHECK(run(120000), "locked %u: no end", i);
        CHECK(fake_logins == v[i].sectors * v[i].per_sector, "locked %u: %u logins", i, fake_logins);
        printf("  read: no key, %u sectors, %u byte UID: %u logins, %u a sector, %.1f s at 9 ms\n", v[i].sectors,
               v[i].uid, fake_logins, fake_logins / v[i].sectors, fake_logins * 0.009);
        ended_well("no key");
    }
}

void test_other_cards(void)
{
    fresh();
    fake_classic(16, 0, 7);
    fake_card.sectors = 0; /* answers no login: an Ultralight, say */
    fake_card.sak = 0x00;
    CHECK(run(5000), "other: no end");
    CHECK(reading_state() == READ_DONE && memcard()->kind == CARD_OTHER && memcard()->id.uid_len == 7,
          "not supported: %d", memcard()->kind);
    CHECK(!fake_logins, "no login on it");
    ended_well("other");

    fresh();
    fake_classic(16, 0, 10);
    fake_card.sectors = 0;
    CHECK(run(5000) && memcard()->id.uid_len == 10, "10 byte uid");
    ended_well("10 bytes");

}

void test_chips(void)
{
    for (uint32_t r = 0; r < 2; r++) {
        fresh();
        fake_classic(16, 1 - r, 4);
        fake_chip_missing[r] = true;
        CHECK(run(10000) && reading_state() == READ_DONE, "reader %u missing", r + 1);
        ended_well("one chip");

        fresh();
        fake_classic(16, 1 - r, 4);
        fake_chip_mute[r] = true; /* answers reads of registers, never finishes */
        CHECK(run(30000) && reading_state() == READ_DONE, "reader %u mute", r + 1);
        ended_well("mute chip");
    }
    fresh();
    fake_chip_missing[0] = fake_chip_missing[1] = true;
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22, .jitter_us = 5};
    memcpy(fake_tag.id, id1, 5);
    CHECK(run(5000) && memcard()->kind == CARD_EM4100, "125 kHz without any reader");
    ended_well("no chips");

    fresh();
    fake_chip_mute[0] = fake_chip_mute[1] = true;
    CHECK(run(2000) && reading_end() == END_NOTHING, "both mute");
    ended_well("both mute");
}

void test_lf(void)
{
    static const struct {
        uint32_t periods;
        bool at125, at175, inverted;
        uint32_t khz;
    } v[] = {{64, true, true, false, 125}, {32, true, false, false, 125}, {16, true, false, false, 125},
             {64, false, true, false, 175}, {64, false, true, true, 175}, {64, true, false, true, 125}};

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        for (uint32_t start = 0; start < 3; start++) {
            fresh();
            fake_tag = (fake_tag_t){.present = true, .periods = v[i].periods, .at125 = v[i].at125,
                                    .at175 = v[i].at175, .inverted = v[i].inverted, .late_us = 22, .jitter_us = 5,
                                    .start_half = start * 41};
            if (v[i].periods == 16)
                fake_tag.late_us = 14, fake_tag.jitter_us = 3;
            memcpy(fake_tag.id, id1, 5);
            CHECK(run(3000), "tag %u: no card in three seconds", i);
            const card_t *c = memcard();
            CHECK(reading_state() == READ_DONE && c->kind == CARD_EM4100 && !memcmp(c->em_id, id1, 5) &&
                      c->khz_high == (v[i].at175 ? 175 : v[i].khz) && c->khz == 125 && c->periods == v[i].periods,
                  "tag %u: kind %d, to %u kHz, %u", i, c->kind, c->khz_high, c->periods);
            CHECK(card_em_decimal(c) == 878082192u && c->em_id[2] == 86 && card_em_number(c) == 30864, "numbers");
            ended_well("tag");
        }
    }

    fresh();
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .at175 = true, .bad_parity = true};
    memcpy(fake_tag.id, id1, 5);
    CHECK(run(2000) && reading_end() == END_UNKNOWN && memcard()->kind == CARD_NONE, "wrong parity"); /* a tag all the same */
    CHECK(fake_now - 1000 <= READ_PASS_MS, "after %u ms", fake_now - 1000);
    ended_well("wrong parity");

    fresh();
    fake_tag.noise_only = true;
    fake_tag.periods = 64;
    CHECK(run(2000) && reading_end() == END_NOTHING && reading_state() == READ_NONE, "noise only");
    ended_well("noise");
}

void test_removed(void)
{
    fresh();
    mixed_card();
    CHECK(run(30000), "no end");
    uint32_t total = fake_exchanges, bytes = known_bytes();

    for (uint32_t at = 1; at < total; at++) {
        char what[40];
        snprintf(what, sizeof what, "back after exchange %u", at);
        fresh();
        mixed_card();
        fake_remove_after = (int)at;
        fake_return_ms = 1000 + at % 7 * 500;
        CHECK(run(120000), "%s: no end", what);
        if (memcard()->kind == CARD_NONE) { /* gone before it was picked: the key again */
            CHECK(reading_end() == END_NOTHING || reading_end() == END_NOT_FOUND, "%s: end %d", what,
                  reading_end());
            fake_now += fake_return_ms;
            CHECK(run(120000), "%s: no end", what);
        }
        CHECK(reading_state() == READ_DONE && known_bytes() == bytes, "%s: state %d, %u of %u", what,
              reading_state(), known_bytes(), bytes);
        check_mixed(what);
        ended_well(what);

        snprintf(what, sizeof what, "gone at exchange %u", at);
        fresh();
        mixed_card();
        fake_remove_after = (int)at;
        uint32_t start = fake_now;
        CHECK(run(120000), "%s: no end", what);
        if (memcard()->kind == CARD_NONE) { /* gone before it was found */
            CHECK(reading_end() == END_NOTHING || reading_end() == END_NOT_FOUND, "%s", what);
        } else {
            CHECK(reading_state() == READ_REMOVED, "%s: state %d", what, reading_state());
            CHECK(known_bytes() <= bytes && fake_now - start >= READ_REMOVED_MS, "%s", what);
        }
        nothing_invented(what);
        ended_well(what);
        if (failures > 10)
            return;
    }

    fresh();
    fake_classic(16, 0, 4);
    fake_remove_after = 40;
    fake_return_ms = 1000;
    fake_return_other = true;
    CHECK(run(30000) && reading_state() == READ_REMOVED, "a different card is not the same one");
    ended_well("other card back");

    fresh();
    fake_classic(16, 0, 4);
    fake_remove_after = 40;
    fake_return_ms = 6000;
    CHECK(run(30000) && reading_state() == READ_REMOVED, "too late");
}

void test_cancel(void)
{
    for (uint32_t t = 1; t < 2000; t += 3) {
        fresh();
        if (t & 1)
            fake_classic(16, 1, 4);
        reading_read(fake_now, WHERE_ALL);
        for (uint32_t end = fake_now + t; fake_now < end && reading_active();)
            step();
        reading_cancel();
        CHECK(fake_all_off() && !reading_active(), "cancel after %u ms", t);
        for (int i = 0; i < 50; i++)
            step();
        ended_well("cancel");
        /* and again at once */
        CHECK(run(62000), "after cancel %u", t);
        ended_well("again");
    }

    /* the last card stays until the next is read */
    fresh();
    fake_classic(16, 0, 4);
    CHECK(run(30000), "first");
    fake_card.present = false;
    reading_read(fake_now, WHERE_ALL);
    for (int i = 0; i < 500; i++)
        step();
    CHECK(reading_state() == READ_SEARCHING && memcard()->kind == CARD_CLASSIC, "kept while searching");
    reading_cancel();
    CHECK(reading_state() == READ_DONE && mfc_sectors_read(memcard()) == 16, "kept after cancel");
}

/* SPDX-License-Identifier: MIT */
/* ISO 14443-B, and the names of CPU and SM7 cards (docs/spec/reader_hf.md sections 9 and 10). */
#include "read_test.h"

#include "cardfile.h"
#include "fake_nt.h"
#include "fake_text.h"

static bool b_read(void)
{
    return run(5000) && reading_end() == END_CARD && memcard()->kind == CARD_14443B;
}

static void test_b_read(void)
{
    static const uint8_t regs[][2] = {
        {0x15, 0x00}, {0x0C, 0x10}, {0x12, 0x83}, {0x13, 0x83}, {0x19, 0x4D}, {0x28, 0x3F},
        {0x18, 0x84}, {0x26, 0x48}, {0x2A, 0x80}, {0x2B, 0x43}, {0x2C, 0x02}, {0x2D, 0xFF},
        {0x27, 0xF3}, {0x23, 0xF4}, {0x38, 0xCD}, {0x16, 0x17}, {0x02, 0x80}, {0x03, 0x80},
        {0x14, 0x83}, {0x29, 0x10}, {0x1E, 0x00}};

    for (uint32_t side = 0; side < 2; side++) {
        fresh();
        fake_card_b(side);
        CHECK(b_read(), "B on reader %u: %d", side, memcard()->kind);
        const card_t *c = memcard();
        CHECK(c->side == side && c->id.uid_len == 4 && !memcmp(c->id.uid, fake_b.atqb + 1, 4) &&
                  !memcmp(c->b.atqb, fake_b.atqb, 12) && c->b.has_number && !memcmp(c->b.number, fake_b.number, 8),
              "what was read");
        CHECK(fake_b_requests == side + 1 && fake_b_numbers == 1, "%u REQB, %u serial", fake_b_requests,
              fake_b_numbers);
        CHECK(!cardfile_ext(c) && !fake_logins, "nothing is saved or logged in");
        ended_well("B");
    }
    for (uint32_t i = 0; i < sizeof regs / sizeof regs[0]; i++)
        CHECK(fake_b_regs[regs[i][0]] == regs[i][1], "register %02X is %02X", regs[i][0], fake_b_regs[regs[i][0]]);

    /* REQB answered, the rest not: still a card */
    for (uint32_t v = 0; v < 3; v++) {
        fresh();
        fake_card_b(0);
        fake_b.no_attrib = v == 0;
        fake_b.no_number = v == 1;
        fake_b.number_len = v == 2 ? 9 : 0;
        CHECK(b_read() && !memcard()->b.has_number, "no number %u", v);
        CHECK(fake_b_numbers == (v ? 1u : 0u), "serial reads %u", fake_b_numbers);
        ended_well("B without number");
    }

    /* 11 or 13 bytes are no ATQB */
    for (uint32_t len = 11; len <= 13; len += 2) {
        fresh();
        fake_card_b(0);
        fake_b.atqb_len = len;
        CHECK(run(5000) && reading_end() == END_NOTHING && memcard()->kind == CARD_NONE, "%u bytes", len);
        ended_well("bad ATQB");
    }
}

static void test_b_pass(void)
{
    static const struct {
        read_where_t where;
        uint32_t requests;
    } v[] = {{WHERE_ALL, 2}, {WHERE_BACK, 1}, {WHERE_FRONT, 1}, {WHERE_LF, 0}};

    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t how = 0; how < 2; how++) {
            fresh();
            CHECK((how ? detect(v[i].where) : (reading_read(fake_now, v[i].where), finish_within(5000))) &&
                      reading_end() == END_NOTHING && fake_b_requests == v[i].requests,
                  "no card, where %u: %u REQB", v[i].where, fake_b_requests);
            ended_well("no B");
        }
    }

    /* a Type A card: B is not asked for */
    for (uint32_t side = 0; side < 2; side++) {
        fresh();
        fake_classic(16, side, 4);
        fake_card_b(1 - side);
        CHECK(run(9000) && memcard()->kind == CARD_CLASSIC && !fake_b_requests, "A first");
        ended_well("A before B");
        fresh();
        fake_classic(16, side, 4);
        CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && !fake_b_requests, "A in a detect");
    }

    /* a tag at 125 kHz comes after B */
    fresh();
    fake_card_b(1);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, id1, 5);
    CHECK(detect(WHERE_ALL) && reading_end() == END_FOUND && reading_found_count() == 2 &&
              reading_found(0)->kind == FOUND_14443B && reading_found(0)->side == 1 &&
              reading_found(1)->kind == FOUND_EM4100,
          "B and a tag: %u", reading_found_count());
    ended_well("B and tag");
    CHECK(run(5000) && memcard()->kind == CARD_14443B, "a READ stops at B");

    /* from the list; a random PUPI changes nothing, another side does */
    char type[24], id[2 * ISO_UID_MAX + 1];
    fresh();
    fake_card_b(0);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && memcard()->kind == CARD_NONE, "detected");
    reading_describe(reading_found(0), type, sizeof type, id);
    CHECK(!strcmp(type, "ISO 14443-B") && !strcmp(id, "11223344"), "%s %s", type, id);
    CHECK(reading_found_b(reading_found(0))->has_number, "number in the list");
    fake_b.atqb[1] = 0x99;
    CHECK(reading_read_found(fake_now, 0) && finish_within(5000) && reading_end() == END_CARD &&
              memcard()->id.uid[0] == 0x99,
          "chosen: %d", reading_end());
    ended_well("chosen B");
    CHECK(detect(WHERE_ALL), "again");
    fake_b.side = 1;
    CHECK(reading_read_found(fake_now, 0) && finish_within(5000) && reading_end() == END_NOT_FOUND, "gone");
    ended_well("B gone");

    /* cancelled at every moment */
    for (uint32_t at = 1; at < 200; at += 3) {
        fresh();
        fake_card_b(1);
        reading_read(fake_now, WHERE_ALL);
        for (uint32_t t = 0; t < at; t++)
            step();
        reading_cancel();
        ended_well("B cancelled");
    }
}

/* a card with no Classic sectors */
static void bare(uint8_t atqa0, uint8_t atqa1, uint8_t sak)
{
    fresh();
    fake_classic(16, 0, 4);
    fake_card.sectors = 0;
    fake_card.atqa[0] = atqa0;
    fake_card.atqa[1] = atqa1;
    fake_card.sak = sak;
}

static void named(const char *detected, card_kind_t kind, const char *what)
{
    char type[24], id[2 * ISO_UID_MAX + 1];

    CHECK(detect(WHERE_ALL) && reading_found_count() == 1, "%s: %u found", what, reading_found_count());
    reading_describe(reading_found(0), type, sizeof type, id);
    CHECK(!strcmp(type, detected), "%s: %s", what, type);
    CHECK(run(9000) && memcard()->kind == kind, "%s: kind %d", what, memcard()->kind);
    ended_well(what);
}

static void test_names(void)
{
    bare(0x08, 0x00, 0x20); /* FM1208-09 */
    fake_card.nohalt = true;
    named("CPU card", CARD_OTHER, "FM1208-09");
    CHECK(card_uid_only(memcard()) && !strcmp(TX(card_bare_name(&memcard()->id)), "CPU card"), "CPU");

    bare(0x44, 0x03, 0x20); /* a DESFire */
    named("CPU card", CARD_OTHER, "DESFire");

    bare(0x03, 0x00, 0x08);
    named("SM7 card", CARD_OTHER, "SM7");
    CHECK(card_uid_only(memcard()), "SM7 by UID");

    bare(0x04, 0x00, 0x08);
    named("Mifare 1K", CARD_OTHER, "a plain card without sectors");
    CHECK(!card_uid_only(memcard()), "no UID copy of it");

    fresh();
    fake_classic(16, 0, 4); /* FM1208-10 */
    fake_card.sak = 0x28;
    named("Mifare 1K + CPU", CARD_CLASSIC, "FM1208-10");
    CHECK(mfc_types[memcard()->type].sectors == 16 && !strcmp(TX(card_plus_cpu(&memcard()->id)), " + CPU"),
          "1K + CPU");

    fresh();
    fake_classic(40, 0, 4);
    fake_card.sak = 0x38;
    named("Mifare 4K + CPU", CARD_CLASSIC, "4K + CPU");

    fresh();
    fake_classic(16, 0, 4);
    named("Mifare 1K", CARD_CLASSIC, "1K");
    CHECK(!*card_plus_cpu(&memcard()->id), "plain 1K");

    fresh();
    fake_classic(16, 0, 7);
    fake_card.sectors = 0;
    fake_card.sak = 0;
    fake_ntag(NT_213, 0);
    named("NTAG213", CARD_ULTRALIGHT, "NTAG");
}

void test_kinds(void)
{
    test_b_read();
    test_b_pass();
    test_names();
    unit();
    fake_card_b(0);
    SAYS("detect", "ok");
    app_ms(3000);
    SAYS("found", "1 ISO 14443-B 11223344 back\r\n  atqb 501122334400000000" "0081E1\r\n  number 0123456789ABCDEF\r\n");
    SAYS("read 1", "ok");
    app_ms(3000);
    SAYS("card", "state done\r\ntype ISO 14443-B\r\npupi 11223344\r\natqb 501122334400000000" "0081E1\r\n"
                 "number 0123456789ABCDEF\r\nside back\r\nchanged no");
    SAYS("save", "error an ISO 14443-B card cannot be saved");
    SAYS("write look", "An ISO 14443-B card cannot be copied.");
    SAYS("edit uid 01020304", "error an ISO 14443-B card cannot be edited");
    CHECK(fake_all_off() && !fake_violations, "left on");

    unit();
    fake_classic(16, 0, 4);
    fake_card.sectors = 0;
    fake_card.atqa[0] = 0x08;
    fake_card.sak = 0x20;
    SAYS("read", "ok");
    app_ms(5000);
    SAYS("card", "state done\r\ntype CPU card\r\nuid 04A1B2C3\r\natqa 0800\r\nsak 20");

    unit();
    fake_classic(16, 0, 4);
    fake_card.sak = 0x28;
    SAYS("read", "ok");
    app_ms(9000);
    SAYS("card", "type Mifare Classic 1K + CPU\r\nuid 04A1B2C3");
}

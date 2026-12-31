/* SPDX-License-Identifier: MIT */
/* The read commands and several cards. */
#include "read_test.h"

void test_commands(void)
{
    unit();
    SAYS("card", "state none\r\nfile none\r\nok");
    SAYS("card keys", "error no Mifare Classic card");
    SAYS("card data", "error no Mifare Classic card");
    SAYS("card more", "error");
    SAYS("read now", "error");
    SAYS("read stop", "ok");
    fake_classic(16, 0, 4);
    fake_sector(2, secret_a, hidden_b, secret_b);
    SAYS("read", "ok");
    SAYS("card", "state searching");
    SAYS("readers", "error busy");
    SAYS("lf", "error busy");
    app_ms(10000);
    SAYS("card", "state done\r\ntype Mifare Classic 1K\r\nuid 04A1B2C3\r\natqa 0400\r\nsak 08\r\nside back");
    SAYS("card", "sectors 15 of 16 read\r\nkeys 15 of 32 found\r\nkey B readable 15\r\nchanged no\r\nfile none\r\nok");
    SAYS("card keys", "0 FFFFFFFFFFFF - FF0780");
    CHECK(strstr(out, "\r\n2 - - -\r\n") && lines_of(out) == 17, "keys: %s", out);
    SAYS("card data", "\r\n8 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??\r\n");
    CHECK(lines_of(out) == 65 && strstr(out, "3 FF FF FF FF FF FF FF 07 80 69 FF FF FF FF FF FF\r\n"), "data: %u",
          lines_of(out));

    fake_classic(40, 0, 4);
    SAYS("read", "ok");
    app_ms(20000);
    say("card data");
    CHECK(lines_of(out) == 257, "4K data: %u", lines_of(out));

    fake_card.present = false;
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, id1, 5);
    SAYS("read", "ok");
    app_ms(3000);
    SAYS("card", "state done\r\ntype EM4100\r\nid 1234567890\r\ndecimal 0878082192\r\nnumber 086,30864\r\n"
                 "answers 125-125\r\nmade_for 125\r\nperiods 64\r\nchanged no\r\nfile none\r\nok");

    fake_tag.present = false;
    SAYS("read", "ok");
    app_ms(300);
    SAYS("read stop", "ok");
    CHECK(fake_all_off(), "stopped");

    say("readers");
    CHECK(!strcmp(out, "reader 1 version A1 A1 A1 fifo ok card mode no\r\nreader 2 version A1 A1 A1 fifo ok\r\nok\r\n"), "%s", out);
    CHECK(fake_all_off(), "after readers");
    fake_chip_missing[1] = true;
    SAYS("readers", "reader 2 version FF FF FF fifo failed");

    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true};
    memcpy(fake_tag.id, id1, 5);
    say("lf");
    CHECK(strstr(out, "edges ") && strstr(out, " us ") && strstr(out, "lost 0") && strstr(out, "\r\nok\r\n"), "%s", out);
    CHECK(strstr(out, "512 us ") && strstr(out, "1024 us "), "distances of 1 and 2 bits: %s", out);
    CHECK(fake_all_off() && !fake_violations, "after lf");

    /* a job and reading keep each other out */
    CHECK(ends_with_ok(say("read")), "read");
    CHECK(reading_active(), "reading");
    say("off");
    CHECK(!reading_active() && fake_all_off(), "switching off ends it");
    app_ms(1000);
    CHECK(fake_offs == 1 && fake_all_off(), "off");

    unit();
    SAYS("read", "ok");
    app_ms(100);
    SAYS("recovery", "ok");
    CHECK(fake_all_off(), "recovery");
    SAYS("read", "error busy");
    unit();
    SAYS("read", "ok");
    app_ms(100);
    SAYS("reboot", "ok");
    CHECK(fake_all_off(), "reboot");
    unit();
    SAYS("read", "ok");
    app_ms(100);
    SAYS("setup ok", "ok");
    CHECK(!reading_active() && fake_all_off(), "setup");
    SAYS("read", "error busy");
    SAYS("readers", "error busy");

    /* a pass without a card ends by itself; then the screen times run */
    unit();
    fake_usb = false;
    SAYS("set off 60", "ok");
    SAYS("set dim 15", "ok");
    SAYS("read", "ok");
    app_ms(2000);
    CHECK(!reading_active() && fake_all_off(), "one pass");
    SAYS("found", "state done\r\npass nothing\r\nok");
    app_ms(16000);
    SAYS("info", "screen dim");
    uint32_t sent = fake_exchanges;
    app_ms(30000);
    CHECK(fake_exchanges == sent && fake_all_off(), "something runs by itself");
}

/* ---- several cards ---- */

bool detect(read_where_t where)
{
    reading_detect(fake_now, where);
    return finish_within(3000);
}

static int entry_of(const uint8_t *uid, uint32_t uid_len, uint32_t side)
{
    for (uint32_t i = 0; i < reading_found_count(); i++) {
        const read_found_t *f = reading_found(i);
        if (f->kind == FOUND_CARD && f->side == side && f->id.uid_len == uid_len && !memcmp(f->id.uid, uid, uid_len))
            return (int)i;
    }
    return -1;
}

static uint32_t several(void)
{
    uint32_t n = 0;

    for (uint32_t i = 0; i < reading_found_count(); i++)
        n += reading_found(i)->kind == FOUND_SEVERAL;
    return n;
}

void random_uid(uint32_t *seed, uint8_t *uid, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        *seed = *seed * 1103515245u + 12345u;
        uid[i] = (uint8_t)(*seed >> 16);
    }
    if (uid[0] == 0x88)
        uid[0] = 0x08;
}

void test_detect(void)
{
    static const uint8_t a4[4] = {0x11, 0x22, 0x33, 0x44}, b4[4] = {0x11, 0x22, 0x33, 0xC4},
                         c4[4] = {0x91, 0x22, 0x33, 0x44}, d7[7] = {0x04, 1, 2, 3, 4, 5, 6},
                         e7[7] = {0x04, 1, 2, 3, 4, 5, 0x86}, f10[10] = {0x04, 9, 8, 7, 6, 5, 4, 3, 2, 1};

    fresh();
    CHECK(detect(WHERE_ALL) && reading_end() == END_NOTHING && !reading_found_count(), "none");
    CHECK(fake_now - 1000 <= READ_PASS_MS, "a pass takes %u ms", fake_now - 1000);
    ended_well("detect none");

    fresh();
    fake_classic(16, 0, 4);
    CHECK(detect(WHERE_ALL) && reading_end() == END_FOUND && reading_found_count() == 1 &&
              entry_of(fake_card.uid, 4, 0) == 0 && memcard()->kind == CARD_NONE,
          "one: %u", reading_found_count());
    CHECK(!fake_logins, "a detect logs in");
    ended_well("detect one");

    /* two that share their first bits, at every depth */
    for (uint32_t bit = 0; bit < 32; bit++) {
        uint8_t u[4] = {0x5A, 0x3C, 0x7E, 0x11}, w[4];
        memcpy(w, u, 4);
        w[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        fresh();
        fake_add(0, 0, u, 4);
        fake_add(1, 0, w, 4);
        CHECK(detect(WHERE_BACK) && reading_found_count() == 2 && entry_of(u, 4, 0) >= 0 && entry_of(w, 4, 0) >= 0 &&
                  !several() && fake_collisions,
              "differ in bit %u: %u entries", bit, reading_found_count());
        ended_well("two");
    }

    fresh();
    fake_add(0, 1, a4, 4);
    fake_add(1, 1, d7, 7);
    fake_add(2, 1, e7, 7);
    fake_add(3, 1, f10, 10);
    fake_add(4, 1, b4, 4);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 5 && !several() && entry_of(a4, 4, 1) >= 0 &&
              entry_of(b4, 4, 1) >= 0 && entry_of(d7, 7, 1) >= 0 && entry_of(e7, 7, 1) >= 0 && entry_of(f10, 10, 1) >= 0,
          "lengths together: %u", reading_found_count());
    ended_well("mixed lengths");

    /* nine: eight are listed, whatever their UIDs */
    for (uint32_t round = 0; round < 200; round++) {
        uint32_t seed = round * 7919u + 1, n = 2 + round % 8;
        uint8_t uid[9][7], len[9];
        fresh();
        for (uint32_t i = 0; i < n; i++) {
            len[i] = (round + i) % 3 ? 4 : 7;
            random_uid(&seed, uid[i], len[i]);
            if (len[i] == 7)
                uid[i][0] = 0x04;
            fake_add(i, round & 1, uid[i], len[i]);
        }
        CHECK(detect(WHERE_ALL), "no end");
        uint32_t have = 0;
        for (uint32_t i = 0; i < n; i++)
            have += entry_of(uid[i], len[i], round & 1) >= 0;
        uint32_t want = n < READ_FOUND_MAX ? n : READ_FOUND_MAX;
        CHECK(reading_found_count() == want && have == want && !several(), "%u cards, round %u: %u of %u", n, round,
              have, reading_found_count());
        ended_well("many");
        if (failures > 10)
            return;
    }

    /* 9 cards over both readers, and the tag */
    fresh();
    for (uint32_t i = 0; i < 9; i++) {
        uint8_t u[4] = {(uint8_t)(i * 29 + 1), 2, 3, 4};
        fake_add(i, i < 5 ? 0 : 1, u, 4);
    }
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, id1, 5);
    CHECK(detect(WHERE_ALL) && reading_found_count() == READ_FOUND_MAX, "at most eight: %u", reading_found_count());
    ended_well("nine");

    /* one card seen by both readers is listed for each side */
    fresh();
    fake_add(0, 0, a4, 4);
    fake_add(1, 1, a4, 4);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, id1, 5);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 3 && entry_of(a4, 4, 0) == 0 && entry_of(a4, 4, 1) == 1 &&
              reading_found(2)->kind == FOUND_EM4100 && !memcmp(reading_found(2)->em_id, id1, 5),
          "both sides: %u", reading_found_count());
    CHECK(detect(WHERE_BACK) && reading_found_count() == 1, "back only");
    CHECK(detect(WHERE_FRONT) && reading_found_count() == 1 && reading_found(0)->side == 1, "front only");
    CHECK(detect(WHERE_LF) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_EM4100, "lf only");
    ended_well("where");

    /* the same UID twice cannot be told apart: one entry, or one card */
    fresh();
    fake_add(0, 0, a4, 4);
    fake_add(1, 0, a4, 4);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1, "twins: %u", reading_found_count());
    ended_well("twins");

    /* same UID, another SAK: the answers collide */
    fresh();
    fake_add(0, 0, a4, 4);
    fake_add(1, 0, a4, 4);
    fake_others[1].sak = 0x18;
    fake_add(2, 0, c4, 4);
    CHECK(detect(WHERE_ALL) && several() == 1, "not separable: %u of %u", several(), reading_found_count());
    for (uint32_t i = 0; i < reading_found_count(); i++) {
        if (reading_found(i)->kind == FOUND_SEVERAL)
            CHECK(!reading_read_found(fake_now, i), "several cannot be read");
    }
    ended_well("twins");

    /* noise that looks like collisions, with and without a card */
    for (uint32_t with = 0; with < 2; with++) {
        fresh();
        if (with)
            fake_classic(16, 0, 4);
        fake_add(0, 0, a4, 4); /* something has to answer REQA */
        fake_noise = true;
        uint32_t sent = fake_exchanges;
        CHECK(detect(WHERE_ALL) && fake_now - 1000 <= READ_PASS_MS + 100, "noise: %u ms", fake_now - 1000);
        CHECK(fake_exchanges - sent < 200 && several() <= 1, "noise: %u exchanges", fake_exchanges - sent);
        ended_well("noise");
    }

    /* a card leaves at every step of a detect */
    fresh();
    fake_classic(16, 0, 4);
    fake_add(0, 0, c4, 4);
    detect(WHERE_ALL);
    uint32_t total = fake_exchanges;
    for (uint32_t at = 0; at < total; at++) {
        fresh();
        fake_classic(16, 0, 4);
        fake_add(0, 0, c4, 4);
        fake_remove_after = (int)at;
        CHECK(detect(WHERE_ALL), "gone at %u", at);
        CHECK(entry_of(c4, 4, 0) >= 0 && reading_found_count() <= 3, "the other stays, at %u: %u", at,
              reading_found_count());
        ended_well("leaves");
    }

    /* cascade tag without end */
    fresh();
    static const uint8_t many88[10] = {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88};
    fake_add(0, 0, many88, 10);
    CHECK(detect(WHERE_ALL), "88");
    ended_well("88");

    /* a read with two on one reader lists them instead */
    fresh();
    fake_classic(16, 0, 4);
    fake_add(0, 0, c4, 4);
    CHECK(run(3000) && reading_detecting() && reading_end() == END_FOUND && reading_found_count() == 2 &&
              memcard()->kind == CARD_NONE && !fake_logins,
          "read of two: %u", reading_found_count());
    ended_well("read two");

    /* the chosen one is read with the other beside it */
    int i = entry_of(fake_card.uid, 4, 0);
    CHECK(i >= 0 && reading_read_found(fake_now, (uint32_t)i) && finish_within(30000), "chosen");
    CHECK(reading_end() == END_CARD && memcard()->kind == CARD_CLASSIC && mfc_sectors_read(memcard()) == 16 &&
              !memcmp(memcard()->id.uid, fake_card.uid, 4) && reading_found_count() == 2,
          "read beside another: %d", reading_end());
    ended_well("chosen");

    /* and it is gone meanwhile */
    fake_card.present = false;
    uint32_t gen = memcard_generation();
    CHECK(reading_read_found(fake_now, (uint32_t)i) && finish_within(3000) && reading_end() == END_NOT_FOUND &&
              memcard_generation() == gen,
          "not found: %d", reading_end());
    ended_well("gone");
    CHECK(!reading_read_found(fake_now, 8), "no such entry");

    /* a tag from the list */
    fresh();
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, id1, 5);
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1, "tag listed");
    CHECK(reading_read_found(fake_now, 0) && finish_within(3000) && reading_end() == END_CARD &&
              memcard()->kind == CARD_EM4100,
          "tag read: %d", reading_end());
    memcpy(fake_tag.id, id2, 5);
    CHECK(reading_read_found(fake_now, 0) && finish_within(3000) && reading_end() == END_NOT_FOUND &&
              !memcmp(memcard()->em_id, id1, 5),
          "another tag");
    ended_well("tag from list");
}

/* a full list: every entry of it can still be read */
static void test_full_list(void)
{
    fresh();
    for (uint32_t i = 0; i < READ_FOUND_MAX; i++) {
        uint8_t u[4] = {(uint8_t)(i * 29 + 1), 2, 3, 4};
        fake_add(i, i < READ_FOUND_MAX / 2 ? 0 : 1, u, 4);
    }
    CHECK(detect(WHERE_ALL) && reading_found_count() == READ_FOUND_MAX, "full: %u", reading_found_count());
    for (uint32_t i = 0; i < READ_FOUND_MAX; i++) {
        read_found_t f = *reading_found(i);
        CHECK(reading_read_found(fake_now, i) && finish_within(30000) && reading_end() == END_CARD &&
                  !memcmp(memcard()->id.uid, f.id.uid, 4) && memcard()->side == f.side,
              "entry %u of a full list: %d", (unsigned)i, reading_end());
    }
    ended_well("full list");
}

void test_detect_commands(void)
{
    test_full_list();
    static const uint8_t c4[4] = {0x91, 0x22, 0x33, 0x44};

    unit();
    SAYS("found", "state done\r\npass none\r\nok");
    SAYS("detect sideways", "error");
    SAYS("read 0", "error");
    SAYS("read 1", "error no such card");
    fake_classic(16, 0, 4);
    fake_add(0, 0, c4, 4);
    SAYS("detect", "ok");
    SAYS("found", "state looking");
    app_ms(2000);
    SAYS("found", "state done\r\npass found\r\n1 Mifare 1K ");
    CHECK(strstr(out, "Mifare 1K 04A1B2C3 back") && strstr(out, "Mifare 1K 91223344 back"), "%s", out);
    const char *at = strstr(out, " Mifare 1K 04A1B2C3");
    char line[16];
    snprintf(line, sizeof line, "read %c", at[-1]);
    SAYS(line, "ok");
    app_ms(10000);
    SAYS("card", "uid 04A1B2C3");
    SAYS("detect front", "ok");
    app_ms(2000);
    SAYS("found", "pass nothing");
    SAYS("card", "uid 04A1B2C3");

    /* a changed card is not thrown away unasked */
    fake_others[0].present = false;
    SAYS("edit key 0 a A0A1A2A3A4A5", "ok");
    SAYS("card", "changed yes");
    SAYS("read", "error the card in memory is changed");
    SAYS("read ok", "ok");
    app_ms(10000);
    SAYS("card", "changed no");
}

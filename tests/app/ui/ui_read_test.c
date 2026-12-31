/* SPDX-License-Identifier: MIT */
/* UI: the card page with what was read, 125 kHz tags. */
#include "ui_test.h"
#include "fake_text.h"

/* ---- reading a card ---- */

void test_read_pages(void)
{
    static const uint8_t other[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, hidden_b[3] = {0x78, 0x77, 0x88},
                         second[4] = {0x91, 0x22, 0x33, 0x44};

    unit(true, true, 3900);
    open_page("home");
    press("OK"); /* the tile only opens */
    CHECK(page_is("card") && !reading_active() && shows("Press DETECT or READ.") && shows("Low freq. tags") &&
              shows("< everywhere >") && shows("EDIT new    BACK"),
          "tile: %s", out);
    shot("card_empty");
    press("RIGHT");
    CHECK(shows("< back >"), "where: %s", out);
    press("RIGHT");
    CHECK(shows("< front >"), "where: %s", out);
    press("RIGHT");
    CHECK(shows("< low freq. >"), "where: %s", out);
    press("BACK");
    open_page("card");
    CHECK(shows("< low freq. >"), "kept: %s", out);
    press("LEFT");
    press("LEFT");
    press("LEFT");
    CHECK(shows("< everywhere >"), "around: %s", out);
    press("WRITE");
    CHECK(page_is("card") && shows("no card in memory") && fake_all_off(), "write: %s", out);
    press("SIMULATE");
    CHECK(page_is("simulate") && shows("Read a card first, or make a new one with EDIT.") && fake_all_off(),
          "simulate: %s", out);
    press("BACK");
    CHECK(page_is("card"), "back from simulate: %s", ui_page());
    press("OK");
    CHECK(page_is("card"), "no menu without a card");

    press("READ");
    CHECK(reading_active() && shows("Hold the card") && shows("BACK cancel"), "READ: %s", out);
    shot("card_searching");
    wait_s(5);
    CHECK(!reading_active() && fake_all_off() && shows("No card found."), "one pass: %s", out);
    shot("card_nothing");
    uint32_t sent = fake_exchanges;
    wait_s(20);
    CHECK(fake_exchanges == sent, "no polling");

    fake_classic(40, 0, 7);
    fake_sector(2, other, hidden_b, other);
    press("READ");
    for (int i = 0; i < 1000 && reading_state() != READ_READING; i++)
        run_ms(10);
    run_ms(300);
    CHECK(shows("Mifare Classic 4K") && shows("UID 04 A1 B2 C3 D4 E5 F6") && shows("%"), "reading: %s", out);
    shot("card_reading");
    fake_card.present = false;
    run_ms(500);
    CHECK(shows("Put the card back."), "lost: %s", out);
    shot("card_lost");
    fake_card.present = true;
    run_ms(40000);
    CHECK(reading_state() == READ_DONE && shows("Sectors read: 39 of 40") && shows("Keys known: 78 of 80") &&
              !shows("readable") && shows("Side: back") && shows("OK menu    EDIT    BACK") && !shows("changed"),
          "result: %s", out);
    shot("card_classic");
    press("OK");
    CHECK(page_is("card_menu") && shows("* Save") && shows("Show keys") && !shows("Rename") && !shows("Delete"),
          "menu: %s", out);
    shot("card_menu");
    press("DOWN");
    press("OK");
    CHECK(page_is("card_keys") && shows("* 0 A: FFFFFFFFFFFF") && shows("0 B: data FFFFFFFFFFFF"), "keys: %s", out);
    shot("card_keys");
    for (int i = 0; i < 4; i++)
        press("DOWN");
    CHECK(shows("* 2 A: unknown") && shows("2 B: unknown"), "unknown keys: %s", out);
    shot("card_keys_unknown");
    press("BACK");
    CHECK(page_is("card") && !reading_active() && shows("Sectors read"), "back to the result: %s", out);
    press("BACK");
    CHECK(page_is("home"), "and to the menu");

    /* removed for good */
    unit(true, true, 3900);
    fake_classic(16, 1, 4);
    fake_remove_after = 60;
    press("READ");
    wait_s(10);
    CHECK(reading_state() == READ_REMOVED && shows("Card removed.") && shows("Side: front"), "removed: %s", out);
    shot("card_removed");

    /* an NTAG213 */
    unit(true, true, 3900);
    fake_ntag(NT_213, 0);
    {
        static const uint8_t ndef[] = {0x03, 0x14, 0xD1, 0x01, 0x10, 'U', 0x04, 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'o', 'r', 'g', '/', 'a', 'b', 'c', 0xFE};
        memcpy(fake_nt_page(4), ndef, sizeof ndef);
    }
    press("READ");
    wait_s(30);
    CHECK(shows("NTAG213") && shows("Pages read: 43 of 45") && shows("Password: none") &&
              shows("Link: https://example"),
          "ntag: %s", out);
    shot("card_ntag");
    press("EDIT");
    CHECK(page_is("edit") && shows("* UID: 04112233445566") && shows("Page 4: 0314D101"), "ntag edit: %s", out);
    shot("edit_ntag");
    press("OK");
    CHECK(page_is("edit_value") && shows("the UID is not changed"), "ntag uid: %s", out);
    shot("edit_ntag_uid");
    press("BACK");
    press("BACK");
    fake_card.uid[6] = 0x77;
    fake_may_write = true; /* the wake-up of the look */
    press("WRITE");
    wait_s(30);
    CHECK(page_is("write") && shows("Data only, the UID stays"), "ntag write: %s", out);
    shot("write_ntag");
    press("DOWN");
    shot("write_ntag_more");
    press("BACK");

    unit(true, true, 3900);
    fake_classic(16, 0, 7);
    fake_card.sectors = 0;
    fake_card.sak = 0;
    press("READ");
    wait_s(3);
    CHECK(shows("Type not supported yet.") && shows("ATQA 44 00") && shows("SAK 00"), "other: %s", out);
    shot("card_other");
    press("EDIT");
    CHECK(page_is("edit") && shows("* UID:") && !shows("SAK") && !shows("ATQA"), "edit other: %s", out);
    press("DOWN"); /* the only row */
    CHECK(shows("* UID:"), "one row: %s", out);
    press("BACK");
    press("OK");
    CHECK(shows("* Save") && !shows("Show keys"), "it can be saved: %s", out);
    press("OK");
    CHECK(page_is("card_name"), "name: %s", ui_page());
    press("BACK");
    CHECK(page_is("card"), "back: %s", ui_page());

    /* ISO 14443-B: found, shown, neither saved nor edited nor written */
    unit(true, true, 3900);
    fake_card_b(0);
    open_page("home");
    press("DETECT");
    wait_s(5);
    CHECK(page_is("detect") && shows("14443B 11223344: back"), "found B: %s", out);
    shot("detect_b");
    press("OK");
    wait_s(5);
    CHECK(page_is("card") && shows("ISO 14443-B") && shows("PUPI 11 22 33 44") && shows("50 11 22 33 44 00") &&
              shows("00 00 00 00 81 E1") && shows("ID card number") && shows("01 23 45 67 89 AB CD EF"),
          "B: %s", out);
    shot("card_b");
    CHECK(strstr(say("texts"), "01 23 45 67 89 AB CD EF") != NULL, "texts");
    press("EDIT");
    CHECK(page_is("card") && shows("An ISO 14443-B card cannot be edited."), "edit B: %s", out);
    press("WRITE");
    CHECK(page_is("card") && shows("An ISO 14443-B card cannot be copied."), "write B: %s", out);
    shot("card_b_write");
    press("OK");
    CHECK(page_is("card_menu") && shows("An ISO 14443-B card cannot be saved."), "menu B: %s", out);
    shot("card_b_menu");

    /* a CPU card, and a Classic with a CPU part */
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    fake_card.sectors = 0;
    fake_card.atqa[0] = 0x08;
    fake_card.sak = 0x20;
    press("READ");
    wait_s(5);
    CHECK(page_is("card") && shows("CPU card") && shows("ATQA 08 00") && shows("SAK 20") &&
              shows("Only the UID can be copied."),
          "CPU: %s", out);
    shot("card_cpu");
    /* saved as UID, ATQA and SAK, and written from the file */
    press("OK");
    press("OK");
    CHECK(page_is("card_name") && shows("CPU 04A1B2C3"), "name: %s", out);
    press("OK");
    wait_s(8);
    open_page("saved");
    wait_s(3);
    press("OK");
    wait_s(8);
    CHECK(page_is("card") && shows("CPU card") && shows("UID 04 A1 B2 C3") && shows("ATQA 08 00") && shows("SAK 20") &&
              !shows("Side:") && memcard()->kind == CARD_OTHER && !memcard_from_reader(),
          "loaded CPU: %s", out);
    fake_classic(16, 0, 4);
    fake_card.uid[0] = 0x08; /* another than the card's */
    fake_card.gen1a = true;
    fake_may_write = true;
    fake_plan[0] = 1;
    press("WRITE");
    wait_s(30);
    CHECK(page_is("write") && shows("Only the UID is copied"), "CPU write: %s", out);
    shot("write_cpu");
    press("BACK");
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    fake_card.sak = 0x28;
    open_page("home");
    press("DETECT");
    wait_s(5);
    CHECK(shows("1K+CPU 04A1B2C3: back"), "found + CPU: %s", out);
    shot("detect_cpu");
    press("OK");
    wait_s(40);
    CHECK(page_is("card") && shows("Mifare Classic 1K + CPU"), "1K + CPU: %s", out);
    shot("card_1k_cpu");

    /* detect, with two cards on one reader and a tag */
    unit(true, true, 3900);
    open_page("home");
    press("DETECT");
    CHECK(page_is("detect") && reading_active() && shows("Looking..."), "detect: %s", out);
    shot("detect_looking");
    wait_s(5);
    CHECK(shows("No card found.") && fake_all_off(), "nothing: %s", out);
    shot("detect_nothing");
    fake_classic(16, 0, 4);
    fake_add(0, 0, second, 4);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
    press("DETECT");
    wait_s(2);
    CHECK(shows("1K 04A1B2C3: back") && shows("1K 91223344: back") && shows("EM 1234567890: back") &&
              memcard()->kind == CARD_NONE,
          "found: %s", out);
    shot("detect");
    press("READ");
    CHECK(page_is("card"), "read the marked one: %s", ui_page());
    wait_s(10);
    CHECK(memcard()->kind != CARD_NONE && reading_end() == END_CARD, "read: %s", out);
    press("BACK");
    CHECK(page_is("home"), "menu");

    /* a READ that meets two lists them */
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    fake_add(0, 0, second, 4);
    press("READ");
    wait_s(3);
    CHECK(page_is("detect") && shows("04A1B2C3") && shows("91223344") && memcard()->kind == CARD_NONE,
          "two: %s %s", ui_page(), out);
    press("DOWN");
    press("OK");
    wait_s(40);
    CHECK(page_is("card") && shows("Mifare Classic 1K"), "chosen: %s", out);
    fake_card.present = false;
    fake_others[0].present = false;
    press("DETECT");
    wait_s(5);
    CHECK(shows("No card found."), "gone: %s", out);
    press("BACK");
    CHECK(page_is("card") && shows("Mifare Classic 1K"), "the card stays: %s", out);

    /* and one that is gone when chosen */
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    press("DETECT");
    wait_s(5);
    fake_card.present = false;
    press("OK");
    wait_s(5);
    CHECK(page_is("card") && shows("Card not found."), "not found: %s", out);
    shot("card_not_found");

    /* noise: one entry that cannot be read */
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    fake_noise = true;
    press("DETECT");
    wait_s(5);
    CHECK(shows("Several cards"), "several: %s", out);
    shot("detect_several");
    press("OK");
    CHECK(page_is("detect") && shows("Take one card away."), "refused: %s", out);
    shot("detect_take_away");

    unit(true, true, 3900);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
    press("READ");
    wait_s(3);
    CHECK(shows("ID 12 34 56 78 90") && shows("Decimal 0878082192") && shows("Number 086,30864") &&
              shows("Answers at 125 kHz, probably made for 125 kHz") && shows("64 periods per bit"),
          "tag: %s", out);
    shot("card_em4100");

    /* a tag that answers up to 250 kHz */
    unit(true, true, 3900);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .at175 = true, .at250 = true, .late_us = 22};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
    press("READ");
    wait_s(5);
    CHECK(shows("Answers at 125 to 250 kHz, made for 125 to 250 kHz"), "range: %s", out);
    CHECK(strstr(say("card"), "answers 125-250\r\nmade_for 125-250\r\n") != NULL, "card: %s", out);
    shot("card_em4100_range");

    /* a changed card: ask before reading another */
    press("EDIT");
    press("OK");
    press("UP");
    press("OK");
    press("BACK");
    CHECK(page_is("card") && shows("changed"), "changed: %s", out);
    shot("card_changed");
    press("READ");
    CHECK(shows("Read another one?") && !reading_active(), "ask: %s", out);
    shot("card_ask_read");
    press("BACK");
    CHECK(page_is("card") && shows("ID 22 34 56 78 90") && !reading_active(), "kept: %s", out);
    press("READ");
    press("OK"); /* at once */
    CHECK(shows("Read another one?") && !reading_active(), "double press: %s", out);
    run_ms(600);
    press("OK");
    wait_s(3);
    CHECK(shows("ID 12 34 56 78 90") && !shows("changed"), "read: %s", out);

    /* a Gen1a copy with unknown keys: read through the backdoor */
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    fake_card.gen1a = true;
    fake_sector(3, other, hidden_b, other);
    fake_sector(9, other, hidden_b, other);
    press("READ");
    wait_s(40);
    CHECK(shows("Sectors read: 16 of 16") && shows("Keys known: 32 of 32") && shows("Gen1a: read without keys") &&
              shows("Sectors 3 9"),
          "gen1a: %s", out);
    shot("card_gen1a");

    /* a Fudan card whose keys are not known: read with the chip maker's key, and what WRITE says */
    static const uint8_t mark[11] = {0x08, 0x04, 0x00, 0x04, 1, 2, 3, 4, 5, 6, 0x90};
    static const uint8_t maker[6] = {0xA3, 0x96, 0xEF, 0xA4, 0xE2, 0x4F};
    unit(true, true, 3900);
    fake_classic(16, 0, 4);
    memcpy(fake_card.data, fake_card.uid, 4);
    memcpy(fake_card.data + 5, mark, sizeof mark);
    fake_card.data[4] = (uint8_t)(fake_card.uid[0] ^ fake_card.uid[1] ^ fake_card.uid[2] ^ fake_card.uid[3]);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, other, hidden_b, other);
    fake_card.maker = true;
    memcpy(fake_card.maker_key, maker, 6);
    press("READ");
    run_ms(60000);
    CHECK(shows("Sectors read: 16 of 16") && shows("Keys known: 0 of 32") && shows("Chip: FM11RF08S") &&
              shows("Maker's key read 16 sectors") && shows("Keys unknown: 16 sectors") && shows("EDIT    BACK"),
          "Fudan: %s", out);
    shot("card_maker");
    CHECK(strstr(say("card"), "chip FM11RF08S\r\nmaker key sectors 0-15\r\nmaker key sectors without keys 16\r\n"),
          "card: %s", out);
    fake_classic(16, 0, 4);
    fake_may_write = true; /* the Gen1a wake-up of the look */
    fake_card.uid[3] ^= 0x10;
    memcpy(fake_card.data, fake_card.uid, 4);
    fake_card.data[4] = (uint8_t)(fake_card.uid[0] ^ fake_card.uid[1] ^ fake_card.uid[2] ^ fake_card.uid[3]);
    press("WRITE");
    run_ms(60000);
    CHECK(page_is("write") && shows("keys unknown") && shows("The blank keeps its keys"), "write: %s", out);
    shot("write_maker");
    CHECK(!fake_violations && !fake_writes, "%u violations", fake_violations);

    /* leaving the page by command ends the pass */
    unit(true, true, 3900);
    CHECK(ok_answer(say("read")) && page_is("card") && reading_active(), "command: %s", out);
    open_page("about");
    CHECK(!reading_active() && fake_all_off(), "left");
    CHECK(!fake_violations, "%u violations", fake_violations);
}

/* nothing goes to a reader without a key or a command, on any page */
void test_nothing_runs(void)
{
    unit(true, true, 3900); /* on a PC it stays on */
    fake_classic(16, 0, 4);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
    uint32_t sent = fake_exchanges;
    for (uint32_t i = 0; i < ui_pages(); i++) {
        if (!strcmp(ui_page_id(i), "power") || !strcmp(ui_page_id(i), "recovery"))
            continue;
        open_page(ui_page_id(i));
        wait_s(60);
        CHECK(fake_exchanges == sent && fake_all_off() && !reading_active(), "something runs on %s", ui_page_id(i));
        open_page("home");
    }
    CHECK(!fake_offs, "switched off meanwhile");
}

/* ---- a 125 kHz tag without a number ---- */

void test_no_number_pages(void)
{
    static const char *const texts[2] = {"125 kHz tag without a number, probably blank.",
                                         "125 kHz tag, format unknown."};
    static const char *const rows[2] = {"Blank tag?: back", "Unknown tag: back"};
    uint32_t sounds;
    bool played;

    for (uint32_t kind = 0; kind < 2; kind++) {
        unit(true, true, 3900);
        fake_tag = (fake_tag_t){.present = true, .periods = 32, .at125 = true, .late_us = 22,
                                .other = (uint8_t)(kind + 1)};
        open_page("home");
        press("DETECT");
        wait_s(3);
        CHECK(shows(rows[kind]) && !strcmp(sound_last(&sounds, &played), "good"),
              "row: %s", out);
        shot(kind ? "detect_unknown_tag" : "detect_blank_tag");
        press("OK");
        wait_s(3);
        CHECK(page_is("card") && shows(texts[kind]) && shows("Press DETECT or READ.") &&
                  !strcmp(sound_last(&sounds, &played), "bad"),
              "chosen: %s", out);
        shot(kind ? "card_unknown_tag" : "card_blank_tag");
        press("READ");
        wait_s(3);
        CHECK(shows(texts[kind]) && memcard()->kind == CARD_NONE, "read: %s", out);
    }

    /* a changed card stays, and choosing the tag asks nothing */
    unit(true, true, 3900);
    open_page("edit");
    press("OK");
    press("BACK");
    fake_tag = (fake_tag_t){.present = true, .periods = 32, .at125 = true, .late_us = 22, .other = 1};
    press("DETECT");
    wait_s(3);
    press("OK");
    wait_s(3);
    CHECK(shows(texts[0]) && shows("Mifare Classic 1K") && shows("changed") && !shows("Read another"), "kept: %s",
          out);
    shot("card_blank_tag_kept");
}

/* an ID8265 is chosen on the page; an SID card and its pages */
void test_lfx_pages(void)
{
    unit(true, true, 3900);
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22, .id82 = true};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
    fake_may_write = true;
    say("edit new em4100 ok");
    open_page("card");
    press("WRITE");
    wait_s(6);
    CHECK(page_is("write") && shows("RIGHT"), "%s", out);
    press("RIGHT");
    CHECK(shows("ID8265 or ID8210") && shows("Overwrites a real Hitag mu.") && !shows("DOWN more"), "%s", out);
    shot("write_id82");
    press("LEFT");
    CHECK(shows("125 kHz tag"), "%s", out);
    press("RIGHT");
    press("OK");
    wait_s(10);
    CHECK(shows("Copy complete."), "%s", out);
    shot("write_id82_done");

    unit(true, true, 3900);
    say("edit new sid ok");
    open_page("card");
    CHECK(shows("SID") && shows("01 23 45 67"), "%s", out);
    shot("card_sid");
    press("EDIT");
    CHECK(page_is("edit") && shows("Bytes") && shows("Periods") && shows("Block 1"), "%s", out);
    shot("edit_sid");
    CHECK(shows("01234567"), "%s", out);
    press("DOWN");
    press("DOWN");
    press("OK");
    CHECK(page_is("edit_value"), "%s", out);
    press("UP");
    press("OK");
    CHECK(page_is("edit") && shows("11234567"), "%s", out);
    open_page("card");
    press("SIMULATE");
    CHECK(page_is("simulate") && shows("SID") && shows("125 kHz"), "%s", out);
    shot("simulate_sid");
}

void test_t55_pages(void)
{
    uint32_t sounds;
    bool played;

    for (uint32_t k = 0; k < 3; k++) {
        unit(true, true, 3900);
        fake_tag = (fake_tag_t){.present = true, .periods = k == 1 ? 64 : 32, .at125 = true, .late_us = 22, .t55 = true};
        fake_tag.page0[0] = k == 1 ? 0x00148048u : k == 2 ? 0x000880E8u ^ 0x200u : 0x000880E8u;
        fake_tag.page0[1] = fake_tag.page0[2] = k == 1 ? 0x12345678u : 0;
        fake_tag.page1[1] = 0xE0158A46u;
        fake_tag.page1[2] = 0x9C32D2A7u;
        open_page("home");
        press("DETECT");
        run_ms(2000);
        CHECK(shows("T5577: back") && !strcmp(sound_last(&sounds, &played), "good"), "row: %s", out);
        if (!k)
            shot("detect_t5577");
        press("OK");
        run_ms(3000);
        CHECK(page_is("card") && shows("T5577") && shows("Maker: Atmel") && shows("Lot 10691") && shows("OK menu") &&
                  !shows("EDIT"),
              "card %u: %s", k, out);
        if (k == 0)
            CHECK(shows("Factory settings") && shows("000880E8") && shows("Data blocks in use: 0 of 7"), "%s", out);
        if (k == 2)
            CHECK(shows("Settings changed") && shows("000882E8"), "%s", out);
        shot(k == 0 ? "card_t5577_factory" : k == 1 ? "card_t5577_64_periods" : "card_t5577_changed");
        press("EDIT");
        wait_s(1);
        CHECK(page_is("card") && shows(k == 1 ? "To edit: OK, As SID or GID." : "A T5577 cannot be edited yet."), "edit: %s",
              out);
        if (!k)
            shot("card_t5577_no_edit");
        press("OK");
        CHECK(page_is("card_menu") && shows("Save") && !shows("Show keys"), "menu: %s", out);
        if (!k)
            shot("card_t5577_menu");
        press("OK"); /* Save: the name */
        wait_s(2);
        press("OK");
        wait_s(5);
        CHECK(cards_file() && strstr(TX(cards_file()), "T5577 E0158A46") && strstr(TX(cards_file()), ".t55"), "saved: %s", out);
        if (!k) {
            shot("card_t5577_saved");
            open_page("saved");
            wait_s(2);
            CHECK(shows("T5577 E0158A46"), "list: %s", out);
            shot("saved_t5577");
            open_page("card");
        }
        if (k == 0)
            continue;
        /* onto another T5577; the last one has a bit that is not copied */
        fake_tag.page0[0] = 0x000880E8u;
        fake_tag.page0[1] = fake_tag.page0[2] = 0;
        fake_tag.periods = 32;
        fake_tag.last_block = 7;
        fake_may_write = true;
        press("WRITE");
        wait_s(3);
        if (k == 2) {
            CHECK(page_is("write") && shows("Unknown settings bits.") && !shows("OK write"), "forbidden: %s", out);
            shot("write_t5577_forbidden");
            continue;
        }
        CHECK(page_is("write") && shows("New T5577 content") && shows("OK write"), "write: %s", out);
        shot("write_t5577");
        press("OK");
        wait_s(5);
        CHECK(shows("Copy complete.") && fake_tag.page0[0] == 0x00148048u && fake_tag.page0[2] == 0x12345678u,
              "written: %s", out);
        shot("write_t5577_done");
        press("WRITE");
        wait_s(3);
        CHECK(shows("It already has this content."), "again: %s", out);
        shot("write_t5577_already");
    }
}

/* WRITE onto a K8678: ready, done, and one that is locked */
void test_hitag_write_pages(void)
{
    for (uint32_t k = 0; k < 2; k++) {
        unit(true, true, 3900);
        card_t c = {.kind = CARD_EM4100, .khz = 125, .periods = 64, .em_id = {0x12, 0x34, 0x56, 0x78, 0x90}};
        memcard_set(&c);
        hts_tag_new(&fake_hts);
        fake_hts.page[4] = 0xFF800000u;
        fake_hts.page[5] = 0x0051F596u;
        if (k)
            fake_hts.page[1] |= 0x8000u;
        fake_hts.may_write = true;
        fake_hts_card = true;
        open_page("card");
        press("WRITE");
        wait_s(3);
        CHECK(page_is("write") && shows("K8678, back"), "look: %s", out);
        if (k) {
            CHECK(shows("Its pages 4 and 5 are locked.") && !shows("OK write"), "locked: %s", out);
            shot("write_k8678_locked");
            continue;
        }
        CHECK(shows("Only its number is changed.") && shows("OK write"), "ready: %s", out);
        shot("write_k8678");
        press("OK");
        wait_s(5);
        CHECK(shows("Copy complete."), "done: %s", out);
        shot("write_k8678_done");
    }

    unit(true, true, 3900);
    card_t c = {.kind = CARD_EM4100, .khz = 125, .periods = 64, .em_id = {0x12, 0x34, 0x56, 0x78, 0x90}};
    memcard_set(&c);
    hts_tag_new(&fake_hts);
    fake_hts_card = true;
    fake_hts_garble = ~0u;
    open_page("card");
    press("WRITE");
    wait_s(15);
    CHECK(shows("It did not answer clearly.") && !shows("OK write"), "unclear: %s", out);
    shot("write_k8678_unclear");
}

/* ---- FeliCa on the back ---- */

void test_felica_pages(void)
{
    unit(true, true, 3900);
    fake_version = 0x88;
    fake_felica_standard();
    open_page("home");
    press("DETECT");
    wait_s(5);
    CHECK(page_is("detect") && shows("FeliCa 0114223344556677: back"), "found FeliCa: %s", out);
    shot("detect_felica");
    press("OK");
    wait_s(300);
    CHECK(page_is("card") && shows("FeliCa") && shows("IDm 0114223344556677") && shows("PMm 012008") &&
              shows("System 0003 FE00") && shows("Services 3 090F 1008 1A8B") &&
              shows("Read: 7 blocks, 1 services locked"),
          "FeliCa: %s", out);
    shot("card_felica");
    press("EDIT");
    CHECK(page_is("card") && shows("A FeliCa card cannot be edited."), "edit FeliCa: %s", out);
    press("WRITE");
    CHECK(page_is("card") && shows("Only a FeliCa Lite-S can be copied."), "write FeliCa: %s", out);

    unit(true, true, 3900);
    fake_version = 0x88;
    fake_felica_lite();
    press("READ");
    wait_s(10);
    CHECK(page_is("card") && shows("FeliCa Lite-S") && shows("IDm 012E3D4C5B6A7988") && shows("System 88B4") &&
              shows("Read: 24 blocks"),
          "Lite-S: %s", out);
    shot("card_felica_lite");
    fake_felica_lite();
    fake_fel.idm[7] = 0x99;
    fake_fel.lite[2][0] ^= 1;
    fake_may_write = true;
    press("WRITE");
    wait_s(5);
    CHECK(page_is("write") && shows("The IDm cannot be copied") && shows("Blocks to write: 1."), "write Lite-S: %s",
          out);
    shot("write_felica");
    press("OK");
    wait_s(5);
    CHECK(shows("Copy complete.") && fake_fel.lite[2][0] == fake_fel_byte(0x40, 2, 0), "written: %s", out);
    shot("write_felica_done");
    fake_may_write = false;
}

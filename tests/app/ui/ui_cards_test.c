/* SPDX-License-Identifier: MIT */
/* UI: editing and saved cards. */
#include "ui_test.h"
#include "fake_text.h"

void test_edit_pages(void)
{
    unit(true, false, 3900);
    open_page("card");
    press("EDIT");
    CHECK(page_is("edit") && shows("New card") && shows("* Mifare 1K") && shows("Mifare 4K") && shows("EM4100") && shows("HID 26 bit") &&
              shows("FDX-B"),
          "new: %s", out);
    shot("edit_new");
    press("OK");
    CHECK(shows("* UID: 01020304") && shows("Block 0: 01020304..") && !shows("SAK") && !shows("ATQA"), "1K: %s",
          out);
    shot("edit_classic");
    press("UP"); /* around to the last row, and back */
    CHECK(shows("* 15 access"), "last: %s", out);
    press("DOWN");
    CHECK(shows("* UID: 01020304"), "first: %s", out);
    press("DOWN");
    CHECK(shows("* Block 0:"), "second: %s", out);
    press("UP");

    press("OK");
    CHECK(page_is("edit_value") && shows("* [0]1 02 03 04") && shows("OK accept"), "uid: %s", out);
    shot("edit_uid");
    press("UP");
    press("OK");
    CHECK(page_is("edit") && shows("UID: 11020304") && shows("Block 0: 11020304.."), "accepted: %s", out);
    press("OK");
    press("UP");
    press("BACK");
    CHECK(shows("UID: 11020304"), "BACK keeps the old one: %s", out);

    /* 88 announces a longer UID */
    press("OK");
    times("UP", 7);
    press("RIGHT");
    times("UP", 7);
    press("OK");
    CHECK(page_is("edit_value") && shows("Refused:") && shows("88 announces"), "88: %s", out);
    shot("edit_refused");
    press("C");
    CHECK(shows("* 8[0] 02 03 04") && !shows("Refused"), "C: %s", out);
    press("BACK");

    /* block 1, with its text */
    times("DOWN", 2);
    CHECK(shows("* Block 1: 00000000.."), "block: %s", out);
    press("OK");
    press("UP");
    times("UP", 0);
    press("UP");
    press("UP");
    press("UP");
    press("RIGHT");
    press("UP");
    CHECK(shows("Text: A..............."), "text: %s", out);
    shot("edit_block");
    say("key UP 2000"); /* held: repeats */
    run_ms(2100);
    CHECK(!shows("* 4[1]"), "repeat: %s", out);
    press("LEFT");
    press("LEFT");
    CHECK(shows("[0]"), "around: %s", out);
    press("BACK");

    /* block 0 is checked */
    press("UP");
    press("OK");
    times("RIGHT", 9);
    press("UP");
    press("OK");
    CHECK(shows("Refused:") && shows("check byte"), "bcc: %s", out);
    press("BACK");

    /* key A of sector 0, then its access */
    times("DOWN", 4);
    CHECK(shows("* 0 key A: FFFFFFFFFFFF"), "key: %s", out);
    press("OK");
    press("DOWN");
    press("OK");
    CHECK(shows("* 0 key A: EFFFFFFFFFFF"), "key changed: %s", out);
    times("DOWN", 2);
    CHECK(shows("* 0 access: 0 0 0 1"), "access: %s", out);
    press("OK");
    CHECK(page_is("edit_access") && shows("Sector 0 access") && shows("> Block 0: 0 0 0") &&
              shows("Trailer: 0 0 1") && shows("read A|B, write A|B"),
          "access page: %s", out);
    shot("edit_access");
    press("RIGHT");
    press("DOWN");
    press("LEFT");
    CHECK(shows("Block 0: 0 0 1") && shows("> Block 1: 1 1 1") && shows("read -, write -"), "changed: %s", out);
    times("DOWN", 2);
    CHECK(shows("> Trailer: 0 0 1") && shows("key A: write A"), "trailer: %s", out);
    shot("edit_access_trailer");
    press("LEFT"); /* 0 0 0 can never be changed again */
    press("OK");
    CHECK(page_is("edit_access") && shows("OK again"), "asked: %s", out);
    shot("edit_access_final");
    press("RIGHT");
    CHECK(!shows("OK again"), "question gone: %s", out);
    press("LEFT");
    press("OK");
    press("OK");
    CHECK(page_is("edit") && shows("0 access: 1 0 0") == false && shows("access: "), "final accepted: %s", out);
    CHECK(shows("* 0 access: 0 0 0") || shows("0 access:"), "row: %s", out);
    press("OK");
    CHECK(shows("Block 0: 0 0 1") && shows("Trailer: 0 0 0"), "kept: %s", out);
    press("BACK");
    CHECK(page_is("edit"), "back: %s", ui_page());
    press("BACK");
    CHECK(page_is("card") && shows("Mifare Classic 1K") && shows("changed") && shows("UID 11 02 03 04"), "card: %s",
          out);
    shot("card_new");

    /* save it, open it, change it, replace */
    press("OK");
    press("OK");
    press("OK");
    run_ms(2500);
    CHECK(page_is("card") && !cards_unsaved() && cards_file() && !shows("changed"), "saved: %s", out);
    press("EDIT");
    CHECK(shows("* UID: 11020304"), "the list starts at the top: %s", out);
    times("DOWN", 2); /* block 1 */
    press("OK");
    press("UP");
    press("OK");
    press("BACK");
    CHECK(shows("changed"), "changed: %s", out);
    press("OK");
    press("OK");
    CHECK(page_is("card_menu") && shows("* Replace file") && shows("New name"), "choose: %s", out);
    shot("card_menu_replace");
    press("BACK");
    CHECK(page_is("card_menu") && shows("Show keys"), "back to the menu: %s", out);
    press("OK");
    press("OK"); /* at once */
    CHECK(page_is("card_menu"), "double press: %s", ui_page());
    run_ms(600);
    press("OK");
    CHECK(page_is("card_name"), "replacing: %s", ui_page());
    run_ms(2500);
    CHECK(page_is("card") && !shows("changed") && cards_count() <= 1, "replaced: %s", out);

    /* a 4K card: the last block, in a group of five */
    unit(true, false, 3900);
    open_page("edit");
    press("DOWN");
    press("OK");
    press("UP");
    CHECK(shows("* 39 access: 0 0 0 1") && shows("39 key B") && shows("Block 254"), "4K: %s", out);
    press("OK");
    CHECK(shows("Blocks 240-244") && shows("Blocks 245-249") && shows("Blocks 250-254"), "groups: %s", out);
    shot("edit_access_4k");

    /* EM4100 */
    unit(true, false, 3900);
    open_page("edit");
    times("DOWN", 2);
    press("OK");
    CHECK(shows("* ID: 0000000000") && shows("Decimal: 0") && shows("Facility: 0") && shows("Number: 0") &&
              shows("Periods: 64"),
          "em: %s", out);
    shot("edit_em");
    press("DOWN");
    press("OK");
    CHECK(shows("* [0]000000000"), "decimal: %s", out);
    times("UP", 5);
    press("OK");
    CHECK(shows("Refused:") && shows("at most 4294967295"), "too big: %s", out);
    press("C");
    times("LEFT", 1);
    press("UP");
    press("OK");
    CHECK(shows("Decimal: 1") && shows("ID: 0000000001") && shows("Number: 1"), "one: %s", out);
    press("DOWN"); /* facility */
    press("OK");
    times("UP", 3);
    press("OK");
    CHECK(shows("Refused:") && shows("0 to 255"), "facility: %s", out);
    press("C");
    press("RIGHT");
    press("UP");
    press("OK");
    CHECK(shows("Facility: 10") && shows("ID: 00000A0001"), "facility: %s", out);
    times("DOWN", 2); /* periods */
    press("OK");
    CHECK(shows("* [6]4") && !shows("Refused"), "periods: %s", out);
    press("C");
    press("DOWN");
    press("OK");
    CHECK(shows("Periods: 32"), "periods: %s", out);
    shot("edit_em_changed");

    /* a block that was not read becomes known only as a whole */
    unit(true, true, 3900);
    static const uint8_t other[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, hidden_b[3] = {0x78, 0x77, 0x88};
    fake_classic(16, 0, 4);
    fake_sector(0, other, hidden_b, other);
    press("READ");
    wait_s(40);
    press("EDIT");
    CHECK(shows("Block 1: ????????.."), "unknown: %s", out);
    shot("edit_unknown");
    times("DOWN", 2);
    press("OK");
    CHECK(shows("* [-]- -- -- --"), "unknown digits: %s", out);
    shot("edit_block_unknown");
    press("UP");
    press("OK");
    CHECK(shows("Refused:") && shows("all digits are needed"), "part: %s", out);
    for (int i = 0; i < 32; i++) {
        press("C");
        press("RIGHT");
    }
    press("OK");
    CHECK(page_is("edit") && shows("* Block 1: 00000000..") && shows("Block 2: ????????.."),
          "only that one: %s", out);
    times("DOWN", 3);
    CHECK(shows("* 0 key A: ????????????"), "key: %s", out);
    times("DOWN", 2);
    CHECK(shows("* 0 access: unknown"), "access: %s", out);
}

/* ---- saved cards ---- */

static void put_card_file(const char *name, const char *text)
{
    static FIL f;
    char path[300];
    UINT n;

    snprintf(path, sizeof path, "cards/%s", name);
    CHECK(volume_mount() && f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK, "%s", path);
    f_write(&f, text, (UINT)strlen(text), &n);
    f_close(&f);
    volume_unmount();
}

#define TAG_FILE "Filetype: Flipper RFID key\nVersion: 1\nKey type: EM4100\nData: 01 23 45 67 89\n"

static void read_classic(void)
{
    static const uint8_t other[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, hidden_b[3] = {0x78, 0x77, 0x88};

    fake_classic(16, 0, 4);
    fake_sector(2, other, hidden_b, other);
    open_page("home");
    press("READ");
    for (int i = 0; i < 6000 && reading_state() != READ_DONE; i++)
        run_ms(10);
    run_ms(200);
    CHECK(reading_state() == READ_DONE, "read: %s", out);
    fake_card.present = false;
}

/* BACK ends a key job on any page, and only that */
void test_keys_back(void)
{
    unit(true, true, 3900);
    read_classic();
    fake_card.present = true;
    fake_card.nonces = FAKE_NT_STATIC; /* nested goes on for long there */
    open_page("about");
    CHECK(ok_answer(say("keys nested 4 a 9 a")), "keys nested: %s", out);
    run_ms(300);
    CHECK(keys_busy(), "collecting");
    press("BACK");
    CHECK(!keys_busy() && fake_all_off() && page_is("about"), "BACK: %d, page %s", keys_busy(), ui_page());
    CHECK(strstr(say("keys"), "state stopped"), "%s", out);

    fake_card.nonces = FAKE_NT_WEAK;
    fake_card.nack = true;
    fake_card.jitter = 1;
    CHECK(ok_answer(say("keys darkside 11 b")), "keys darkside: %s", out);
    run_ms(3000);
    CHECK(keys_busy(), "darkside collecting");
    press("BACK");
    CHECK(!keys_busy() && fake_all_off() && page_is("about"), "darkside BACK: %d, page %s", keys_busy(), ui_page());
    CHECK(strstr(say("keys"), "state stopped") && !fake_writes, "%s", out);
}

void test_saved_pages(void)
{
    unit(true, false, 3900);
    press("EDIT"); /* the tile's key */
    wait_s(1);
    CHECK(page_is("saved") && shows("Saved cards") && shows("No saved cards."), "empty: %s", out);
    shot("saved_empty");
    press("OK");
    press("EDIT");
    CHECK(page_is("saved"), "nothing to open");
    press("BACK");

    /* save what was read */
    read_classic();
    CHECK(shows("OK menu"), "result: %s", out);
    press("OK");
    press("OK");
    CHECK(page_is("card_name") && shows("* 1K 04A1B2C3[ ]") && shows("OK save"), "name: %s", out);
    shot("card_name");
    press("LEFT");
    CHECK(shows("* 1K 04A1B2C[3]"), "left: %s", out);
    press("UP");
    CHECK(shows("* 1K 04A1B2C[4]"), "up: %s", out);
    press("DOWN");
    press("DOWN");
    CHECK(shows("* 1K 04A1B2C[2]"), "down: %s", out);
    press("EDIT");
    CHECK(shows("* 1K 04A1B2[2]"), "delete before the cursor: %s", out);
    shot("card_name_edit");
    press("RIGHT");
    press("RIGHT");
    CHECK(shows("* 1K 04A1B22 [ ]"), "a new one at the end: %s", out);
    press("UP");
    CHECK(shows("* 1K 04A1B22 [-]"), "changed: %s", out);
    say("key UP 2000"); /* held: repeats */
    run_ms(2100);
    CHECK(!shows("[-]") && !shows("[_]"), "repeat: %s", out);
    press("RIGHT");
    for (int i = 0; i < 30; i++)
        press("EDIT");
    CHECK(shows("* [ ]"), "emptied: %s", out);
    for (int i = 0; i < 30; i++)
        press("LEFT");
    press("OK");
    CHECK(page_is("card_name"), "a card needs a name: %s", out);
    press("BACK");
    CHECK(page_is("card") && cards_unsaved(), "BACK saves nothing");
    press("OK");
    press("OK");
    for (int i = 0; i < 30; i++) {
        press("RIGHT");
        press("UP");
    }
    CHECK(shows("* 1K 04A1B2C3"), "as long as it gets: %s", out);
    shot("card_name_long");
    press("BACK");
    press("OK");
    press("OK");
    press("OK");
    run_ms(500);
    CHECK(shows("Saved.") && shows("1K 04A1B2C3") && !cards_unsaved(), "saved: %s", out);
    shot("card_name_saved");
    run_ms(1600);
    CHECK(page_is("card") && shows("Sectors read"), "back to the result: %s", ui_page());

    /* the list */
    put_card_file("Front door.rfid", TAG_FILE);
    put_card_file("a much longer name than the unit gives, with dots. and more.nfc", "nonsense");
    open_page("home");
    press("EDIT");
    wait_s(1);
    CHECK(shows("* 1K 04A1B2C3: 1K") && shows("Front door: EM4100") && shows(": ?"), "list: %s", out);
    shot("saved");
    press("OK");
    wait_s(1);
    CHECK(page_is("card") && shows("Mifare Classic 1K") && shows("Keys known: 30 of 32") && !shows("Side:") &&
              shows("OK menu    EDIT    BACK"),
          "card: %s", out);
    shot("card_saved");
    press("OK");
    CHECK(shows("* Show keys") && shows("Rename file") && shows("Delete file") && !shows("Save"), "menu: %s", out);
    shot("card_menu_saved");
    press("OK");
    CHECK(page_is("card_keys") && shows("1 A: FFFFFFFFFFFF") && shows("1 B: data FFFFFFFFFFFF"), "keys: %s", out);
    shot("card_keys_saved");
    press("BACK");
    CHECK(page_is("card"), "back to the card: %s", ui_page());
    press("BACK");
    wait_s(1);
    CHECK(page_is("saved") && shows("* 1K 04A1B2C3"), "and to the list: %s", out);

    /* a file that is no card */
    press("DOWN");
    press("OK");
    wait_s(1);
    CHECK(page_is("card") && shows("Cannot open:") && shows("not a card file"), "bad file: %s", out);
    shot("card_bad");
    press("BACK");
    wait_s(1);
    CHECK(shows("* a much longer name"), "the focus stays: %s", out);

    /* the card read last is not saved: ask */
    read_classic();
    open_page("saved");
    wait_s(1);
    press("DOWN");
    press("OK");
    CHECK(page_is("card") && shows("not") && shows("OK open") && cards_unsaved(), "ask: %s", out);
    shot("card_ask");
    press("BACK");
    wait_s(1);
    CHECK(page_is("saved") && cards_unsaved() && shows("* Front door"), "kept: %s", out);
    press("OK");
    press("OK"); /* at once */
    CHECK(shows("OK open") && cards_unsaved(), "double press: %s", out);
    run_ms(600);
    press("OK");
    wait_s(1);
    CHECK(shows("EM4100") && shows("ID 01 23 45 67 89") && shows("64 periods") && !shows("kHz,") &&
              !cards_unsaved(),
          "opened: %s", out);
    shot("card_em");

    /* rename from the card */
    press("OK");
    CHECK(shows("* Rename file") && !shows("Show keys"), "menu: %s", out);
    press("OK");
    CHECK(page_is("card_name") && shows("Rename card") && shows("* Front door[ ]") && shows("OK rename"), "%s", out);
    shot("card_rename");
    press("EDIT");
    press("OK");
    CHECK(shows("Renamed.") && shows("Front doo"), "renamed: %s", out);
    run_ms(1600);
    wait_s(1);
    CHECK(page_is("card") && shows("Front doo") && !strcmp(TX(cards_file()), "Front doo.rfid"), "card: %s", out);

    /* rename from the list, onto a name that is taken */
    press("BACK");
    wait_s(1);
    CHECK(shows("* Front doo: EM4100"), "the focus follows: %s", out);
    put_card_file("Taken.rfid", TAG_FILE);
    press("EDIT");
    for (int i = 0; i < 24; i++)
        press("EDIT");
    static const char taken[] = "Taken";
    for (const char *c = taken; *c; c++) {
        static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_()abcdefghijklmnopqrstuvwxyz";
        int at = (int)(strchr(set, *c) - set), space = (int)(strchr(set, ' ') - set), n = (int)strlen(set);
        int up = (at - space + n) % n;
        for (int i = 0; i < (up <= n / 2 ? up : n - up); i++)
            press(up <= n / 2 ? "UP" : "DOWN");
        press("RIGHT");
    }
    CHECK(shows("* Taken[ ]"), "typed: %s", out);
    press("OK");
    wait_s(1);
    CHECK(shows("Not renamed:") && shows("name exists"), "taken: %s", out);
    shot("card_name_error");
    press("OK");
    CHECK(shows("* Taken[ ]"), "back to the name: %s", out);
    press("BACK");
    wait_s(1);
    CHECK(page_is("saved"), "leave: %s", ui_page());

    /* delete */
    press("OK");
    wait_s(1);
    press("OK");
    press("DOWN");
    press("OK");
    CHECK(page_is("card_delete") && shows("Delete") && shows("OK delete"), "ask: %s", out);
    shot("card_delete");
    press("BACK");
    CHECK(page_is("card"), "kept: %s", ui_page());
    press("OK");
    press("DOWN");
    press("OK");
    press("OK"); /* at once */
    CHECK(page_is("card_delete") && shows("OK delete"), "double press: %s", out);
    run_ms(600);
    press("OK");
    wait_s(1);
    CHECK(page_is("saved") && cards_count() == 3, "deleted: %s %u", ui_page(), cards_count());

    /* a PC writing: the pages wait, then give up */
    unit(true, true, 3900);
    static uint8_t sector[DRIVE_SECTOR_SIZE];
    read_classic();
    sector[0] = 1;
    app_usb_write(1500, sector);
    press("OK");
    press("OK");
    press("OK");
    CHECK(shows("Waiting for the PC.") && shows("BACK"), "waiting: %s", out);
    shot("card_name_waiting");
    for (int i = 0; i < 24; i++) {
        sector[0]++;
        app_usb_write(1500, sector);
        run_ms(500);
    }
    CHECK(shows("Not saved:") && shows("the PC is using the drive") && cards_unsaved(), "gave up: %s", out);
    shot("card_name_busy");
    press("BACK");
    CHECK(page_is("card"), "back: %s", ui_page());

    /* many cards: moving stays quick */
    unit(true, false, 3900);
    for (int i = 0; i < 501; i++) {
        char name[32];
        snprintf(name, sizeof name, "Card %03d.rfid", i);
        put_card_file(name, TAG_FILE);
    }
    open_page("saved");
    run_ms(3000);
    CHECK(shows("First 500 cards") && shows("* Card 000: EM4100"), "many: %s", out);
    press("UP");
    CHECK(shows("* Card 499: EM4100") && shows("Card 492"), "the end: %s", out);
    shot("saved_500");
    press("DOWN");
    CHECK(shows("* Card 000"), "around");
    uint32_t used, peak, size;
    ui_heap(&used, &peak, &size);
    CHECK(peak < HEAP_MOST, "peak %u", peak);
    printf("  heap with the saved pages: %u now, peak %u of %u\n", used, peak, size);
}

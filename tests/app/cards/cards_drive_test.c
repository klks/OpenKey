/* SPDX-License-Identifier: MIT */
/* Saved cards on the drive: operations, list, power cuts, the PC, commands. */
#include "cards_test.h"
#include "fake_text.h"
#include "journal.h"
#include "session.h"

/* ---- operations ---- */

void test_operations(void)
{
    static card_t a, b;
    static char names[4000];

    unit();
    CHECK(!strcmp(TX(cards_save(NULL)), "no card to save"), "nothing read");
    make_classic(&a, 2, 4);
    memcpy(a.id.uid, "\xCC\x91\x8E\xCD", 4);
    set_card(&a);
    CHECK(cards_unsaved() && !cards_file(), "not saved yet");
    CHECK(!cards_suggest(), "suggest");
    run_op();
    CHECK(!strcmp(TX(cards_result()), "1K CC918ECD"), "suggested %s", cards_result());
    save(&a, NULL);
    CHECK(!strcmp(TX(cards_result()), "1K CC918ECD.nfc") && !strcmp(TX(cards_file()), TX(cards_result())) && !cards_unsaved(),
          "saved as %s", cards_result());
    save(&a, NULL);
    CHECK(!strcmp(TX(cards_result()), "1K CC918ECD 2.nfc"), "second %s", cards_result());
    save(&a, "1k cc918ecd");
    CHECK(!strcmp(TX(cards_result()), "1k cc918ecd 3.nfc"), "other case: %s", cards_result());
    CHECK(!cards_suggest(), "suggest");
    run_op();
    CHECK(!strcmp(TX(cards_result()), "1K CC918ECD 4"), "suggested %s", cards_result());
    /* a full name gives room to the number */
    save(&a, "ABCDEFGHIJKLMNOPQRSTUVWX");
    save(&a, "ABCDEFGHIJKLMNOPQRSTUVWX");
    CHECK(!strcmp(TX(cards_result()), "ABCDEFGHIJKLMNOPQRSTUV 2.nfc"), "cut: %s", cards_result());
    save(&a, "ABCDEFGHIJKLMNOPQRSTUVWX");
    CHECK(!strcmp(TX(cards_result()), "ABCDEFGHIJKLMNOPQRSTUV 3.nfc"), "cut: %s", cards_result());
    static const char *const refused[] = {"", " a", "a ", "a.b", "a/b", "a\\b", "ABCDEFGHIJKLMNOPQRSTUVWXY", "\xC3\xA9"};
    for (uint32_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
        CHECK(!strcmp(TX(cards_save(refused[i])), "bad name"), "name '%s'", refused[i]);
    static const char *const allowed[] = {"ABCDEFGHIJKLMNOPQRSTUVWX", "YZabcdefghijklmnopqrstuv", "wxyz0123456789 -_()",
                                          "A", "(1)", "- -", "_", "CON"};
    for (uint32_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++) {
        save(&a, allowed[i]);
        CHECK(!cards_load(cards_result()), "load %s", cards_result());
        run_op();
        CHECK(!cards_error() && equal(&a, memcard()), "%s: %s", allowed[i], cards_error());
    }

    make_em(&b, 32);
    save(&b, "1K CC918ECD"); /* another extension, another file */
    CHECK(!strcmp(TX(cards_result()), "1K CC918ECD.rfid"), "rfid: %s", cards_result());

    /* load: in place of the card in memory */
    CHECK(!cards_load("1K CC918ECD.nfc"), "load");
    run_op();
    CHECK(!cards_error() && equal(&a, memcard()) && !memcard_from_reader() && !cards_unsaved() &&
              !strcmp(TX(cards_file()), "1K CC918ECD.nfc") && reading_state() == READ_DONE,
          "loaded: %s", cards_error());
    CHECK(!cards_load("1K CC918ECD.RFID"), "load in another case");
    run_op();
    CHECK(!cards_error() && equal(&b, memcard()), "loaded rfid: %s", cards_error());

    /* rename */
    CHECK(!cards_rename("1K CC918ECD.rfid", "Door"), "rename");
    run_op();
    CHECK(!cards_error() && !strcmp(TX(cards_file()), "Door.rfid"), "renamed: %s", cards_error());
    CHECK(!cards_rename("Door.rfid", "DOOR"), "case only");
    run_op();
    CHECK(!cards_error(), "case: %s", cards_error());
    drive_picture(names, sizeof names);
    CHECK(strstr(names, "cards/DOOR.rfid "), "files: %s", names);
    uint64_t before = drive_picture(0, 0);
    CHECK(!cards_rename("1K CC918ECD.nfc", "1K CC918ECD 2"), "rename onto another");
    run_op();
    CHECK(cards_error() && !strcmp(TX(cards_error()), "name exists") && drive_picture(0, 0) == before, "exists: %s",
          cards_error());
    CHECK(!cards_rename("no.nfc", "x"), "rename nothing");
    run_op();
    CHECK(cards_error() && !strcmp(TX(cards_error()), "no such file") && drive_picture(0, 0) == before, "none");
    CHECK(cards_rename("DOOR.rfid", "a.b") && cards_delete("../README.TXT") && cards_delete("..\\x.nfc") &&
              cards_delete("0:x.nfc") && cards_delete("x.txt") && cards_delete(".nfc") && cards_load("cards/x.nfc"),
          "outside the folder");

    /* delete */
    CHECK(!cards_delete("DOOR.rfid"), "delete");
    run_op();
    drive_picture(names, sizeof names);
    CHECK(!cards_error() && !strstr(names, "DOOR") && !cards_file() && cards_unsaved(), "deleted: %s", names);
    CHECK(!strstr(names, "save.tmp"), "no temporary file: %s", names);

    /* a left over temporary file goes */
    CHECK(put_file("cards/save.tmp", "half", 4), "put");
    save(&a, "next");
    drive_picture(names, sizeof names);
    CHECK(!strstr(names, "save.tmp") && strstr(names, "cards/next.nfc"), "%s", names);

    /* the folder was removed by a PC */
    unit();
    CHECK(volume_mount() && f_unlink("cards") == FR_OK, "remove cards");
    volume_unmount();
    save(&a, "x");
    CHECK(get_file("cards/x.nfc", text, sizeof text) > 100, "cards is made again");

    /* a full drive */
    unit();
    static uint8_t fill[1 << 16];
    CHECK(put_file("cards/keep.nfc", "keep", 4), "put");
    for (int i = 0; i < 200; i++) {
        char path[32];
        snprintf(path, sizeof path, "logs/%d", i);
        if (!put_file(path, fill, sizeof fill))
            break;
    }
    for (int i = 0; i < 40; i++) {
        char path[32];
        snprintf(path, sizeof path, "keys/%d", i);
        if (!put_file(path, fill, 4096))
            break;
    }
    before = drive_picture(0, 0);
    set_card(&a);
    CHECK(!cards_save("full"), "save");
    run_op();
    CHECK(cards_error() && strstr(TX(cards_error()), "full") && cards_unsaved() && equal(&a, memcard()),
          "full: %s", cards_error());
    CHECK(drive_picture(0, 0) == before, "a full drive is as before");

    /* unreadable */
    memset(spi + OK_DRIVE_OFF, 0x5A, 0x4000);
    CHECK(!cards_save("x"), "save");
    run_op();
    CHECK(cards_error() && !strcmp(TX(cards_error()), "drive not readable"), "unreadable: %s", cards_error());
    cards_scan(NULL);
    run_scan();
    CHECK(!cards_listed() && cards_list_error(), "no list");

    /* files that are no cards */
    unit();
    static uint8_t big[6 * 1000 * 1000];
    memset(big, '#', sizeof big);
    CHECK(put_file("cards/empty.nfc", "", 0), "put");
    uint32_t big_size = 5500u * 1000u;
    CHECK(put_file("cards/big.nfc", big, big_size), "put 5 MB");
    static const char *const no[][2] = {{"empty.nfc", "not a card file"}, {"big.nfc", "file too large"}};
    set_card(&a);
    for (int i = 0; i < 2; i++) {
        CHECK(!cards_load(no[i][0]), "load");
        run_op();
        CHECK(cards_error() && !strcmp(TX(cards_error()), no[i][1]), "%s: %s", no[i][0], cards_error());
        CHECK(equal(&a, memcard()), "the card in memory stays");
    }
}

/* ---- the list ---- */

void make_files(uint32_t n)
{
    static FIL f;
    static const char nfc[] = "Filetype: Flipper NFC device\nVersion: 4\nDevice type: Mifare Classic\n"
                              "Mifare Classic type: 1K\n";
    char path[300];
    UINT done;

    CHECK(volume_mount(), "mount");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (i * 263u) % n; /* not in order */
        snprintf(path, sizeof path, "cards/EM4100 FF0026%04u.%s", (unsigned)k, k % 2 ? "nfc" : "rfid");
        CHECK(f_open(&f, path, FA_CREATE_NEW | FA_WRITE) == FR_OK, "%s", path);
        if (k % 2)
            f_write(&f, nfc, sizeof nfc - 1, &done);
        else
            f_write(&f, example_rfid, (uint32_t)strlen(example_rfid), &done);
        f_close(&f);
    }
    volume_unmount();
}

static bool sorted_list(uint32_t n)
{
    char last[256] = "", name[256];

    for (uint32_t i = 0; i < n; i++) {
        if (!cards_name(i, name, sizeof name))
            return false;
        char x[256], y[256];
        for (uint32_t k = 0; k < 256; k++) {
            x[k] = last[k] >= 'A' && last[k] <= 'Z' ? (char)(last[k] + 32) : last[k];
            y[k] = name[k] >= 'A' && name[k] <= 'Z' ? (char)(name[k] + 32) : name[k];
            if (!name[k])
                break;
        }
        if (i && strcmp(x, y) >= 0)
            return false;
        strcpy(last, name);
    }
    return true;
}

/* the longest name a PC can give goes through load, replace and rename by cards_result() */
static void test_long_name(void)
{
    static card_t a;
    static char path[6 + CARDS_FILE_MAX + 1], name[CARDS_FILE_MAX + 1];

    unit();
    memset(name, 'n', 200);
    strcpy(name + 200, ".rfid");
    snprintf(path, sizeof path, "cards/%s", name);
    CHECK(put_file(path, example_rfid, (uint32_t)strlen(example_rfid)), "put");
    CHECK(!cards_load(name), "load");
    run_op();
    CHECK(!cards_error() && !strcmp(TX(cards_result()), name) && !strcmp(TX(cards_file()), name), "loaded: %s", cards_result());
    CHECK(!cards_replace(), "replace");
    run_op();
    CHECK(!cards_error() && !strcmp(TX(cards_result()), name) && !strcmp(TX(cards_file()), name), "replaced: %s", cards_error());
    CHECK(!cards_load(cards_result()), "load the result");
    run_op();
    CHECK(!cards_error() && !strcmp(TX(cards_result()), name), "loaded again: %s", cards_error());
    a = *memcard();
    CHECK(!cards_rename(cards_result(), "short"), "rename the result");
    run_op();
    CHECK(!cards_error() && !strcmp(TX(cards_result()), "short.rfid") && !strcmp(TX(cards_file()), "short.rfid"),
          "renamed: %s", cards_result());
    CHECK(!cards_load(cards_result()), "load the renamed");
    run_op();
    CHECK(!cards_error() && equal(&a, memcard()), "it: %s", cards_error());
}

void test_list(void)
{
    test_long_name();
    static const uint32_t sizes[] = {0, 1, 500, 501};
    char name[256];

    for (int r = 0; r < 4; r++) {
        uint32_t n = sizes[r], want = n > 500 ? 500 : n;
        unit();
        make_files(n);
        cards_scan(NULL);
        uint32_t steps = 0;
        while (cards_scanning() && steps < 10000)
            tick(1), steps++;
        CHECK(cards_listed() && cards_count() == want && cards_more() == (n > 500), "%u files: %u listed, %d", n,
              cards_count(), cards_more());
        CHECK(sorted_list(want), "%u files: not sorted", n);
        CHECK(!cards_name(want, name, sizeof name), "past the end");
        for (uint32_t i = 0; i < want; i++) {
            cards_name(i, name, sizeof name);
            bool rfid = strstr(name, ".rfid") != NULL;
            CHECK(cards_kind(i) == (rfid ? CARDFILE_EM4100 : CARDFILE_1K), "%s: kind %d", name, cards_kind(i));
        }
        if (n >= 500)
            printf("  %-44s %5u steps for %u files\n", "list", steps, n);
    }

    /* foreign names: long, equal for a long way, other characters; other files and folders are not cards */
    unit();
    static char longest[2][300];
    for (int i = 0; i < 2; i++) {
        strcpy(longest[i], "cards/");
        memset(longest[i] + 6, 'q', 240);
        sprintf(longest[i] + 246, "%d.nfc", 2 - i);
    }
    static const char *const names[] = {"cards/b.NFC", "cards/A card, with.dots & more.rfid", "cards/a.nfc",
                                        "cards/\x82t\x82.nfc", "cards/note.txt", "cards/d.nfc"};
    for (uint32_t i = 0; i < 6; i++)
        CHECK(put_file(names[i], example_rfid, (uint32_t)strlen(example_rfid)), "put %s", names[i]);
    for (int i = 0; i < 2; i++)
        CHECK(put_file(longest[i], example_rfid, (uint32_t)strlen(example_rfid)), "put long");
    CHECK(volume_mount() && f_mkdir("cards/folder.nfc") == FR_OK, "folder");
    volume_unmount();
    cards_scan("B.nfc");
    run_scan();
    CHECK(cards_count() == 7, "%u listed", cards_count());
    CHECK(sorted_list(cards_count()), "not sorted");
    int32_t found = cards_found();
    CHECK(found >= 0 && cards_name((uint32_t)found, name, sizeof name) && !strcmp(name, "b.NFC") && cards_found() < 0,
          "focus %d", (int)found);
    for (uint32_t i = 0; i < cards_count(); i++) {
        CHECK(cards_name(i, name, sizeof name), "name %u", i);
        static char file[256];
        strcpy(file, name);
        CHECK(!cards_delete(file), "delete %s", file);
        run_op();
        CHECK(!cards_error(), "delete %s: %s", file, cards_error());
        cards_scan(NULL);
        run_scan();
        i--;
        if (!cards_count())
            break;
    }
    CHECK(!cards_count(), "all gone: %u", cards_count());

    /* the PC writes while the list is read */
    unit();
    make_files(100);
    cards_scan(NULL);
    static uint8_t sector[DRIVE_SECTOR_SIZE];
    for (int i = 0; i < 5; i++) {
        tick(1);
        app_usb_write(1500, sector);
        sector[0]++;
    }
    run_scan();
    CHECK(cards_listed() && cards_count() == 100, "read again: %u", cards_count());
    app_usb_write(1500, sector);
    CHECK(!cards_listed() && !cards_count(), "stale");
}

/* ---- the copy that SIMULATE saves ---- */

static const char *copy_now(void)
{
    const char *why = cards_copy();

    CHECK(!why, "copy: %s", why ? TX(why) : "");
    if (why)
        return why;
    run_op();
    CHECK(!cards_error(), "it told of its error elsewhere");
    return cards_copy_error();
}

static bool same_bytes(const char *path, const char *want, int32_t n)
{
    static char now[1 << 16];

    return get_file(path, now, sizeof now) == n && !memcmp(now, want, (size_t)n);
}

/* the next code in block 5 */
static void next_code(void)
{
    static uint8_t code[16];

    code[0]++;
    card_put(memcard_writable(), 5 * 16, code, 16);
    memcard_edited();
}

static void copy_to(const char *want, const char *what)
{
    next_code();
    const char *why = copy_now();
    CHECK(!why && cards_copied() && cards_file() && !strcmp(TX(cards_file()), want) && !memcard_changed() && !cards_unsaved(),
          "%s: %s, %s", what, cards_file() ? cards_file() : "-", why ? TX(why) : "");
    static card_t now;
    now = *memcard();
    CHECK(!cards_load(want), "load");
    run_op();
    CHECK(!cards_error() && equal(&now, memcard()), "%s: not what was saved", what);
}

void test_copy(void)
{
    static card_t a, b;
    static char orig[1 << 16], names[4000], path[300], file[300];
    static const char *const lines[] = {"UID: 01 02 03 04", "Device type: NTAG/Ultralight", ""};

    make_classic(&a, 2, 4);
    memcpy(a.id.uid, "\xCC\x91\x8E\xCD", 4);
    memcpy(a.data, a.id.uid, 4);
    make_classic(&b, 2, 4);
    unit();
    CHECK(cards_copy() != NULL, "no card");
    save(&a, "backup");
    int32_t n = get_file("cards/backup.nfc", orig, sizeof orig);
    CHECK(!cards_file_is_copy(), "the original");
    CHECK(!cards_look(), "look");
    run_op();
    CHECK(cards_looked() == 0 && !cards_error(), "no copy yet");
    copy_to("backup sim.nfc", "first");
    CHECK(cards_file_is_copy(), "from the copy");
    copy_to("backup sim.nfc", "never sim sim");
    CHECK(same_bytes("cards/backup.nfc", orig, n), "the original");
    CHECK(!cards_load("backup.nfc"), "load");
    run_op();
    CHECK(!cards_look(), "look");
    run_op();
    CHECK(cards_looked() == 1 && !strcmp(TX(cards_result()), "backup sim.nfc") && !cards_file_is_copy(), "there is a copy");
    copy_to("backup sim.nfc", "from the original again");
    drive_picture(names, sizeof names);
    CHECK(!strstr(names, "sim 2") && !strstr(names, "save.tmp"), "%s", names);

    /* in no file: the name a save would give */
    set_card(&a);
    copy_to("1K CC918ECD sim.nfc", "no file");
    set_card(&a);
    CHECK(!cards_look(), "look");
    run_op();
    CHECK(cards_looked() == 1, "a card just read");

    /* of another card, a folder, read only, no card at all: a number */
    unit();
    save(&b, "backup sim");
    n = get_file("cards/backup sim.nfc", orig, sizeof orig);
    CHECK(put_file("cards/backup sim 2.nfc", lines[1], (uint32_t)strlen(lines[1])), "put");
    CHECK(put_file("cards/backup sim 4.nfc", lines[2], 0), "put");
    CHECK(volume_mount() && f_mkdir("cards/backup sim 3.nfc") == FR_OK, "folder");
    volume_unmount();
    save(&a, "backup");
    CHECK(!cards_look(), "look");
    run_op();
    CHECK(cards_looked() == 0, "another card's");
    copy_to("backup sim 5.nfc", "behind the others");
    copy_to("backup sim 5.nfc", "again");
    CHECK(same_bytes("cards/backup sim.nfc", orig, n) && same_bytes("cards/backup sim 2.nfc", lines[1], (int32_t)strlen(lines[1])),
          "the others");
    CHECK(volume_mount() && f_unlink("cards/backup sim 5.nfc") == FR_OK, "a PC deletes it");
    volume_unmount();
    copy_to("backup sim 5.nfc", "made again");
    CHECK(put_file("cards/backup sim 5.nfc", lines[0], (uint32_t)strlen(lines[0])), "a PC puts another there");
    copy_to("backup sim 6.nfc", "past it");

    /* names of every length, those of a PC too */
    static const struct { const char *from, *to; } cut[] = {
        {"ABCDEFGHIJKLMNOPQRSTUVWX", "ABCDEFGHIJKLMNOPQRST sim.nfc"}, {"ABCDEFGHIJKLMNOPQRS UVWX", "ABCDEFGHIJKLMNOPQRS sim.nfc"},
        {"a", "a sim.nfc"}, {"sim", "sim sim.nfc"}, {"x sim 12", "x sim 12.nfc"}, {"x SIM", "x SIM.nfc"}, {"xsim", "xsim sim.nfc"},
        {"x 2", "x 2 sim.nfc"}, {"x.y, z", "x_y_ z sim.nfc"}};
    for (uint32_t i = 0; i < sizeof cut / sizeof cut[0]; i++) {
        unit();
        save(&a, "o");
        n = get_file("cards/o.nfc", orig, sizeof orig);
        snprintf(path, sizeof path, "cards/%s.nfc", cut[i].from);
        CHECK(put_file(path, orig, (uint32_t)n), "put");
        snprintf(file, sizeof file, "%s.nfc", cut[i].from);
        CHECK(!cards_load(file), "load %s", file);
        run_op();
        copy_to(cut[i].to, cut[i].from);
        CHECK(!strcmp(file, cut[i].to) || same_bytes(path, orig, n), "%s was written", file);
    }
    unit();
    save(&a, "o");
    n = get_file("cards/o.nfc", orig, sizeof orig);
    for (uint32_t way = 0; way < 2; way++) { /* 200 characters, the second time a copy's name */
        memset(file, 'n', 200);
        strcpy(file + 200, way ? " sim.nfc" : ".nfc");
        snprintf(path, sizeof path, "cards/%s", file);
        CHECK(put_file(path, orig, (uint32_t)n) && !cards_load(file), "a long name");
        run_op();
        copy_to(way ? file : "nnnnnnnnnnnnnnnnnnnn sim.nfc", "a long name");
        CHECK(way || same_bytes(path, orig, n), "the long name was written");
    }

    /* the PC writes: waits, gives up, tells; an operation of the user goes first; a load waits for a copy */
    unit();
    save(&a, "backup");
    fake_usb = true;
    pc_write();
    next_code();
    CHECK(!cards_copy() && cards_waiting() && cards_copying(), "waits");
    cards_cancel();
    CHECK(cards_copying(), "it is not the user's to stop");
    for (int i = 0; i < 30 && cards_busy(); i++) {
        pc_write();
        app_ms(500);
    }
    CHECK(!cards_copied() && cards_copy_error() && !strcmp(TX(cards_copy_error()), "the PC is using the drive") && memcard_changed() &&
              !strcmp(TX(cards_file()), "backup.nfc") && !cards_failed(), "gives up");
    CHECK(!cards_copy() && cards_waiting(), "waits");
    CHECK(!cards_save("mine") && !cards_copying() && cards_op() == CARDS_SAVE, "the user's save");
    app_ms(2500);
    run_op();
    CHECK(!cards_error() && !cards_copied() && !cards_copy_error() && !strcmp(TX(cards_file()), "mine.nfc"), "saved by the user");
    fake_usb = false;
    next_code();
    b = *memcard();
    CHECK(!cards_copy(), "copy");
    tick(10);
    CHECK(cards_writing() && !cards_load("backup.nfc") && cards_op() == CARDS_LOAD && cards_busy() && !cards_error(), "a load behind it");
    CHECK(cards_save("x") != NULL, "busy");
    run_op();
    CHECK(cards_copied() && !cards_error() && !strcmp(TX(cards_file()), "backup.nfc"), "loaded: %s", cards_error());
    CHECK(!cards_load("mine sim.nfc"), "load");
    run_op();
    CHECK(equal(&b, memcard()), "the copy before the load");
    next_code();
    CHECK(!cards_copy() && !cards_load("none.nfc"), "a file that is not there");
    run_op();
    CHECK(cards_error() && !strcmp(TX(cards_error()), "no such file") && cards_op() == CARDS_LOAD && cards_copied(), "none");
    next_code();
    CHECK(!cards_copy() && !cards_load("backup.nfc"), "copy, load");
    cards_cancel();
    run_op();
    CHECK(cards_copied() && !strcmp(TX(cards_file()), "mine sim.nfc"), "the load given up, not the copy");

    /* a full drive: the old copy stays */
    unit();
    save(&a, "backup");
    copy_to("backup sim.nfc", "before");
    n = get_file("cards/backup sim.nfc", orig, sizeof orig);
    static uint8_t fill[1 << 16];
    for (int i = 0; i < 400; i++) {
        snprintf(path, sizeof path, "logs/%d", i);
        if (!put_file(path, fill, i < 200 ? sizeof fill : 4096))
            i = i < 200 ? 200 : 400;
    }
    uint64_t before = drive_picture(0, 0);
    next_code();
    const char *why = copy_now();
    CHECK(why && strstr(TX(why), "full") && memcard_changed(), "full: %s", why ? TX(why) : "saved");
    CHECK(same_bytes("cards/backup sim.nfc", orig, n) && drive_picture(0, 0) == before, "a full drive is as before");
}

/* ---- power cuts ---- */

static card_t cut_card;

static const char *start_copy(void)
{
    const char *why = cards_load("old two.nfc");

    if (why)
        return why;
    run_op();
    if (cards_error())
        return cards_error();
    card_put(memcard_writable(), 5 * 16, (const uint8_t *)"0123456789abcdef", 16);
    memcard_edited();
    return cards_copy();
}

static const char *start_save(void)
{
    set_card(&cut_card);
    return cards_save("new card");
}

/* the changed card into the file it came from */
static const char *start_replace(void)
{
    static const uint8_t key[6] = {1, 2, 3, 4, 5, 6};
    const char *why = cards_load("old two.nfc");

    if (why)
        return why;
    run_op();
    if (cards_error())
        return cards_error();
    edit_key(memcard_writable(), 0, 0, key);
    memcard_edited();
    return cards_replace();
}

static const char *start_rename(void) { return cards_rename("old two.nfc", "renamed to a longer name"); }
static const char *start_delete(void) { return cards_delete("old two.nfc"); }

static void cut_case(const char *what, const char *(*start)(void))
{
    uint64_t before, after;

    fake_snapshot();
    app_init();
    before = drive_picture(0, 0);
    fake_arm(-1, 0);
    CHECK(!start(), "%s starts", what);
    run_op();
    long total = ops;
    CHECK(!cards_error(), "%s: %s", what, cards_error());
    after = drive_picture(0, 0);
    CHECK(before && after && before != after, "%s: no change", what);

    long runs = 0, old = 0, in_recovery = 0;
    for (long cut = 0; cut < total; cut++) {
        for (int torn = 0; torn < 2; torn++, runs++) {
            fake_restore();
            fake_arm(-1, 0);
            app_init();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                start();
                run_op();
                CHECK(0, "%s cut %ld never happened", what, cut);
            }
            /* sometimes the power goes again while the change is finished */
            fake_arm(cut % 3 ? -1 : (long)(rnd() % 40), (int)(rnd() & 1));
            if (setjmp(power_lost) == 0)
                app_init();
            else
                in_recovery++;
            fake_arm(-1, 0);
            app_init();
            uint64_t got = drive_picture(0, 0);
            old += got == before;
            CHECK(got == before || got == after, "%s cut %ld/%d: neither old nor new", what, cut, torn);
        }
    }
    printf("  %-44s %5ld writes/erases, %6ld cut runs (%ld old, %ld cut again)\n", what, total, runs, old,
           in_recovery);
    fake_restore();
}

void test_power_cuts(void)
{
    unit();
    make_classic(&cut_card, 2, 4);
    app_init();
    make_files(3);
    save(&cut_card, "old one");
    save(&cut_card, "old two");
    cut_case("save", start_save);
    cut_case("rename", start_rename);
    cut_case("delete", start_delete);
    cut_case("replace", start_replace);
    cut_case("copy", start_copy);
    save(&cut_card, "old two sim");
    cut_case("copy over the last one", start_copy);

    /* the folder's first sector is full: it grows */
    unit();
    make_files(41);
    save(&cut_card, "old two");
    cut_case("save, folder grows", start_save);
    cut_case("rename across folder sectors", start_rename);
}

/* ---- the PC ---- */

static uint32_t breaths, got_in;

/* the PC writes to the FAT while the unit writes */
static void meddle(void)
{
    static uint8_t junk[DRIVE_SECTOR_SIZE];

    memset(junk, 0x5A, sizeof junk);
    breaths++;
    pc_writing = true;
    got_in += app_usb_write(1, junk);
    pc_writing = false;
}

static void test_pc_between_sectors(void)
{
    static card_t a;

    make_classic(&a, 3, 4);
    unit();
    fake_usb = true;
    fake_breathe = meddle;
    breaths = got_in = 0;
    save(&a, "x");
    CHECK(!cards_rename("x.nfc", "y"), "rename");
    run_op();
    CHECK(!cards_error() && !cards_load("y.nfc"), "renamed: %s", cards_error());
    run_op();
    CHECK(!cards_error() && equal(&a, memcard()), "loaded: %s", cards_error());
    CHECK(!cards_delete("y.nfc"), "delete");
    run_op();
    fake_breathe = NULL;
    CHECK(!cards_error() && breaths && !got_in, "%u breaths, %u PC writes taken", (unsigned)breaths, (unsigned)got_in);
}

void test_pc(void)
{
    static card_t a;
    bool changed = false;

    test_pc_between_sectors();
    make_classic(&a, 3, 4);
    unit();
    fake_usb = true;
    set_card(&a);
    pc_write();
    uint64_t before = drive_picture(0, 0);
    CHECK(!cards_save("x") && cards_busy(), "save");
    for (int i = 0; i < 30 && cards_busy(); i++) {
        CHECK(cards_waiting() && app_medium_present(), "waits, medium there");
        pc_write();
        app_ms(500);
    }
    CHECK(!cards_busy() && cards_error() && !strcmp(TX(cards_error()), "the PC is using the drive"), "gives up: %s",
          cards_error());
    CHECK(drive_picture(0, 0) == before && app_medium_present(), "nothing changed");

    /* the PC stops */
    CHECK(!cards_save("x"), "save");
    for (int i = 0; i < 6; i++) {
        pc_write();
        app_ms(500);
    }
    uint32_t t = fake_now;
    while (cards_waiting())
        tick(10);
    CHECK(fake_now - t >= 1400 && fake_now - t <= 1600, "2 s after the last write: %u", fake_now - t + 500);
    CHECK(!app_medium_present() && !app_usb_write(1500, pc_sector), "hidden");
    uint32_t hidden = fake_now;
    run_op();
    CHECK(!cards_error(), "saved: %s", cards_error());
    app_ms(10000);
    CHECK(!app_medium_present(), "hidden until the PC has been told");
    CHECK(!pc_poll(0), "told");
    app_ms(20);
    CHECK(pc_poll(&changed) && changed, "back, and changed");
    changed = false;
    CHECK(pc_poll(&changed) && !changed, "once");

    /* told at once: still hidden for 1.5 s */
    CHECK(!cards_delete("x.nfc"), "delete");
    while (cards_waiting())
        tick(10);
    hidden = fake_now;
    while (!pc_poll(&changed))
        tick(10);
    CHECK(fake_now - hidden >= SESSION_HIDE_MS && fake_now - hidden < SESSION_HIDE_MS + 200 && changed, "hidden %u ms",
          fake_now - hidden);

    /* the cable goes: no PC to tell */
    CHECK(!cards_save("y"), "save");
    run_op();
    fake_usb = false;
    app_ms(20);
    CHECK(app_medium_present(), "released without a cable");

    /* off while it waits: nothing is written; off while it writes: after it */
    unit();
    fake_usb = true;
    set_card(&a);
    pc_write();
    CHECK(!cards_save("z"), "save");
    app_later(ACTION_OFF);
    CHECK(!cards_busy() && cards_error(), "stopped");
    app_ms(1000);
    CHECK(fake_offs == 1, "off");

    unit();
    set_card(&a);
    CHECK(!cards_save("z"), "save");
    tick(10);
    app_later(ACTION_OFF);
    CHECK(app_format() && app_setup(), "no job meanwhile");
    for (int i = 0; i < 1000 && !fake_offs; i++) {
        tick(500);
        CHECK(!fake_offs || !cards_busy(), "off before the file was done");
    }
    CHECK(!cards_error() && get_file("cards/z.nfc", text, sizeof text) > 100 && fake_offs == 1, "saved, then off");
}

/* ---- commands ---- */

const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    uint32_t t = fake_now;
    while (cmd_busy()) {
        tick(10);
        cmd_step();
    }
    CHECK(fake_now - t <= 2000, "an answer took %u ms", fake_now - t);
    return out;
}

/* two writers at once, the PC asking meanwhile, the cable going */
void test_session(void)
{
    bool changed = false;

    unit();
    fake_usb = true;
    app_ms(SESSION_QUIET_MS);
    CHECK(session_quiet() && app_medium_present(), "quiet");
    pc_write();
    CHECK(!session_quiet(), "the PC writes");
    app_ms(SESSION_QUIET_MS);
    CHECK(session_quiet(), "quiet again");

    session_refused();
    session_begin(SESSION_CARDS, fake_now);
    CHECK(!app_medium_present() && !app_usb_write(1500, pc_sector), "hidden");
    app_ms(SESSION_HIDE_MS);
    CHECK(!app_medium_present(), "a refusal before the hiding does not count");
    CHECK(!pc_poll(0), "told");
    app_ms(100);
    CHECK(!app_medium_present(), "hidden while one writes");
    session_show();
    CHECK(session_hidden(), "not shown while one writes");
    session_begin(SESSION_KEYS, fake_now);
    session_end(SESSION_CARDS);
    app_ms(500);
    session_end(SESSION_KEYS);
    app_ms(SESSION_HIDE_MS + 500);
    CHECK(!app_medium_present(), "told before the second began: hidden");
    CHECK(!pc_poll(0), "told again");
    tick(10);
    CHECK(pc_poll(&changed) && app_medium_present(), "back once both ended");

    /* told at once: hidden for SESSION_HIDE_MS from the last start */
    session_begin(SESSION_CARDS, fake_now);
    uint32_t t = fake_now;
    pc_poll(0);
    session_end(SESSION_CARDS);
    while (!pc_poll(0) && fake_now - t < 5000)
        tick(10);
    CHECK(fake_now - t >= SESSION_HIDE_MS && fake_now - t < SESSION_HIDE_MS + 100, "hidden %u ms", fake_now - t);

    /* no cable: shown once nobody writes, without being told */
    session_begin(SESSION_REPORT, fake_now);
    fake_usb = false;
    app_ms(100);
    CHECK(session_hidden(), "shown while one writes");
    session_end(SESSION_REPORT);
    tick(10);
    CHECK(!session_hidden() && app_medium_present(), "shown without a cable");
    CHECK(session_quiet(), "no PC: quiet");
}

void test_commands_saved(void)
{
    static card_t a, b;

    make_classic(&a, 3, 4);
    memcpy(a.id.uid, "\x01\x02\x03\x04", 4);
    make_em(&b, 64);
    unit();
    SAYS("save", "error no card to save");
    SAYS("cards", "ok");
    CHECK(!strcmp(out, "ok\r\n"), "no cards: %s", out);
    set_card(&a);
    SAYS("card", "file none\r\nok");
    SAYS("save", "1K 01020304.nfc\r\nok");
    SAYS("card", "file 1K 01020304.nfc\r\nok");
    SAYS("save front  door", "front  door.nfc\r\nok");
    SAYS("save  My door (2) ", "My door (2).nfc\r\nok");
    SAYS("save a.b", "error bad name");
    set_card(&b);
    SAYS("card", "file none");
    SAYS("load front  door.nfc", "error the card in memory is not saved");
    SAYS("load front  door.nfc ok", "ok");
    SAYS("card", "state done\r\ntype Mifare Classic 1K\r\nuid 01020304");
    CHECK(!strstr(out, "side ") && strstr(out, "file front  door.nfc"), "card: %s", out);
    SAYS("card keys", "ok");
    SAYS("card data", "ok");
    SAYS("cards", "1 1K 01020304.nfc 1K\r\n2 front  door.nfc 1K\r\n3 My door (2).nfc 1K\r\nok");
    SAYS("rename front  door.nfc Back door", "ok");
    SAYS("rename My door (2).nfc Back door", "error name exists");
    SAYS("card", "file error name exists");
    SAYS("rename Back door.nfc", "error rename <file> <name>");
    SAYS("rename nothing.nfc x", "error no such file");
    SAYS("delete Back door.nfc", "error needs ok");
    SAYS("cards", "Back door.nfc");
    SAYS("delete Back door.nfc ok", "ok");
    SAYS("card", "file none");
    SAYS("cards", "1 1K 01020304.nfc 1K\r\n2 My door (2).nfc 1K\r\nok");
    SAYS("load", "error which file");
    SAYS("load x.nfc ok", "error no such file");
    SAYS("save x y z", "x y z.nfc\r\nok");

    /* with a PC writing: ok at once, the card says how it went */
    fake_usb = true;
    pc_write();
    set_card(&b);
    uint32_t t = fake_now;
    SAYS("save later", "ok");
    CHECK(fake_now == t && !strstr(out, "later.rfid"), "at once: %s", out);
    SAYS("card", "file saving");
    SAYS("save again", "error busy");
    SAYS("cards", "error busy");
    app_ms(5000);
    SAYS("card", "file later.rfid");
    pc_poll(0); /* the PC notices, so it can write again */
    app_ms(2000);
    pc_write();
    SAYS("delete later.rfid ok", "ok");
    for (int i = 0; i < 30; i++) {
        pc_write();
        app_ms(500);
    }
    SAYS("card", "file error the PC is using the drive");

    /* 500 files: no answer takes longer than 2 s */
    unit();
    make_files(500);
    say("cards");
    uint32_t lines = 0;
    for (const char *p = out; *p; p++)
        lines += *p == '\n';
    CHECK(lines == 501, "500 files: %u lines", lines);
    static char longest[400];
    strcpy(longest, "delete ");
    memset(longest + 7, 'q', 240);
    strcpy(longest + 247, ".nfc ok");
    SAYS(longest, "error no such file");
}

/* ---- errors of the flash ---- */

#define JOURNAL_LBA 1500u
#define HELD(lba)   (spi + OK_DRIVE_OFF + (lba) * DRIVE_SECTOR_SIZE)

static uint8_t old_sector[DRIVE_SECTOR_SIZE], new_sector[DRIVE_SECTOR_SIZE];

static bool collect(void)
{
    return journal_begin() && journal_write(JOURNAL_LBA, new_sector);
}

/* what a start finds: the sector as before or as written */
static bool after_start(const uint8_t *want)
{
    journal_recover();
    return !journal_pending() && !memcmp(HELD(JOURNAL_LBA), want, DRIVE_SECTOR_SIZE);
}

static void journal_clean(void)
{
    fail_read = fail_erase = fail_program = -1;
    fail_more = false;
    journal_recover();
    memcpy(HELD(JOURNAL_LBA), old_sector, DRIVE_SECTOR_SIZE);
}

void test_journal_errors(void)
{
    unit();
    for (uint32_t i = 0; i < DRIVE_SECTOR_SIZE; i++)
        old_sector[i] = (uint8_t)rnd(), new_sector[i] = (uint8_t)rnd();

    /* the commit fails: nothing of it at the next start, also with the record whole */
    long *const kinds[] = {&fail_erase, &fail_program, &fail_read};
    for (uint32_t k = 0; k < 3; k++) {
        journal_clean();
        CHECK(collect(), "collect %u", (unsigned)k);
        *kinds[k] = 0;
        CHECK(!journal_commit() && !journal_pending(), "commit %u", (unsigned)k);
        CHECK(after_start(old_sector), "failed commit %u was replayed", (unsigned)k);
    }

    /* and the record cannot be voided either: it is tried again before anything else */
    journal_clean();
    CHECK(collect(), "collect");
    fail_read = 0;
    fail_program = 1; /* the record goes, its voiding does not */
    fail_erase = 1;
    fail_more = true;
    CHECK(!journal_commit(), "commit");
    CHECK(journal_pending() && !journal_apply_step() && !journal_begin(), "the stale record is not forgotten");
    fail_read = fail_erase = fail_program = -1;
    fail_more = false;
    CHECK(journal_apply_step() && !journal_pending() && after_start(old_sector), "voided later");

    /* a whole record left behind: gone before its slots are used again */
    journal_clean();
    CHECK(collect() && journal_commit(), "commit");
    static uint8_t record[OK_SPI_PAGE];
    memcpy(record, spi + OK_RESERVED_OFF, sizeof record);
    while (journal_pending())
        CHECK(journal_apply_step(), "apply");
    memcpy(spi + OK_RESERVED_OFF, record, sizeof record);
    CHECK(journal_begin(), "begin");
    journal_abort();
    memcpy(HELD(JOURNAL_LBA), old_sector, DRIVE_SECTOR_SIZE);
    CHECK(after_start(old_sector), "a stale record was replayed");

    /* a slot that has gone bad is not copied */
    journal_clean();
    CHECK(collect() && journal_commit(), "commit");
    spi[OK_RESERVED_OFF + OK_SPI_SECTOR + 100] ^= 1;
    CHECK(!journal_apply_step() && journal_pending() && !memcmp(HELD(JOURNAL_LBA), old_sector, DRIVE_SECTOR_SIZE),
          "a bad slot was copied");
    CHECK(after_start(old_sector), "and not at the start");

    /* a slot that does not take the data */
    journal_clean();
    CHECK(journal_begin(), "begin");
    fail_read = 1; /* the slot holds other data: one read to see that, then the check */
    CHECK(!journal_write(JOURNAL_LBA, old_sector), "a slot that was not checked");
    journal_abort();

    /* a read that fails at the start: the commit is not given up */
    journal_clean();
    CHECK(collect() && journal_commit(), "commit");
    fail_read = 1;
    journal_recover();
    while (journal_pending())
        CHECK(journal_apply_step(), "apply");
    CHECK(!memcmp(HELD(JOURNAL_LBA), new_sector, DRIVE_SECTOR_SIZE), "lost to one read error");
    journal_clean();
}

/* ---- the two copies of the table ---- */

static uint32_t fat_at(uint32_t copy)
{
    volume_mount();
    const FATFS *fs = volume_fs();
    uint32_t at = OK_DRIVE_OFF + ((uint32_t)fs->fatbase + copy * fs->fsize) * DRIVE_SECTOR_SIZE;
    volume_unmount();
    return at;
}

static bool mounts_as(const uint8_t *fat1, const uint8_t *fat2, uint32_t first, uint32_t second)
{
    bool ok = volume_mount();
    volume_unmount();
    return ok && !memcmp(spi + first, fat1, DRIVE_SECTOR_SIZE) && !memcmp(spi + second, fat2, DRIVE_SECTOR_SIZE);
}

void test_fat_copies(void)
{
    static card_t c;
    static uint8_t good[DRIVE_SECTOR_SIZE], torn[DRIVE_SECTOR_SIZE], other[DRIVE_SECTOR_SIZE];

    unit();
    make_classic(&c, 3, 4);
    save(&c, "a");
    uint32_t first = fat_at(0), second = fat_at(1);
    CHECK(second == first + DRIVE_SECTOR_SIZE, "one sector each");
    memcpy(good, spi + first, sizeof good);
    CHECK(!memcmp(good, spi + second, sizeof good), "two equal copies");

    /* erased; cut off while programmed; half erased; a number out of range */
    for (uint32_t k = 0; k < 4; k++) {
        memcpy(torn, good, sizeof torn);
        if (k == 0)
            memset(torn, 0xFF, sizeof torn);
        else if (k == 1)
            memset(torn + OK_SPI_PAGE, 0xFF, sizeof torn - OK_SPI_PAGE);
        else if (k == 2)
            for (uint32_t i = 0; i < sizeof torn; i += 3)
                torn[i] = 0xFF;
        else
            torn[6] = 0x00, torn[7] = (uint8_t)((torn[7] & 0x0F) | 0x00), torn[6] = 0x01, torn[7] &= 0xF0;
        memcpy(spi + first, torn, sizeof torn);
        CHECK(mounts_as(good, good, first, second), "torn %u: not repaired", (unsigned)k);
        CHECK(!cards_load("a.nfc"), "load");
        run_op();
        CHECK(!cards_error(), "torn %u: %s", (unsigned)k, cards_error());

        /* the second copy torn: nothing to do; both: nothing to take from */
        memcpy(spi + second, torn, sizeof torn);
        CHECK(mounts_as(good, torn, first, second), "torn %u: second", (unsigned)k);
        memcpy(spi + first, torn, sizeof torn);
        CHECK(mounts_as(torn, torn, first, second), "torn %u: both", (unsigned)k);
        memcpy(spi + first, good, sizeof good);
        memcpy(spi + second, good, sizeof good);
    }

    /* both sound and different: the PC may be between them */
    memcpy(other, good, sizeof other);
    other[150] = 0xFF;
    other[151] |= 0x0F; /* one more cluster taken */
    CHECK(memcmp(other, good, sizeof other), "another table");
    memcpy(spi + second, other, sizeof other);
    CHECK(mounts_as(good, other, first, second), "two sound copies");
    memcpy(spi + second, good, sizeof good);

    /* the PC has just written: left alone */
    memset(spi + first, 0xFF, sizeof good);
    memset(torn, 0xFF, sizeof torn);
    pc_write();
    CHECK(mounts_as(torn, good, first, second), "written to under the PC");
    fake_now += 3000;
    CHECK(mounts_as(good, good, first, second), "once it is quiet");

    /* power cut at every write of the repair */
    memset(spi + first, 0xFF, sizeof good);
    fake_snapshot();
    fake_arm(-1, 0);
    CHECK(mounts_as(good, good, first, second), "repair");
    long total = ops, runs = 0;
    for (long cut = 0; cut < total; cut++) {
        for (int half = 0; half < 2; half++, runs++) {
            fake_restore();
            fake_arm(cut, half);
            if (setjmp(power_lost) == 0)
                volume_mount();
            fake_arm(-1, 0);
            volume_unmount();
            CHECK(mounts_as(good, good, first, second), "cut %ld/%d", cut, half);
        }
    }
    CHECK(total > 1, "%ld writes", total);
    printf("  %-44s %5ld cut runs\n", "table repair", runs);
}

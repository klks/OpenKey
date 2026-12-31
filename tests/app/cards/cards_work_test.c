/* SPDX-License-Identifier: MIT */
/* A wrecked drive, and the work area beside an update or a format. */
#include "cards_test.h"
#include "fake_text.h"
#include "session.h"

/* ---- a wrecked drive ---- */

/* everything ends, nothing is written outside the drive and the journal */
void test_wrecked(void)
{
    static uint8_t good[0x40000], outside[0x200000];
    static card_t a;
    uint8_t *d = spi + OK_DRIVE_OFF;
    uint32_t listed = 0, saved = 0;
    char name[256];

    unit();
    make_classic(&a, 3, 4);
    make_files(45);
    save(&a, "old one");
    memcpy(good, d, sizeof good);
    memcpy(outside, spi, sizeof outside);
    for (int round = 0; round < 1500; round++) {
        memcpy(d, good, sizeof good);
        /* the FATs, the root folder or the folder of the cards */
        static const uint32_t where[] = {0x1000, 0x1000, 0x3000, 0x7000, 0x8000, 0x9000, 0};
        for (int k = 0; k < 1 + (int)(rnd() % 40); k++) {
            uint32_t at = where[rnd() % 7] + rnd() % (round % 2 ? 64 : 4096);
            d[at] = rnd() % 3 ? (uint8_t)rnd() : 0xFF;
        }
        cards_scan("old one.nfc");
        run_scan();
        listed += cards_count() > 0;
        for (uint32_t i = 0; i < cards_count(); i += 7)
            cards_name(i, name, sizeof name);
        static const char *const files[] = {"old one.nfc", "EM4100 FF00260001.nfc"};
        const char *file = files[rnd() % 2];
        switch (rnd() % 4) {
        case 0:
            set_card(&a);
            if (!cards_save("new"))
                run_op();
            saved += !cards_error();
            break;
        case 1:
            if (!cards_rename(file, "other"))
                run_op();
            break;
        case 2:
            if (!cards_delete(file))
                run_op();
            break;
        default:
            if (!cards_load(file))
                run_op();
        }
    }
    CHECK(!memcmp(outside, spi, OK_RESERVED_OFF) &&
              !memcmp(outside + OK_RESERVED_OFF + OK_RESERVED_SIZE, spi + OK_RESERVED_OFF + OK_RESERVED_SIZE,
                      OK_DRIVE_OFF - OK_RESERVED_OFF - OK_RESERVED_SIZE),
          "written outside");
    printf("  %-44s %5u of 1500 still listed, %u saved\n", "wrecked drives", listed, saved);
}

/* ---- the work area: an update or a format beside the list, a load, a save ---- */

img_t sib_a, sib_b; /* same block count; 0 and 1 are equal, so a second copy carries them */

static uint8_t *read_all(const char *dir, const char *name, const char *ext, uint32_t *len)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.%s", dir, name, ext);
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    *len = (uint32_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc(*len);
    if (fread(p, 1, *len, f) != *len)
        exit(2);
    fclose(f);
    return p;
}

img_t image(const char *dir, const char *name)
{
    img_t i;
    uint32_t n;

    i.bin = read_all(dir, name, "bin", &i.len);
    i.uf2 = read_all(dir, name, "uf2", &n);
    i.blocks = n / 512;
    return i;
}

/* one 4 KB write of the PC: the blocks from "from" on */
static void pc_part(const img_t *i, uint32_t from)
{
    static uint8_t sector[DRIVE_SECTOR_SIZE];

    memset(sector, 0, sizeof sector);
    for (uint32_t k = 0; k < 8 && from + k < i->blocks; k++)
        memcpy(sector + 512 * k, i->uf2 + 512u * (from + k), 512);
    pc_writing = true;
    CHECK(app_usb_write(1400 + from / 8, sector), "an update write refused");
    pc_writing = false;
}

static void pc_copy(const img_t *i, uint32_t from)
{
    for (; from < i->blocks; from += 8)
        pc_part(i, from);
}

/* past the write counter: only the work area tells */
static void blocks_in(const img_t *i, uint32_t from, uint32_t to)
{
    for (; from < to && from < i->blocks; from++)
        update_block(i->uf2 + 512u * from, fake_now);
}

static void arrived(const img_t *i, const char *what)
{
    CHECK(update_state() == UPDATE_READY && !memcmp(spi + OK_NEW_OFF, i->bin, i->len), "%s: update %d, %s", what,
          (int)update_state(), update_state() == UPDATE_BAD ? update_reason() : "content");
}

/* a unit with an app already copied, so that the next one takes the carry path */
static void unit_updating(uint32_t files)
{
    unit();
    make_files(files);
    pc_copy(&sib_a, 0);
    arrived(&sib_a, "first copy");
}

static char listing[32768], listing_now[32768];

/* the list as it stands, without asking for a new one */
static void list_read(char *out)
{
    char name[256];
    size_t n = 0;

    CHECK(cards_listed(), "not listed");
    out[0] = 0;
    for (uint32_t i = 0; i < cards_count() && n < sizeof listing - 300; i++) {
        CHECK(cards_name(i, name, sizeof name), "name %u", i);
        n += (size_t)snprintf(out + n, sizeof listing - n, "%s:%d\n", name, (int)cards_kind(i));
    }
}

static void list_now(char *out)
{
    cards_scan(NULL);
    run_scan();
    list_read(out);
}

static void list_same(const char *what)
{
    list_now(listing_now);
    CHECK(!strcmp(listing, listing_now), "%s: the list differs", what);
}

static void list_gone(const char *what)
{
    char name[256];

    CHECK(!cards_listed() && !cards_count() && !cards_more() && cards_found() < 0, "%s: still listed", what);
    CHECK(!cards_name(0, name, sizeof name) && cards_kind(0) == CARDFILE_UNKNOWN, "%s: still has rows", what);
}

void test_work_list(void)
{
    /* shown */
    unit_updating(40);
    list_now(listing);
    CHECK(work_mine(WORK_LIST), "the list's area");
    pc_part(&sib_b, 0);
    CHECK(work_mine(WORK_UPDATE) && update_state() == UPDATE_RECEIVING, "no carry");
    list_gone("update");
    cards_scan(NULL);
    for (int i = 0; i < 100; i++)
        tick(10);
    CHECK(cards_scanning() && work_mine(WORK_UPDATE), "the list does not wait for the update");
    list_gone("waiting");
    pc_copy(&sib_b, 8);
    arrived(&sib_b, "beside a list");
    list_same("after an update");

    /* being read */
    unit_updating(200);
    list_now(listing);
    cards_scan(NULL);
    tick(1);
    tick(1);
    CHECK(cards_scanning() && work_mine(WORK_LIST), "not in the middle of the walk");
    pc_part(&sib_b, 0);
    tick(10);
    CHECK(cards_scanning() && work_mine(WORK_UPDATE), "the walk does not wait");
    pc_copy(&sib_b, 8);
    arrived(&sib_b, "during a walk");
    run_scan();
    CHECK(cards_count() == 200, "read again: %u", cards_count());
    list_read(listing_now);
    CHECK(!strcmp(listing, listing_now), "after a walk: the list differs");

    /* taken without a write being counted, shown and being read */
    unit_updating(200);
    list_now(listing);
    blocks_in(&sib_b, 0, 3);
    CHECK(work_mine(WORK_UPDATE), "no carry");
    list_gone("blocks alone");
    blocks_in(&sib_b, 3, sib_b.blocks);
    list_same("after blocks alone");
    unit_updating(200);
    list_now(listing);
    cards_scan(NULL);
    tick(1);
    tick(1);
    blocks_in(&sib_b, 0, sib_b.blocks);
    arrived(&sib_b, "blocks during a walk");
    run_scan();
    list_read(listing_now);
    CHECK(!strcmp(listing, listing_now), "a walk that lost its area: the list differs");
}

void test_work_load(void)
{
    static card_t big, other;

    make_classic(&big, 0, 4);
    make_classic(&other, 3, 7);
    for (int counted = 0; counted < 2; counted++) {
        unit_updating(10);
        save(&big, "big");
        list_now(listing);
        set_card(&other);
        CHECK(!cards_load("big.nfc"), "load");
        for (int i = 0; i < 4; i++)
            tick(10);
        CHECK(cards_busy() && work_mine(WORK_CARD), "not in the middle of a load");
        if (counted)
            pc_part(&sib_b, 0);
        else
            blocks_in(&sib_b, 0, 8);
        CHECK(work_mine(WORK_UPDATE), "no carry");
        run_op();
        CHECK(cards_error() && !strcmp(TX(cards_error()), "the PC is using the drive"), "load: %s",
              cards_error() ? cards_error() : "done");
        CHECK(equal(&other, memcard()), "the card in memory changed");
        if (counted)
            pc_copy(&sib_b, 8);
        else
            blocks_in(&sib_b, 8, sib_b.blocks);
        arrived(&sib_b, "beside a load");
        list_same("after a load");
        CHECK(!cards_load("big.nfc"), "load again");
        run_op();
        CHECK(!cards_error() && equal(&big, memcard()), "loaded: %s", cards_error() ? cards_error() : "differs");
        list_same("after the second load");
    }
}

/* a save that waits for the PC has its copy in the area */
void test_work_save(void)
{
    static card_t a, b;

    make_classic(&a, 0, 4);
    make_classic(&b, 3, 4);
    for (int changed = 0; changed < 2; changed++) {
        unit_updating(10);
        fake_usb = true;
        set_card(&a);
        CHECK(!cards_save("w"), "save");
        tick(10);
        CHECK(cards_waiting() && work_mine(WORK_CARD), "not waiting");
        pc_part(&sib_b, 0);
        CHECK(work_mine(WORK_UPDATE), "no carry");
        app_ms(SESSION_QUIET_MS + 100);
        CHECK(!session_quiet() && cards_waiting(), "an update coming: not quiet");
        if (changed)
            set_card(&b);
        pc_copy(&sib_b, 8);
        arrived(&sib_b, "beside a save");
        run_op();
        if (changed) {
            CHECK(cards_error() && get_file("cards/w.nfc", text, sizeof text) < 0, "saved another card");
            continue;
        }
        CHECK(!cards_error(), "save: %s", cards_error());
        int32_t n = get_file("cards/w.nfc", text, sizeof text);
        CHECK(n > 0 && !parse(text, (size_t)n, FILE_NFC, 512) && equal(&a, &parsed), "the saved file differs");
        list_now(listing);
        CHECK(strstr(listing, "w.nfc"), "not listed: %s", listing);
    }
}

static void run_format(void)
{
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        tick(10);
    CHECK(!job_error(), "format: %s", job_error());
}

void test_work_format(void)
{
    static card_t a;

    make_classic(&a, 3, 4);
    for (int walking = 0; walking < 2; walking++) {
        unit();
        make_files(200);
        list_now(listing);
        if (walking) {
            cards_scan(NULL);
            tick(1);
            tick(1);
        }
        CHECK(!app_format(), "format");
        CHECK(cards_load("x.nfc") && cards_save("x") && cards_delete("x.nfc"), "a card operation during a format");
        run_format();
        CHECK(work_mine(WORK_FORMAT) || work_mine(WORK_LIST), "the area after a format");
        if (!walking)
            list_gone("format");
        run_scan();
        list_now(listing_now);
        CHECK(!listing_now[0], "cards after a format: %.100s", listing_now);
        make_files(30);
        list_now(listing);
        CHECK(cards_count() == 30, "%u listed", cards_count());
    }
    unit();
    set_card(&a);
    CHECK(!cards_save("x"), "save");
    CHECK(app_format() && work_mine(WORK_CARD), "a format during a card operation");
    run_op();
    CHECK(!cards_error(), "save: %s", cards_error());
}

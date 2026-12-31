/* SPDX-License-Identifier: MIT */
/* The user's key lists (docs/KEYS.md): the files of keys/, the copy outside the drive, and the copy
 * in use by READ, ERASE, WRITE and "keys list". */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cards.h"
#include "cmd.h"
#include "crc32.h"
#include "erase.h"
#include "fake.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_text.h"
#include "ff.h"
#include "input.h"
#include "iso14443a.h"
#include "keylist.h"
#include "keymem.h"
#include "memcard.h"
#include "settings.h"
#include "mfc.h"
#include "ok_layout.h"
#include "state.h"
#include "ok_spi.h"
#include "plat.h"
#include "reading.h"
#include "sectors.h"
#include "volume.h"
#include "write.h"

int keylist_suite(void);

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

#define COPY_AT  (OK_RESERVED_OFF + 0x40000u)
#define SLOT_AT(i) (COPY_AT + (i) * 8u * OK_SPI_SECTOR)
#define TABLE_AT SLOT_AT(2u)

static const uint8_t secret_a[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, secret_b[6] = {0x66, 0x55, 0x44, 0x33, 0x22, 0x11};

static void app_ms(uint32_t ms)
{
    for (uint32_t end = fake_now + ms; fake_now < end;) {
        fake_now += 1;
        app_step(fake_now, true);
    }
}

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    for (const char *p = line; *p; p++)
        cmd_byte((uint8_t)*p);
    cmd_byte('\n');
    for (int i = 0; i < 2000; i++) {
        cmd_step();
        app_ms(1);
    }
    return out;
}

/* ---- the drive, written as a PC would ---- */

static FATFS pc;

static void pc_mount(void)
{
    volume_unmount();
    CHECK(f_mount(&pc, "", 1) == FR_OK, "mount");
}

static void pc_done(void)
{
    f_mount(0, "", 0);
    keylist_dirty();
}

static void put(const char *path, const char *text, uint32_t len)
{
    static FIL f;
    UINT n = 0;

    CHECK(f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK, "open %s", path);
    CHECK(f_write(&f, text, len, &n) == FR_OK && n == len, "write %s", path);
    f_close(&f);
}

static void file(const char *path, const char *text)
{
    pc_mount();
    put(path, text, (uint32_t)strlen(text));
    pc_done();
    app_ms(20);
}

static void gone(const char *path)
{
    pc_mount();
    CHECK(f_unlink(path) == FR_OK, "unlink %s", path);
    pc_done();
    app_ms(20);
}

/* a unit with an empty drive */
static void unit(void)
{
    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    ok_layout_create();
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    input_init(0);
    app_init();
    cmd_init();
    CHECK(!app_format(), "format");
    for (uint32_t i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        app_ms(10);
    app_ms(20);
}

static bool copy_blank(void)
{
    for (uint32_t i = 0; i < OK_SPI_SECTOR; i++) {
        if (spi[SLOT_AT(0) + i] != 0xFF || spi[SLOT_AT(1) + i] != 0xFF)
            return false;
    }
    return true;
}

static bool holds(uint32_t i, const uint8_t want[6])
{
    uint8_t k[6];

    return keylist_key(i, k) && !memcmp(k, want, 6);
}

/* key number i of a list made here */
static void made(uint32_t i, uint8_t k[6])
{
    uint8_t v[6] = {0x5A, 0x01, 0, (uint8_t)(i >> 8), (uint8_t)i, 0x77};
    memcpy(k, v, 6);
}

static uint32_t list_text(char *to, uint32_t from, uint32_t n)
{
    uint32_t len = 0;

    for (uint32_t i = from; i < from + n; i++)
        len += (uint32_t)sprintf(to + len, "5A0100%02X%02X77\n", (unsigned)(i >> 8), (unsigned)(i & 0xFF));
    return len;
}

/* ---- the files ---- */

static void test_none(void)
{
    unit();
    CHECK(!keylist_count() && !keylist_stale() && !keylist_error() && copy_blank(), "no list: %u", (unsigned)keylist_count());
    file("keys/note.md", "112233445566\n");
    CHECK(!keylist_count() && !keylist_info()->files && copy_blank(), "another extension");
}

static void test_parse(void)
{
    static const uint8_t k1[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, k2[6] = {0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45},
                         k3[6] = {0x66, 0x55, 0x44, 0x33, 0x22, 0x11}, k4[6] = {0x26, 0x12, 0xC6, 0xDE, 0x84, 0xCA},
                         k5[6] = {0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};

    unit();
    file("keys/a.txt", "\xEF\xBB\xBF" "112233445566\r\n"
                       "\r\n"
                       "   \r\n"
                       "# AABBCCDDEEFF\r\n"
                       "  abcdef012345   door 3\r\n"
                       "665544332211#back\n"
                       "11223344556\n"          /* short */
                       "1122334455667\n"        /* long */
                       "112233445566x\n"        /* no end */
                       "hello\n"
                       "11 22 33 44 55 66\n"
                       "112233445566\n"         /* twice */
                       "FFFFFFFFFFFF\n"         /* built in */
                       "a0a1a2a3a4a5;MAD\n"     /* built in */
                       "2612C6DE84CA\n"         /* built in only for 18 sectors */
                       "0A0B0C0D0E0F");         /* no newline */
    const keylist_info_t *k = keylist_info();
    CHECK(k->files == 1 && k->count == 5 && k->bad == 5 && k->dup == 3 && !k->over, "files %u keys %u bad %u dup %u over %u",
          (unsigned)k->files, (unsigned)k->count, (unsigned)k->bad, (unsigned)k->dup, (unsigned)k->over);
    CHECK(holds(0, k1) && holds(1, k2) && holds(2, k3) && holds(3, k4) && holds(4, k5), "keys");
    uint8_t none[6];
    CHECK(!keylist_key(5, none), "past the end");

    /* .dic and capitals; folders and the hidden files of a Mac are not lists */
    pc_mount();
    put("keys/b.DIC", "A1A2A3A4A5A6\n112233445566\n", 26);
    put("keys/._a.txt", "junk\n", 5);
    CHECK(f_mkdir("keys/sub.txt") == FR_OK, "mkdir");
    pc_done();
    app_ms(20);
    CHECK(k->files == 2 && k->count == 6 && k->bad == 5 && k->dup == 4, "two: files %u keys %u bad %u dup %u",
          (unsigned)k->files, (unsigned)k->count, (unsigned)k->bad, (unsigned)k->dup);

    const char *s = say("keys list");
    CHECK(strstr(s, "files 2") && strstr(s, "keys 6 of 4000") && strstr(s, "bad lines 5") && strstr(s, "duplicates 4") &&
              strstr(s, "limit none") && strstr(s, "up to date") && strstr(s, "ok\r\n"),
          "keys list:\n%s", s);
}

static void test_limits(void)
{
    static char text[KEYLIST_BYTES + 20000];
    uint8_t k[6];

    unit();
    uint32_t len = list_text(text, 0, 3000);
    pc_mount();
    put("keys/a.txt", text, len);
    len = list_text(text, 2950, 1200); /* 50 of them again */
    put("keys/b.txt", text, len);
    pc_done();
    app_ms(20);
    const keylist_info_t *info = keylist_info();
    CHECK(info->count == KEYLIST_MOST && info->over == KEYLIST_OVER_KEYS && info->dup == 50, "keys %u dup %u over %u",
          (unsigned)info->count, (unsigned)info->dup, (unsigned)info->over);
    uint32_t wrong = 0;
    for (uint32_t i = 0; i < KEYLIST_MOST; i++) {
        made(i, k);
        wrong += !holds(i, k);
    }
    CHECK(!wrong, "%u keys wrong", (unsigned)wrong);
    CHECK(strstr(say("keys list"), "limit keys"), "%s", out);

    unit();
    pc_mount();
    for (uint32_t i = 0; i < 20; i++) {
        char path[32];
        snprintf(path, sizeof path, "keys/%02u.txt", (unsigned)i);
        len = list_text(text, i, 1);
        put(path, text, len);
    }
    pc_done();
    app_ms(20);
    CHECK(info->files == KEYLIST_FILES && info->count == KEYLIST_FILES && info->over == KEYLIST_OVER_FILES,
          "files %u keys %u over %u", (unsigned)info->files, (unsigned)info->count, (unsigned)info->over);

    /* too long: the line cut at the limit is not judged */
    unit();
    memset(text, '#', sizeof text);
    memcpy(text, "010203040507\n", 13);
    text[KEYLIST_BYTES - 8] = '\n';
    memcpy(text + KEYLIST_BYTES - 7, "0708090A0B0C\n", 13);
    memcpy(text + KEYLIST_BYTES + 5000, "\n111111111111\n", 14);
    pc_mount();
    put("keys/big.txt", text, sizeof text);
    put("keys/c.txt", "222222222222\n", 13);
    pc_done();
    app_ms(20);
    CHECK(info->count == 1 && !info->bad && info->over == KEYLIST_OVER_SIZE, "size: keys %u bad %u over %u",
          (unsigned)info->count, (unsigned)info->bad, (unsigned)info->over);
    CHECK(strstr(say("keys list"), "limit size"), "%s", out);
}

/* ---- the copy ---- */

static void test_copy(void)
{
    uint8_t k[6];

    unit();
    file("keys/a.txt", "112233445566\n");
    CHECK(keylist_count() == 1, "one");

    /* nothing differs: the flash is left alone */
    uint32_t generation = keylist_generation();
    long writes = spi_writes;
    keylist_dirty();
    app_ms(20);
    CHECK(!keylist_stale() && spi_writes == writes && keylist_generation() == generation, "rewritten");

    /* a restart takes it from the flash, before the drive is looked at */
    app_init();
    CHECK(keylist_count() == 1 && holds(0, secret_a), "after a restart");

    /* a broken copy is none, and is made again */
    spi[COPY_AT + 32] ^= 1;
    app_init();
    CHECK(!keylist_count() && !keylist_key(0, k), "broken copy");
    app_ms(20);
    CHECK(keylist_count() == 1 && holds(0, secret_a), "made again");

    /* the same size, another key */
    file("keys/a.txt", "665544332211\n");
    CHECK(holds(0, secret_b) && keylist_generation() != generation, "changed");

    /* a drive that is no volume: the old copy stays */
    drive_read(0, (uint8_t *)out);
    static uint8_t boot[DRIVE_SECTOR_SIZE], zero[DRIVE_SECTOR_SIZE];
    drive_read(0, boot);
    drive_write(0, zero);
    keylist_dirty();
    app_ms(20);
    CHECK(keylist_error() && keylist_count() == 1 && holds(0, secret_b), "wrecked drive");
    CHECK(strstr(say("keys list"), "drive not readable") && strstr(out, "keys 1 of"), "%s", out);
    drive_write(0, boot);

    gone("keys/a.txt");
    CHECK(!keylist_count() && !keylist_info()->files && copy_blank(), "deleted");

    /* no folder at all */
    file("keys/a.txt", "112233445566\n");
    pc_mount();
    CHECK(f_unlink("keys/a.txt") == FR_OK && f_unlink("keys") == FR_OK, "remove the folder");
    pc_done();
    app_ms(20);
    CHECK(!keylist_count() && !keylist_error(), "no folder");

    /* format */
    unit();
    file("keys/a.txt", "112233445566\n");
    CHECK(!app_format(), "format");
    for (uint32_t i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        app_ms(10);
    app_ms(20);
    CHECK(!keylist_count() && copy_blank(), "after a format");
}

/* a sector written by the PC, its content as it was */
static void pc_writes(void)
{
    static uint8_t sector[DRIVE_SECTOR_SIZE];

    CHECK(drive_read(1000, sector) && app_usb_write(1000, sector), "PC write");
}

static void test_pc_has_drive(void)
{
    unit();
    file("keys/a.txt", "112233445566\n");

    /* the PC changes a list and is still writing */
    pc_mount();
    put("keys/a.txt", "665544332211\n", 13);
    f_mount(0, "", 0);
    for (uint32_t i = 0; i < 6; i++) {
        pc_writes();
        app_ms(1000);
        CHECK(holds(0, secret_a) && keylist_stale(), "looked while the PC writes");
    }
    CHECK(strstr(say("keys list"), "not looked at yet"), "%s", out); /* say() takes 2 s */
    app_ms(100);
    CHECK(holds(0, secret_b) && !keylist_stale(), "not looked when quiet");

    /* without a PC there is nothing to wait for */
    fake_usb = false;
    pc_mount();
    put("keys/a.txt", "112233445566\n", 13);
    f_mount(0, "", 0);
    pc_writes();
    app_ms(5);
    CHECK(holds(0, secret_a), "no cable");
}

/* the list of saved cards is not lost when the lists are looked at */
static void test_beside_cards(void)
{
    unit();
    pc_mount();
    put("cards/x.nfc", "x", 1);
    put("keys/a.txt", "112233445566\n", 13);
    f_mount(0, "", 0);
    cards_scan(NULL);
    for (uint32_t i = 0; i < 100 && cards_scanning(); i++)
        app_ms(1);
    CHECK(cards_listed() && cards_count() == 1, "listed");
    keylist_dirty();
    app_ms(20);
    char name[32] = "";
    CHECK(keylist_count() == 1 && cards_listed() && cards_name(0, name, sizeof name) && !strcmp(name, "x.nfc"),
          "list lost: %s", name);
}

/* ---- in use ---- */

static void reading_to_end(void)
{
    uint32_t last = 0, back = 0;

    for (uint32_t i = 0; i < 2000000 && reading_active(); i++) {
        app_ms(1);
        uint32_t p = reading_state() == READ_READING ? reading_percent() : last;
        back += p < last;
        last = p;
    }
    CHECK(!reading_active(), "no end");
    CHECK(!back, "percent went back %u times", (unsigned)back);
}

static void read_card(void)
{
    CHECK(!app_read(WHERE_ALL), "read");
    reading_to_end();
}

/* sectors 1, 2 and 5 have keys that only a list holds */
static void own_card(void)
{
    static const uint8_t other[6] = {0x5A, 0x01, 0x00, 0x01, 0x8F, 0x77}; /* made(399) */
    static const uint8_t hidden_b[3] = {0x78, 0x77, 0x88}; /* key B is never read */

    fake_classic(16, 0, 4);
    fake_sector(1, secret_a, hidden_b, secret_b);
    fake_sector(2, secret_a, hidden_b, secret_b);
    fake_sector(5, other, hidden_b, other);
}

static void test_read(void)
{
    static char text[8000];

    unit();
    own_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 13 && mfc_sectors_read(memcard()) == 13, "without a list: %u",
          (unsigned)mfc_keys_found(memcard()));
    uint32_t plain = fake_logins;

    pc_mount();
    uint32_t len = list_text(text, 0, 400);
    len += (uint32_t)sprintf(text + len, "112233445566\n665544332211\n");
    put("keys/a.txt", text, len);
    pc_done();
    app_ms(20);
    CHECK(keylist_count() == 402, "keys %u", (unsigned)keylist_count());

    fake_logins = 0;
    read_card();
    const card_t *c = memcard();
    CHECK(mfc_keys_found(c) == 13 + 6 && mfc_sectors_read(c) == 16, "with the list: %u", (unsigned)mfc_keys_found(c));
    CHECK(!memcmp(c->key[1][0], secret_a, 6) && !memcmp(c->key[2][1], secret_b, 6), "keys of 1 and 2");
    CHECK(!memcmp(c->data + 16 * 4, fake_card.data + 16 * 4, 48), "data of sector 1");
    CHECK(!fake_violations && fake_all_off(), "left on");
    /* sectors 1 and 5 go through the list; 2 opens with the keys of 1 at once */
    CHECK(fake_logins > plain && fake_logins < 2500, "logins %u, without %u", (unsigned)fake_logins, (unsigned)plain);

    /* cancelled in the middle of a long sector */
    CHECK(!app_read(WHERE_ALL), "read");
    app_ms(1500);
    reading_cancel();
    CHECK(!reading_active() && fake_all_off(), "cancel");
}

static void settle(void)
{
    uint32_t last = 0, back = 0;

    for (uint32_t i = 0; i < 2000000 && (erase_state() == WRITE_LOOKING || erase_state() == WRITE_WRITING); i++) {
        write_state_t was = erase_state();
        app_ms(1);
        if (erase_state() == was && was == WRITE_LOOKING && !erase_shows_lf()) { /* then 125 kHz */
            uint32_t p = erase_percent();
            back += p < last;
            last = p;
        }
    }
    CHECK(erase_state() != WRITE_LOOKING && erase_state() != WRITE_WRITING, "no end");
    CHECK(!back, "percent went back %u times", (unsigned)back);
}

static void test_erase(void)
{
    static const uint8_t factory[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    unit();
    own_card();
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] &= (uint8_t)~1u;

    CHECK(!app_erase_look(), "look");
    settle();
    CHECK(erase_state() == WRITE_READY && erase_allowed(), "the other sectors");

    /* the list changes between look and go: the look is void */
    file("keys/a.txt", "112233445566\n665544332211\n5A0100018F77\n");
    CHECK(keylist_count() == 3, "keys %u", (unsigned)keylist_count());
    const char *why = erase_go(fake_now, NULL);
    CHECK(why && strstr(TX(why), "key list") && !fake_writes, "go after a change: %s", why ? why : "started");

    CHECK(!app_erase_look(), "look");
    settle();
    CHECK(erase_state() == WRITE_READY && erase_allowed(), "all sectors");
    CHECK(!erase_go(fake_now, NULL), "go");
    settle();
    CHECK(write_result() == WRITE_COMPLETE, "result %d", write_result());
    for (uint32_t s = 1; s < 16; s++)
        CHECK(!memcmp(fake_trailer(s), factory, 6) && !memcmp(fake_trailer(s) + 10, factory, 6), "sector %u", (unsigned)s);
    CHECK(!fake_violations && fake_all_off() && !fake_block0_writes, "left");
}

/* ---- WRITE onto a card ---- */

static card_t image;

/* a 1K in memory with factory keys and the blank's block 0; every other block may be written */
static void write_from_memory(void)
{
    static const uint8_t trailer[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x80, 0x69,
                                        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] = i ? fake_card.data[4] ^ fake_card.uid[i] : fake_card.uid[0];
    memcpy(fake_card.data, fake_card.uid, 4);
    memset(&image, 0, sizeof image);
    image.kind = CARD_CLASSIC;
    image.type = 3;
    image.id.uid_len = 4;
    memcpy(image.id.uid, fake_card.uid, 4);
    image.id.sak = 0x08;
    image.id.atqa[0] = 0x04;
    for (uint32_t i = 0; i < 1024; i++)
        image.data[i] = (uint8_t)(i * 3 + 5);
    memcpy(image.data, fake_card.data, 16);
    for (uint32_t s = 0; s < 16; s++)
        memcpy(image.data + 64 * s + 48, trailer, 16);
    memset(image.known, 0xFF, sizeof image.known);
    memcard_set(&image);
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] &= (uint8_t)~1u;
}

static char said[1500];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    (void)red;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s\n", s);
}

static const char *lines(void)
{
    said[0] = 0;
    write_lines(collect, NULL);
    return said;
}

/* the time it took */
static uint32_t write_settle(void)
{
    uint32_t last = 0, back = 0, from = fake_now;

    for (uint32_t i = 0; i < 2000000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++) {
        write_state_t was = write_state();
        app_ms(1);
        if (write_state() == was && was == WRITE_LOOKING) {
            uint32_t p = write_percent();
            back += p < last;
            last = p;
        }
    }
    CHECK(write_state() != WRITE_LOOKING && write_state() != WRITE_WRITING, "no end");
    CHECK(!back, "percent went back %u times", (unsigned)back);
    return fake_now - from;
}

static uint32_t write_looked(void)
{
    const char *why = app_write_look();

    CHECK(!why, "look: %s", why);
    return write_settle();
}

/* the blank is the card in memory: its original, so OK twice */
static uint32_t write_done(void)
{
    const char *why = write_go(fake_now, NULL);

    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    CHECK(!why, "go: %s\n%s", why ? why : "", lines());
    uint32_t ms = write_settle();
    CHECK(write_result() == WRITE_COMPLETE, "result %d\n%s", write_result(), lines());
    CHECK(!memcmp(fake_card.data, image.data, 1024), "blocks differ");
    CHECK(!fake_violations && fake_all_off() && !fake_block0_writes, "left");
    return ms;
}

static void test_write(void)
{
    unit();
    own_card();
    write_from_memory();
    write_looked();
    CHECK(write_state() == WRITE_READY && !write_allowed() && strstr(lines(), "Sectors 1 to 2, 5 cannot be opened."),
          "without a list\n%s", said);
    CHECK(write_go(fake_now, NULL) && !fake_writes, "go without a list");

    file("keys/a.txt", "112233445566\n665544332211\n5A0100018F77\n");
    write_looked();
    CHECK(write_state() == WRITE_READY && write_allowed() && !strstr(lines(), "cannot be opened"), "with\n%s", said);

    /* the list changes between look and go: the look is void */
    file("keys/a.txt", "665544332211\n112233445566\n5A0100018F77\n");
    const char *why = write_go(fake_now, NULL);
    CHECK(why && strstr(TX(why), "key list") && !fake_writes && write_state() == WRITE_IDLE, "go after a change: %s",
          why ? why : "started");

    write_looked();
    CHECK(write_allowed(), "again\n%s", lines());
    write_done();

    /* what was written is read back with the factory keys */
    read_card();
    CHECK(mfc_sectors_read(memcard()) == 16 && !memcmp(memcard()->data + 64, image.data + 64, 48), "read back");
}

/* a full list: what it costs, and what it does not */
static void test_write_long(void)
{
    static const uint8_t strange[6] = {1, 2, 3, 4, 5, 7};
    static char text[13 * KEYLIST_MOST + 1];
    uint32_t ms[2], logins[2], go_ms[2];

    for (uint32_t list = 0; list < 2; list++) {
        unit();
        if (list) {
            text[list_text(text, 0, KEYLIST_MOST)] = 0;
            file("keys/a.txt", text);
            CHECK(keylist_count() == KEYLIST_MOST, "keys %u", (unsigned)keylist_count());
        }
        /* built-in keys: the list is never reached */
        fake_classic(16, 0, 4);
        write_from_memory();
        fake_logins = 0;
        ms[list] = write_looked();
        go_ms[list] = write_done();
        logins[list] = fake_logins;
    }
    CHECK(logins[0] == logins[1], "built-in keys: %u logins, with a list %u", (unsigned)logins[0], (unsigned)logins[1]);
    printf("  keylist: WRITE, built-in keys: look %u ms, write %u ms; with %u keys %u ms, %u ms\n", (unsigned)ms[0],
           (unsigned)go_ms[0], KEYLIST_MOST, (unsigned)ms[1], (unsigned)go_ms[1]);

    for (uint32_t list = 0; list < 2; list++) {
        unit();
        if (list) {
            text[list_text(text, 0, KEYLIST_MOST)] = 0;
            file("keys/a.txt", text);
        }
        fake_classic(16, 0, 4);
        fake_sector(1, strange, NULL, strange);
        write_from_memory();
        fake_logins = 0;
        ms[list] = write_looked();
        logins[list] = fake_logins;
        CHECK(!write_allowed() && strstr(lines(), "Sector 1 cannot be opened."), "no key\n%s", said);
    }
    CHECK(logins[1] >= logins[0] + 2 * KEYLIST_MOST, "logins %u, %u", (unsigned)logins[0], (unsigned)logins[1]);
    printf("  keylist: WRITE, a sector no key opens: look %u ms, %u logins; with %u keys %u ms, %u logins\n",
           (unsigned)ms[0], (unsigned)logins[0], KEYLIST_MOST, (unsigned)ms[1], (unsigned)logins[1]);

    /* the card in memory's keys come before the list */
    for (uint32_t list = 0; list < 2; list++) {
        static const uint8_t own[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6};

        unit();
        if (list) {
            text[list_text(text, 0, KEYLIST_MOST)] = 0;
            file("keys/a.txt", text);
        }
        fake_classic(16, 0, 4);
        fake_sector(1, own, NULL, own);
        write_from_memory();
        for (uint32_t i = 0; i < 6; i++)
            image.data[64 + 48 + i] = image.data[64 + 48 + 10 + i] = own[i];
        memcard_set(&image);
        fake_logins = 0;
        write_looked();
        logins[list] = fake_logins;
        CHECK(write_allowed(), "own keys\n%s", lines());
    }
    CHECK(logins[0] == logins[1], "own keys: %u logins, with a list %u", (unsigned)logins[0], (unsigned)logins[1]);
}

/* ---- the key memory ---- */

#define MEMORY "keys/remembered.txt"

static char memo[20000];

/* the file as a PC reads it, "" if there is none */
static const char *memory_text(void)
{
    static FIL f;
    UINT n = 0;

    pc_mount();
    memo[0] = 0;
    if (f_open(&f, MEMORY, FA_READ) == FR_OK) {
        CHECK(f_read(&f, memo, sizeof memo - 1, &n) == FR_OK, "read");
        memo[n] = 0;
        f_close(&f);
    }
    f_mount(0, "", 0);
    return memo;
}

static uint32_t memory_keys(void)
{
    uint32_t n = 0;

    for (const char *p = memory_text(); *p; p++)
        n += *p == '\n';
    return n ? n - (memo[0] == '#') : 0;
}

/* line i of the keys */
static bool line_is(uint32_t i, const char *hex)
{
    const char *p = memory_text();

    for (uint32_t skip = i + (*p == '#'); skip && p; skip--) {
        p = strchr(p, '\n');
        p = p ? p + 1 : NULL;
    }
    return p && !strncmp(p, hex, 12);
}

/* the first card: its keys come from a list that is taken away again */
static void learn(void)
{
    file("keys/a.txt", "112233445566\n665544332211\n5A0100018F77\n");
    own_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 19, "learnt from: %u", (unsigned)mfc_keys_found(memcard()));
    app_ms(3000);
    gone("keys/a.txt");
}

static void another_card(void)
{
    own_card();
    fake_card.uid[0] ^= 0x11;
}

static void test_memory_read(void)
{
    unit();
    CHECK(!*memory_text() && !keylist_info()->memory, "empty at the start");
    learn();
    CHECK(memory_keys() == 3 && line_is(0, "112233445566") && line_is(1, "665544332211") && line_is(2, "5A0100018F77"),
          "file:\n%s", memo);
    CHECK(keylist_info()->memory == 3 && keylist_count() == 3 && !keymem_pending(), "copy %u",
          (unsigned)keylist_count());

    another_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 19 && mfc_sectors_read(memcard()) == 16, "card 2: %u",
          (unsigned)mfc_keys_found(memcard()));

    /* the same keys again: the drive is left alone */
    app_ms(3000);
    long writes = spi_writes;
    read_card();
    app_ms(3000);
    CHECK(spi_writes == writes && memory_keys() == 3, "written again, %u", (unsigned)memory_keys());
    CHECK(!fake_violations && fake_all_off(), "left on");

    const char *s = say("keys memory");
    CHECK(strstr(s, "memory on") && strstr(s, "keys 3 of 1000") && strstr(s, "112233445566") &&
              strstr(s, "up to date") && strstr(s, "ok\r\n"),
          "keys memory:\n%s", s);
    s = say("keys list");
    CHECK(strstr(s, "keys 0 of 4000") && strstr(s, "files 0"), "keys list:\n%s", s);

    /* a restart keeps them */
    app_init();
    cmd_init();
    CHECK(keylist_info()->memory == 3, "after a restart");
}

/* keys that only the Gen1a backdoor gave are remembered like any */
static void test_memory_gen1a(void)
{
    unit();
    own_card();
    fake_card.gen1a = true;
    read_card();
    CHECK(mfc_sectors_read(memcard()) == 16 && fake_wakes == 1, "gen1a");
    app_ms(3000);
    CHECK(memory_keys() == 3 && keylist_info()->memory == 3, "remembered:\n%s", memory_text());
}

/* a long list: the backdoor comes before it, not after */
static void test_gen1a_long_list(void)
{
    static char text[200 * 13 + 64];

    for (uint32_t genuine = 0; genuine < 2; genuine++) {
        unit();
        uint32_t len = list_text(text, 0, 150);
        len += (uint32_t)sprintf(text + len, "112233445566\n665544332211\n5A0100018F77\n");
        file("keys/a.txt", text);
        own_card();
        fake_card.gen1a = !genuine;
        read_card();
        CHECK(mfc_sectors_read(memcard()) == 16 && mfc_keys_found(memcard()) == 19,
              "%u: %u sectors, %u keys", genuine, (unsigned)mfc_sectors_read(memcard()),
              (unsigned)mfc_keys_found(memcard()));
        CHECK(fake_wakes == 1 && !fake_violations, "%u: %u wake-ups", genuine, (unsigned)fake_wakes);
        if (!genuine)
            CHECK(fake_logins < 100, "%u logins before the backdoor", (unsigned)fake_logins);
    }
}

/* a card that leaves in the middle still counts */
static void test_memory_cut(void)
{
    static const uint8_t b[3] = {0x78, 0x77, 0x88};

    unit();
    file("keys/a.txt", "112233445566\n");
    fake_classic(16, 0, 4);
    fake_sector(1, secret_a, b, secret_a);
    CHECK(!app_read(WHERE_ALL), "read");
    for (uint32_t i = 0; i < 100000 && reading_active() && !(memcard()->found[1] & 1); i++)
        app_ms(1);
    reading_cancel();
    app_ms(3000);
    CHECK(memory_keys() == 1 && line_is(0, "112233445566"), "cut:\n%s", memo);
}

static void test_memory_edited(void)
{
    unit();
    /* put there by the user, with a comment, a built-in key and one twice */
    file(MEMORY, "# mine\n5A0100018F77\nFFFFFFFFFFFF\n665544332211\n112233445566\n112233445566\n");
    CHECK(keylist_info()->memory == 3 && !keylist_info()->bad && !keylist_info()->dup, "picked up: %u",
          (unsigned)keylist_info()->memory);
    own_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 19, "used: %u", (unsigned)mfc_keys_found(memcard()));
    gone(MEMORY);
    CHECK(!keylist_count(), "deleted by the PC");

    /* memory first, then the lists, each with its own limit */
    file("keys/a.txt", "222222222222\n112233445566\n");
    file(MEMORY, "112233445566\n");
    CHECK(keylist_info()->memory == 1 && keylist_count() == 2 && keylist_info()->dup == 1 && holds(0, secret_a),
          "order: %u", (unsigned)keylist_count());
}

static void test_memory_limit(void)
{
    static char text[13 * KEYLIST_MOST + 1];
    char hex[13];

    unit();
    uint32_t len = list_text(text, 0, KEYMEM_MOST + 5); /* more than it takes */
    text[len] = 0;
    file(MEMORY, text);
    CHECK(keylist_info()->memory == KEYMEM_MOST, "takes %u", (unsigned)keylist_info()->memory);
    len = list_text(text, 2000, KEYLIST_MOST);
    text[len] = 0;
    file("keys/a.txt", text);
    CHECK(keylist_count() == KEYMEM_MOST + KEYLIST_MOST && !keylist_info()->over, "both full: %u over %u",
          (unsigned)keylist_count(), (unsigned)keylist_info()->over);
    CHECK(holds(KEYMEM_MOST - 1, (const uint8_t[]){0x5A, 0x01, 0, 3, 0xE7, 0x77}), "last remembered");

    file("keys/a.txt", "112233445566\n665544332211\n");
    own_card();
    fake_sector(5, secret_a, NULL, secret_b);
    read_card();
    CHECK(mfc_keys_found(memcard()) == 19, "found %u", (unsigned)mfc_keys_found(memcard()));
    app_ms(5000);
    CHECK(memory_keys() == KEYMEM_MOST, "%u keys", (unsigned)memory_keys());
    CHECK(line_is(0, "112233445566") && line_is(1, "665544332211") && line_is(2, "5A0100000077"), "newest first");
    snprintf(hex, sizeof hex, "5A0100%04X77", (unsigned)KEYMEM_MOST - 3);
    CHECK(line_is(KEYMEM_MOST - 1, hex), "the two oldest went: %s", hex);
    CHECK(keylist_info()->memory == KEYMEM_MOST, "copy %u", (unsigned)keylist_info()->memory);
}

static void test_memory_off(void)
{
    unit();
    learn();
    CHECK(strstr(say("set keymem off"), "ok\r\n") && !settings_get(SET_KEYMEM), "%s", out);
    CHECK(!keylist_count(), "still used: %u", (unsigned)keylist_count());
    another_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 13, "off: %u", (unsigned)mfc_keys_found(memcard()));

    file(MEMORY, "");
    file("keys/a.txt", "112233445566\n");
    own_card();
    read_card();
    app_ms(3000);
    CHECK(!*memory_text() && !keymem_pending(), "added while off:\n%s", memo);
    CHECK(strstr(say("keys memory"), "memory off"), "%s", out);

    CHECK(strstr(say("set keymem on"), "ok\r\n"), "%s", out);
    CHECK(strstr(say("set keymem 1"), "error bad value"), "%s", out);
    read_card();
    app_ms(3000);
    CHECK(memory_keys() == 1, "on again:\n%s", memo);
}

static void test_memory_forget(void)
{
    unit();
    learn();
    CHECK(strstr(say("keys forget"), "error needs ok") && memory_keys() == 3, "%s", out);
    CHECK(strstr(say("keys forget ok"), "ok\r\n"), "%s", out);
    CHECK(!*memory_text() && !keylist_count() && !keymem_forgetting() && !keymem_error(), "forgotten:\n%s", memo);
    another_card();
    read_card();
    CHECK(mfc_keys_found(memcard()) == 13, "after: %u", (unsigned)mfc_keys_found(memcard()));
    CHECK(strstr(say("keys forget ok"), "ok\r\n") && !keymem_error(), "nothing to forget: %s", out);
}

/* the PC writes: the keys wait; while the file is written the PC sees no medium */
static void test_memory_pc(void)
{
    unit();
    file("keys/a.txt", "112233445566\n665544332211\n");
    own_card();
    pc_writes();
    CHECK(!app_read(WHERE_ALL), "read");
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        if (i % 500 == 0)
            pc_writes();
        app_ms(1);
    }
    for (uint32_t i = 0; i < 4; i++) {
        pc_writes();
        app_ms(1000);
    }
    CHECK(keymem_pending() == 2 && !keymem_writing(), "wrote over the PC: %u", (unsigned)keymem_pending());
    uint32_t hidden = 0;
    for (uint32_t i = 0; i < 8000; i++) {
        app_ms(1);
        if (keymem_writing()) {
            hidden++;
            static uint8_t sector[DRIVE_SECTOR_SIZE];
            CHECK(!app_medium_present() && !app_usb_write(1000, sector), "the PC got in");
        }
        if (i % 100 == 0 && !app_medium_present())
            app_medium_refused();
    }
    CHECK(hidden && app_medium_present() && memory_keys() == 2, "written: %u", (unsigned)memory_keys());
}

/* a save right after a read: neither is lost */
static void test_memory_and_save(void)
{
    for (uint32_t at = 1; at < 60; at += 3) {
        unit();
        file("keys/a.txt", "112233445566\n665544332211\n");
        own_card();
        read_card();
        app_ms(at);
        CHECK(!cards_save("one"), "save at %u", (unsigned)at);
        for (uint32_t i = 0; i < 20000 && cards_busy(); i++)
            app_ms(1);
        CHECK(!cards_busy() && !cards_error(), "save: %s", cards_error() ? cards_error() : "no end");
        app_ms(5000);
        CHECK(memory_keys() == 2 && !keymem_pending(), "at %u: %u", (unsigned)at, (unsigned)memory_keys());
        static FILINFO info;
        pc_mount();
        CHECK(f_stat("cards/one.nfc", &info) == FR_OK && info.fsize > 1000, "the card file");
        f_mount(0, "", 0);
    }
}

/* WRITE and ERASE open a card with them */
static void test_memory_write_erase(void)
{
    unit();
    own_card();
    file(MEMORY, "112233445566\n665544332211\n5A0100018F77\n");
    write_from_memory();
    write_looked();
    CHECK(write_state() == WRITE_READY && write_allowed() && !strstr(lines(), "cannot be opened"), "write\n%s", said);

    unit();
    own_card();
    file(MEMORY, "112233445566\n665544332211\n5A0100018F77\n");
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] &= (uint8_t)~1u;
    CHECK(!app_erase_look(), "look");
    settle();
    CHECK(!erase_go(fake_now, NULL), "go");
    settle();
    CHECK(write_result() == WRITE_COMPLETE && !memcmp(fake_trailer(5) + 10, "\xFF\xFF\xFF\xFF\xFF\xFF", 6), "erase");
}

/* an empty memory costs nothing */
static void test_memory_empty_cost(void)
{
    static const uint8_t strange[6] = {1, 2, 3, 4, 5, 7};
    uint32_t ms[2], logins[2];

    for (uint32_t off = 0; off < 2; off++) {
        unit();
        CHECK(settings_set(SET_KEYMEM, !off, fake_now), "set");
        app_ms(100);
        fake_classic(16, 0, 4);
        fake_sector(1, strange, NULL, strange);
        fake_logins = 0;
        uint32_t from = fake_now;
        read_card();
        ms[off] = fake_now - from;
        logins[off] = fake_logins;
    }
    CHECK(logins[0] == logins[1] && ms[0] <= ms[1] + 2 && ms[1] <= ms[0] + 2, "logins %u %u, ms %u %u",
          (unsigned)logins[0], (unsigned)logins[1], (unsigned)ms[0], (unsigned)ms[1]);
}

/* a key proven by "keys try" is remembered too */
static void test_memory_try(void)
{
    static const uint8_t b[3] = {0x78, 0x77, 0x88};

    unit();
    fake_classic(16, 0, 4);
    fake_sector(1, secret_a, b, secret_b);
    read_card();
    CHECK(strstr(say("keys try 4 a 112233445565"), "ok\r\n"), "%s", out);
    CHECK(strstr(say("keys try 4 a 112233445566"), "ok\r\n"), "%s", out);
    app_ms(3000);
    CHECK(memory_keys() == 1 && line_is(0, "112233445566"), "tried:\n%s", memo);
}

/* ---- a big dictionary ---- */

#define DIC   2511u
#define EXTRA 57u

static uint8_t dic[DIC + EXTRA][6];

static uint32_t rnd(void)
{
    static uint32_t x = 0x1234567u;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static uint32_t hex_line(char *to, const uint8_t k[6])
{
    return (uint32_t)sprintf(to, "%02X%02X%02X%02X%02X%02X\n", k[0], k[1], k[2], k[3], k[4], k[5]);
}

/* the drive gets a .dic with comments and a short list; not looked at yet */
static void put_dictionary(void)
{
    static char text[60000];

    for (uint32_t i = 0; i < DIC + EXTRA; i++) {
        for (uint32_t b = 0; b < 6; b++)
            dic[i][b] = (uint8_t)rnd();
    }
    uint32_t len = (uint32_t)sprintf(text, "#\n# made up keys\n#\n\n");
    for (uint32_t i = 0; i < DIC; i++) {
        if (i % 100 == 0)
            len += (uint32_t)sprintf(text + len, "# group %u\n", (unsigned)i);
        len += hex_line(text + len, dic[i]);
    }
    pc_mount();
    put("keys/mfc_default_keys.dic", text, len);
    len = 0;
    for (uint32_t i = DIC; i < DIC + EXTRA; i++)
        len += hex_line(text + len, dic[i]);
    len += hex_line(text + len, dic[0]); /* in the other file */
    len += hex_line(text + len, dic[DIC - 1]);
    len += (uint32_t)sprintf(text + len, "FFFFFFFFFFFF\nA0A1A2A3A4A5\n"); /* built in */
    put("keys/z.txt", text, len);
    f_mount(0, "", 0);
}

static uint32_t wrong_keys(void)
{
    uint32_t wrong = 0;

    for (uint32_t i = 0; i < DIC + EXTRA; i++)
        wrong += !holds(i, dic[i]);
    return wrong;
}

static void test_dictionary(void)
{
    unit();
    put_dictionary();
    pc_done();
    app_ms(20);
    const keylist_info_t *k = keylist_info();
    /* the folder's order is that of writing: the .dic first */
    CHECK(k->files == 2 && k->count == DIC + EXTRA && k->dup == 4 && !k->bad && !k->over,
          "files %u keys %u dup %u bad %u over %u", (unsigned)k->files, (unsigned)k->count, (unsigned)k->dup,
          (unsigned)k->bad, (unsigned)k->over);
    CHECK(!wrong_keys(), "%u keys wrong", (unsigned)wrong_keys());
    CHECK(strstr(say("keys list"), "keys 2568 of 4000") && strstr(out, "duplicates 4"), "%s", out);
}

/* ---- the time it takes: flash only, not the processor ---- */

static uint32_t cost_us;

static void cost(uint32_t us)
{
    cost_us += us;
    fake_now += cost_us / 1000;
    cost_us %= 1000;
}

/* 42 MHz, W25Q64 typical: 45 ms an erase, 0.7 ms a page, 50 us a few bytes */
static void cost_write(uint32_t off, bool erase)
{
    cost(erase ? 45000u : off >= TABLE_AT && off < TABLE_AT + 4 * OK_SPI_SECTOR ? 50u : 700u);
}

static void cost_read(uint32_t off, uint32_t len)
{
    (void)off;
    cost(2 + len / 4);
}

static void costly(bool on)
{
    fake_on_write = on ? cost_write : NULL;
    fake_on_read = on ? cost_read : NULL;
}

static uint32_t longest;

/* steps until the list is current, or the time is up */
static uint32_t sync_for(uint32_t ms)
{
    uint32_t from = fake_now, steps = 0;

    while (keylist_stale() && fake_now - from < ms) {
        fake_now++;
        uint32_t at = fake_now;
        app_step(fake_now, true);
        if (fake_now - at > longest)
            longest = fake_now - at;
        steps++;
    }
    return steps;
}

/* keys that all want one place of the table (docs/KEYS.md) */
static void test_colliding(void)
{
    static char text[13 * 1001 + 1];
    static uint8_t keys[1000][6];
    uint32_t n = 0, len = 0;

    for (uint32_t i = 0; n < 1000; i++) {
        uint8_t k[6] = {0x5B, 0, (uint8_t)(i >> 24), (uint8_t)(i >> 16), (uint8_t)(i >> 8), (uint8_t)i};
        if (ok_crc32(0, k, 6) % 8192u)
            continue;
        memcpy(keys[n++], k, 6);
        len += (uint32_t)sprintf(text + len, "%02X%02X%02X%02X%02X%02X\n", k[0], k[1], k[2], k[3], k[4], k[5]);
    }
    len += (uint32_t)sprintf(text + len, "%.12s\n", text); /* the first again */
    unit();
    pc_mount();
    put("keys/a.txt", text, len);
    f_mount(0, "", 0);
    costly(true);
    keylist_dirty();
    longest = 0;
    sync_for(100000);
    costly(false);
    CHECK(!keylist_stale() && !keylist_error() && keylist_count() == 1000 && keylist_info()->dup == 1,
          "colliding: %u keys, %u dup", (unsigned)keylist_count(), (unsigned)keylist_info()->dup);
    CHECK(longest <= 120, "colliding: a step of %u ms", (unsigned)longest);
    CHECK(holds(0, keys[0]) && holds(999, keys[999]), "colliding: keys");
}

static void test_steps(void)
{
    static char text[13 * KEYLIST_MOST + 1];

    unit();
    fake_usb = false;
    file("keys/a.txt", "112233445566\n");
    CHECK(keylist_count() == 1, "one");

    text[list_text(text, 0, KEYLIST_MOST)] = 0;
    pc_mount();
    put("keys/a.txt", text, (uint32_t)strlen(text));
    f_mount(0, "", 0);
    costly(true);
    keylist_dirty();
    longest = 0;
    uint32_t generation = keylist_generation(), from = fake_now, steps = sync_for(100000);
    uint32_t took = fake_now - from;
    CHECK(!keylist_stale() && !keylist_error() && keylist_count() == KEYLIST_MOST, "synced %u", (unsigned)keylist_count());
    CHECK(keylist_generation() == generation + 1, "one new copy");
    CHECK(steps > 20 && longest <= 120, "steps %u, longest %u ms", (unsigned)steps, (unsigned)longest);
    printf("  keylist: %u keys synced: %u ms of flash in %u steps, the longest %u ms\n", KEYLIST_MOST, (unsigned)took,
           (unsigned)steps, (unsigned)longest);

    /* half way: the old copy is in use */
    pc_mount();
    put("keys/a.txt", "665544332211\n", 13);
    f_mount(0, "", 0);
    text[list_text(text, 1, KEYLIST_MOST)] = 0;
    pc_mount();
    put("keys/b.txt", text, (uint32_t)strlen(text));
    f_mount(0, "", 0);
    keylist_dirty();
    generation = keylist_generation();
    sync_for(took / 2);
    uint8_t first[6];
    made(0, first);
    CHECK(keylist_stale() && keylist_count() == KEYLIST_MOST && holds(0, first) && keylist_generation() == generation,
          "old copy while building");

    /* a restart there: the old copy still */
    app_init();
    CHECK(keylist_count() == KEYLIST_MOST && holds(0, first), "after a restart");
    sync_for(took / 2);

    /* the drive is changed there: from the start */
    pc_mount();
    put("keys/b.txt", "112233445566\n", 13);
    f_mount(0, "", 0);
    keylist_dirty();
    sync_for(100000);
    CHECK(!keylist_stale() && !keylist_error() && keylist_count() == 2 && holds(0, secret_b) && holds(1, secret_a),
          "made again: %u", (unsigned)keylist_count());

    /* the list of saved cards takes the volume meanwhile */
    text[list_text(text, 0, 1000)] = 0;
    pc_mount();
    put("keys/b.txt", text, (uint32_t)strlen(text));
    f_mount(0, "", 0);
    keylist_dirty();
    sync_for(20);
    cards_scan(NULL);
    for (uint32_t i = 0; i < 1000 && cards_scanning(); i++) {
        fake_now++;
        app_step(fake_now, true);
    }
    sync_for(100000);
    CHECK(!keylist_stale() && !keylist_error() && keylist_count() == 1001, "after a scan: %u %s",
          (unsigned)keylist_count(), keylist_error() ? keylist_error() : "");
    costly(false);
}

/* a copy as the firmware with one slot made it */
static void test_old_copy(void)
{
    static const uint8_t key[2][6] = {{1, 2, 3, 4, 5, 9}, {9, 8, 7, 6, 5, 4}};
    struct {
        uint32_t magic, stamp;
        uint16_t count, files;
        uint32_t bad, dup, over, keys_crc;
        uint16_t memory, unused;
        uint32_t self;
    } h = {0x4C4B4B4Fu, 12345, 2, 1, 0, 0, 0, 0, 0, 0, 0};

    unit();
    file("keys/a.txt", "112233445566\n");
    memset(spi + COPY_AT, 0xFF, 2 * 8 * OK_SPI_SECTOR);
    h.keys_crc = ok_crc32(0, key, sizeof key);
    h.self = ok_crc32(0, &h, 32);
    memcpy(spi + COPY_AT, &h, sizeof h);
    memcpy(spi + COPY_AT + 36, key, sizeof key);
    app_init();
    CHECK(keylist_count() == 2 && holds(0, key[0]) && holds(1, key[1]), "old copy read: %u", (unsigned)keylist_count());
    app_ms(20);
    CHECK(keylist_count() == 1 && holds(0, secret_a), "made again");
    CHECK(spi[SLOT_AT(0)] == 0xFF && spi[SLOT_AT(1)] != 0xFF, "in the other slot");
}

/* a key near the end of a full list */
static void test_read_far(void)
{
    static const uint8_t far_key[6] = {0x5A, 0x01, 0x00, 0x0F, 0x3C, 0x77}; /* made(3900) */
    static const uint8_t b[3] = {0x78, 0x77, 0x88};
    static char text[13 * KEYLIST_MOST + 1];

    unit();
    text[list_text(text, 0, KEYLIST_MOST)] = 0;
    file("keys/a.txt", text);
    CHECK(holds(3900, far_key), "position");
    fake_classic(16, 0, 4);
    fake_sector(1, far_key, b, far_key);
    uint32_t from = fake_now;
    read_card();
    CHECK(mfc_sectors_read(memcard()) == 16 && !memcmp(memcard()->key[1][0], far_key, 6), "found: %u",
          (unsigned)mfc_sectors_read(memcard()));
    printf("  keylist: READ, a key at position 3900: %u ms, %u logins\n", (unsigned)(fake_now - from),
           (unsigned)fake_logins);

    /* BACK while the list runs */
    CHECK(!app_read(WHERE_ALL), "read");
    app_ms(20000);
    CHECK(reading_active() && reading_state() == READ_READING && reading_percent() > 0, "percent %u",
          (unsigned)reading_percent());
    reading_cancel();
    CHECK(!reading_active() && fake_all_off(), "cancel");
}

int keylist_suite(void)
{
    test_none();
    test_parse();
    test_limits();
    test_dictionary();
    test_steps();
    test_old_copy();
    test_read_far();
    test_colliding();
    test_copy();
    test_pc_has_drive();
    test_beside_cards();
    test_read();
    test_erase();
    test_write();
    test_write_long();
    test_memory_read();
    test_memory_gen1a();
    test_gen1a_long_list();
    test_memory_cut();
    test_memory_edited();
    test_memory_limit();
    test_memory_off();
    test_memory_forget();
    test_memory_pc();
    test_memory_and_save();
    test_memory_write_erase();
    test_memory_empty_cost();
    test_memory_try();
    printf("  keylist: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* SPDX-License-Identifier: MIT */
/* The hardware test: every test with a good part, a missing one and a wrong answer, cancelled at
 * every step, the flash test under power cuts, the report and the commands. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "cmd.h"
#include "crc32.h"
#include "fake.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "fake_text.h"
#include "ff.h"
#include "hwreport.h"
#include "hwtest.h"
#include "ok_layout.h"
#include "reading.h"
#include "sectors.h"
#include "settings.h"
#include "sound.h"
#include "state.h"
#include "volume.h"

static long checks, failures;

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 20) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

static uint32_t longest; /* ms a main loop step took */

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    while (cmd_busy())
        cmd_step();
    return out;
}

static void step(void)
{
    fake_now += 1;
    uint32_t before = fake_now;
    app_step(fake_now, true);
    if (fake_now - before > longest)
        longest = fake_now - before;
}

static void run(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++)
        step();
}

#define APP (iflash + (OK_APP_BASE - OK_FLASH_BASE))

/* a whole image with its header */
static void put_app(uint32_t len)
{
    ok_image_header_t h = {.magic = OK_HDR_MAGIC, .header_version = OK_HDR_VERSION, .board_id = OK_BOARD_ID,
                           .length = len};

    memset(iflash, 0xFF, sizeof iflash);
    for (uint32_t i = 0; i < len; i++)
        APP[i] = (uint8_t)(i * 13 + i / 251);
    memcpy(APP + OK_HDR_OFFSET, &h, sizeof h);
    h.crc32 = ok_crc32(0, APP, len);
    memcpy(APP + OK_HDR_OFFSET, &h, sizeof h);
}

static void boot(void)
{
    app_init();
    cmd_init();
}

static void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_now = 1000;
    if (!have) {
        boot();
        app_setup();
        for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
            app_step(fake_now += 10, true);
        memcpy(made, spi, sizeof made);
        have = true;
    }
    memcpy(spi, made, sizeof made);
    put_app(100000);
    fake_now = 1000;
    boot();
}

static void finish(const char *what)
{
    uint32_t start = fake_now;

    while (hwtest_busy() && fake_now - start < 20000)
        step();
    CHECK(!hwtest_busy(), "%s: no end", what);
    CHECK(fake_test_hw_idle(), "%s: not put back", what);
    CHECK(!fake_violations, "%s: %u violations", what, fake_violations);
}

static char line[160];

static const char *line_of(hwtest_t t)
{
    hwtest_line(t, line, sizeof line);
    return line;
}

static void expect(hwtest_t t, hwresult_t r, const char *part)
{
    const char *why = hwtest_start(t);

    CHECK(!why, "%s: %s", hwtest_name(t), why ? why : "");
    finish(hwtest_name(t));
    CHECK(hwtest_result(t) == r && strstr(line_of(t), part), "want %d '%s': %s", (int)r, part, line);
}

static void card_at(uint32_t side)
{
    fake_classic(16, side, 4);
}

static void tag(void)
{
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
}

static void test_parts(void)
{
    unit();
    expect(T_CPU, R_OK, "id 433, 512 KB, CRC ok");
    APP[50000] ^= 1;
    expect(T_CPU, R_FAILED, "app CRC wrong");
    APP[50000] ^= 1;
    APP[99999] ^= 1; /* the last byte too */
    expect(T_CPU, R_FAILED, "app CRC wrong");
    put_app(100000);
    fake_chip_id = 0x10006423;
    expect(T_CPU, R_FAILED, "wrong processor");
    fake_chip_id = 0x10016433;
    fake_flash_kb = 256;
    expect(T_CPU, R_FAILED, "wrong flash size");
    fake_flash_kb = 512;
    memset(APP, 0xFF, 1024);
    expect(T_CPU, R_FAILED, "no image header");

    unit();
    expect(T_FLASH, R_OK, "id EF4017");
    fake_spi_id = 0x1C7017;
    expect(T_FLASH, R_OK, "id 1C7017");
    fake_spi_id = 0xFFFFFF;
    expect(T_FLASH, R_FAILED, "no answer");
    fake_spi_id = 0xEF4016;
    expect(T_FLASH, R_FAILED, "unknown chip");
    fake_spi_id = 0xEF4017;
    memset(spi + OK_LAYOUT_OFF, 0, 2 * OK_SPI_SECTOR);
    long writes = spi_writes;
    expect(T_FLASH, R_NONE, "set up the drive first");
    CHECK(spi_writes == writes, "without a layout nothing is written");

    unit();
    expect(T_BACK, R_OK, "version A1, FIFO ok");
    expect(T_FRONT, R_OK, "version A1, FIFO ok");
    fake_chip_missing[0] = fake_chip_missing[1] = true;
    expect(T_BACK, R_FAILED, "no answer");
    expect(T_FRONT, R_MISSING, "no reader chip");
    fake_chip_missing[0] = fake_chip_missing[1] = false;
    fake_version = 0x92;
    expect(T_BACK, R_FAILED, "unknown version");
    fake_version = 0xA1;
    fake_fifo_bad = true;
    expect(T_FRONT, R_FAILED, "FIFO wrong");

    unit();
    expect(T_CARRIER, R_OK, "ticks 125: 672.0, 175: 480.0");
    fake_ticks[0] = 674;
    fake_ticks[1] = 478;
    expect(T_CARRIER, R_OK, "674.0");
    fake_ticks[0] = 675;
    expect(T_CARRIER, R_FAILED, "wrong period");
    fake_ticks[0] = 672;
    fake_ticks[1] = 477;
    expect(T_CARRIER, R_FAILED, "wrong period");
    fake_ticks[1] = 480;
    fake_no_edges = true;
    expect(T_CARRIER, R_FAILED, "no signal at 125 kHz");
    fake_u8_missing();
    expect(T_CARRIER, R_MISSING, "try the tag test");

    unit();
    expect(T_U8, R_OK, "off 0/0, on 100/53, off 0/0");
    fake_u8_missing();
    expect(T_U8, R_MISSING, "no U8 fitted");
    fake_test_hw_reset();
    fake_u8[1][0] = 0;
    expect(T_U8, R_FAILED, "PC8 low with the field on");
    fake_test_hw_reset();
    fake_u8[1][1] = 100;
    expect(T_U8, R_FAILED, "PA10 does not toggle");
    fake_test_hw_reset();
    fake_u8[0][1] = 100;
    expect(T_U8, R_FAILED, "high with the field off");
    fake_test_hw_reset();
    fake_u8_stays = true;
    expect(T_U8, R_FAILED, "stays high afterwards");

    unit();
    expect(T_WIFI, R_OK, "answer after");
    CHECK(!fake_wifi_enables, "PA14 left alone when it answers");
    fake_wifi_needs_enable = true;
    expect(T_WIFI, R_OK, "PA14 high");
    CHECK(fake_wifi_enables == 1, "PA14 once");
    fake_wifi_needs_enable = false;
    fake_wifi_ms = -1;
    uint32_t t = fake_now;
    expect(T_WIFI, R_MISSING, "no answer");
    CHECK(fake_now - t >= 3000 && fake_now - t <= 3020, "3 s: %u", fake_now - t);

    /* only the bytes OK on a line of their own count */
    static const char *const not_ok[] = {"AT\r\n", "AT\r\r\n\r\nERROR\r\n", "ready\r\n", "boot OK\r\n",
                                         "OKAY\r\n", "LOOK\r\n", "O\r\nK\r\n", "OK", "\xFF\x7F", "ok\r\n"};
    for (uint32_t i = 0; i < sizeof not_ok / sizeof not_ok[0]; i++) {
        unit();
        fake_wifi_answer = not_ok[i];
        t = fake_now;
        expect(T_WIFI, R_FAILED, "no OK");
        CHECK(fake_now - t >= 3000 && fake_now - t <= 3020, "%u: 3 s: %u", i, fake_now - t);
        CHECK(fake_wifi_sends == 4 && !fake_wifi_enables, "%u: %u AT, %u PA14", i, fake_wifi_sends, fake_wifi_enables);
        CHECK(fake_test_hw_idle(), "%u: put back", i);
    }
    static const char *const ok[] = {"OK\r\n", "\r\nOK\r\n", "AT\r\nOK\n", "junk\r\nOK\r\n"};
    for (uint32_t i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        unit();
        fake_wifi_answer = ok[i];
        expect(T_WIFI, R_OK, "answer after");
    }
    /* boot text, then deaf for a while: asked again */
    unit();
    fake_wifi_boot = "Ai-WB2 boot\r\nOK?\r\n";
    fake_wifi_deaf_ms = 700;
    expect(T_WIFI, R_OK, "answer after");
    CHECK(fake_wifi_sends == 2 && !fake_wifi_enables, "asked again: %u", fake_wifi_sends);
    /* only boot text */
    unit();
    fake_wifi_boot = "ready\r\n";
    fake_wifi_ms = -1;
    expect(T_WIFI, R_FAILED, "no OK");
    /* boot text only once it is out of reset */
    unit();
    fake_wifi_needs_enable = true;
    fake_wifi_boot = "boot\r\n";
    expect(T_WIFI, R_OK, "PA14 high");
    CHECK(fake_wifi_enables == 1, "PA14: %u", fake_wifi_enables);

    unit();
    fake_usb = false;
    expect(T_BATTERY, R_OK, "3.90 V, LiPo (X6), supply 3.30 V");
    fake_mv = 3400;
    expect(T_BATTERY, R_FAILED, "battery low");
    fake_mv = 0;
    expect(T_BATTERY, R_FAILED, "no reading");
    fake_mv = 3900;
    fake_supply = 2900;
    expect(T_BATTERY, R_FAILED, "supply out of range");
    fake_supply = 3700;
    expect(T_BATTERY, R_FAILED, "supply out of range");
    fake_supply = 3300;
    fake_usb = true;
    expect(T_BATTERY, R_OK, "on USB");
    expect(T_USB, R_OK, "power yes, PC yes");
    fake_usb = false;
    expect(T_USB, R_OK, "power no, PC no");
}

static void test_cards(void)
{
    for (uint32_t side = 0; side < 2; side++) {
        hwtest_t t = side ? T_CARD_FRONT : T_CARD_BACK;
        unit();
        card_at(side);
        expect(t, R_OK, "20 of 20");
        card_at(!side);
        expect(t, R_FAILED, "0 of 20");
        card_at(side);
        fake_remove_after = 40;
        CHECK(!hwtest_start(t), "start");
        finish("taken away");
        CHECK(hwtest_result(t) == R_FAILED && strstr(line_of(t), "10 of 20"), "some: %s", line);
        card_at(side);
        fake_remove_after = -1;
        fake_add(0, side, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4);
        expect(t, R_FAILED, "more than one card");
        fake_others[0].present = false;
        fake_chip_missing[side] = true;
        expect(t, side ? R_MISSING : R_FAILED, "no reader chip");
        CHECK(!strstr(line_of(t), "04A1"), "no UID");
    }

    unit();
    tag();
    expect(T_TAG, R_OK, "5 of 5");
    CHECK(!strstr(line, "1234"), "no ID");
    fake_tag.present = false;
    expect(T_TAG, R_FAILED, "0 of 5");
    tag();
    fake_tag.bad_parity = true;
    expect(T_TAG, R_FAILED, "0 of 5");
    tag();
    fake_tag.noise_only = true;
    expect(T_TAG, R_FAILED, "0 of 5");
}

static bool sector_blank(void)
{
    for (uint32_t i = 0; i < OK_SPI_SECTOR; i++) {
        if (spi[HWTEST_SECTOR + i] != 0xFF)
            return false;
    }
    return true;
}

/* stopped after every step in turn */
static void test_cancel(void)
{
    static const hwtest_t tests[] = {T_CPU,  T_FLASH,   T_BACK,    T_FRONT,     T_CARRIER,   T_U8,
                                     T_WIFI, T_BATTERY, T_CARD_BACK, T_CARD_FRONT, T_TAG};

    for (uint32_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        hwtest_t t = tests[i];
        unit();
        card_at(t == T_CARD_FRONT);
        if (t == T_TAG)
            tag();
        fake_wifi_ms = -1;
        uint32_t n = 0;
        for (;; n++) {
            CHECK(!hwtest_start(t), "%s: start", hwtest_name(t));
            for (uint32_t k = 0; k < n && hwtest_busy(); k++)
                step();
            if (!hwtest_busy())
                break;
            hwtest_stop();
            CHECK(fake_test_hw_idle(), "%s stopped after %u: not put back", hwtest_name(t), n);
            CHECK(hwtest_result(t) == R_NONE, "%s stopped: no result", hwtest_name(t));
            if (t == T_FLASH)
                CHECK(sector_blank(), "stopped after %u: the sector", n);
            run(10);
            CHECK(!fake_violations, "%s after %u: %u violations", hwtest_name(t), n, fake_violations);
            if (n > 40)
                n += n / 8; /* the long ones */
        }
        CHECK(fake_test_hw_idle(), "%s: idle", hwtest_name(t));
    }
}

static long stray;

static void only_sector(uint32_t off, bool erase)
{
    (void)erase;
    stray += off < HWTEST_SECTOR || off >= HWTEST_SECTOR + OK_SPI_SECTOR;
}

static void wrong_data(uint32_t off, bool erase)
{
    if (!erase && off == HWTEST_SECTOR + OK_SPI_PAGE)
        spi[HWTEST_SECTOR + 1] ^= 0x01;
}

static void test_flash(void)
{
    static uint8_t before[SPI_SIZE];

    unit();
    memcpy(before, spi, sizeof spi);
    fake_on_write = only_sector;
    stray = 0;
    expect(T_FLASH, R_OK, "OK");
    CHECK(!stray && !memcmp(before, spi, HWTEST_SECTOR) && sector_blank(), "its own sector only: %ld", stray);
    fake_on_write = wrong_data;
    expect(T_FLASH, R_FAILED, "data wrong");
    CHECK(sector_blank(), "left blank");
    fake_on_write = NULL;

    unsigned cuts = 0;
    for (long cut = 0;; cut++) {
        for (int torn = 0; torn < 2; torn++) {
            unit();
            fake_arm(cut, torn);
            if (setjmp(power_lost) == 0) {
                hwtest_start(T_FLASH);
                finish("flash");
                fake_arm(-1, 0);
                printf("  %-44s %5u cut runs\n", "flash test", cuts);
                return;
            }
            fake_arm(-1, 0);
            cuts++;
            CHECK(!memcmp(before, spi, HWTEST_SECTOR), "cut %ld/%d: something else changed", cut, torn);
            fake_rf_reset();
            fake_test_hw_reset();
            boot();
            expect(T_FLASH, R_OK, "OK");
        }
    }
}

static uint32_t sounds(void)
{
    uint32_t n;
    bool played;
    sound_last(&n, &played);
    return n;
}

static void test_all(void)
{
    unit();
    uint32_t n = sounds();
    CHECK(!hwtest_all(), "all");
    finish("all");
    for (int t = 0; t < T_COUNT; t++)
        CHECK(hwtest_result((hwtest_t)t) == (t < T_AUTO ? R_OK : R_NONE), "%s", line_of((hwtest_t)t));
    bool played;
    uint32_t after;
    const char *last = sound_last(&after, &played);
    CHECK(after == n + 1 && !strcmp(last, "good") && played, "one sound at the end: %u %s", after - n, last);
    run(500);
    fake_ticks[0] = 700;
    CHECK(!hwtest_all(), "all again");
    finish("all");
    last = sound_last(&after, &played);
    CHECK(after == n + 2 && !strcmp(last, "bad"), "bad at the end");

    /* results stay until it is switched off */
    CHECK(hwtest_result(T_CPU) == R_OK, "kept");
    boot();
    CHECK(hwtest_result(T_CPU) == R_NONE, "gone after a restart");

    /* sound off: nothing */
    say("set sound off");
    uint32_t starts = fake_starts;
    CHECK(!hwtest_all(), "all, silent");
    finish("silent");
    CHECK(fake_starts == starts, "silent");
}

static void test_exclusion(void)
{
    unit();
    card_at(0);
    CHECK(!app_read(WHERE_ALL), "read");
    CHECK(hwtest_start(T_CPU) && hwtest_all() && !hwtest_busy(), "no test while reading");
    reading_cancel();
    CHECK(reading_check_readers(fake_now), "check");
    CHECK(hwtest_start(T_BACK) != NULL, "nor while the readers are checked");
    run(200);
    CHECK(!hwtest_start(T_CARRIER), "start");
    CHECK(app_read(WHERE_ALL) && app_detect(WHERE_ALL) && !reading_active(), "no reading while a test runs");
    CHECK(strstr(say("read"), "error busy") && strstr(say("detect"), "error busy") && strstr(say("readers"), "error busy") &&
              strstr(say("lf"), "error busy"),
          "by command: %s", out);
    CHECK(hwtest_start(T_CPU) != NULL && hwtest_all() != NULL, "one test at a time");
    CHECK(report_start() != NULL, "no report meanwhile");
    finish("carrier");

    /* sound never with a field on */
    CHECK(!hwtest_start(T_U8), "u8");
    run(150);
    sound_play(SOUND_GOOD);
    CHECK(!plat_tone_running(), "muted while the field is on");
    hwtest_stop();

    /* switching off puts everything back */
    CHECK(!hwtest_start(T_U8), "u8");
    run(150);
    CHECK(!fake_test_hw_idle(), "running");
    say("off");
    CHECK(fake_test_hw_idle() && !hwtest_busy(), "off: stopped");
    run(500);

    /* a running test keeps the unit awake */
    unit();
    fake_usb = false;
    say("set off 60");
    fake_wifi_ms = -1;
    fake_now += 59000;
    app_step(fake_now, true);
    CHECK(!hwtest_start(T_WIFI), "wifi");
    run(2000);
    CHECK(app_pending() == ACTION_NONE, "not switched off during a test");
    finish("wifi");
}

/* ---- the report ---- */

static char report[2048];

static bool read_report(void)
{
    static FIL f;
    UINT n = 0;

    report[0] = 0;
    bool ok = volume_mount() && f_open(&f, "logs/test.txt", FA_READ) == FR_OK &&
              f_read(&f, report, sizeof report - 1, &n) == FR_OK;
    report[n] = 0;
    volume_unmount();
    return ok;
}

static long seen_writes;

static void hidden_writes(uint32_t off, bool erase)
{
    (void)erase;
    seen_writes += off >= OK_DRIVE_OFF && app_medium_present();
}

static void report_done(void)
{
    for (int i = 0; i < 20000 && report_busy(); i++) {
        step();
        if (!app_medium_present())
            app_medium_refused(); /* the PC asks */
    }
    CHECK(!report_busy(), "no end");
}

static void test_report(void)
{
    unit();
    card_at(0);
    CHECK(!hwtest_all(), "all");
    finish("all");
    CHECK(!hwtest_start(T_CARD_BACK), "card");
    finish("card");
    fake_on_write = hidden_writes;
    seen_writes = 0;
    CHECK(strstr(say("test report"), "ok"), "%s", out);
    report_done();
    CHECK(!seen_writes, "%ld writes while the PC sees the drive", seen_writes);
    CHECK(!strcmp(TX(report_text()), "Saved logs/test.txt"), "%s", report_text());
    CHECK(app_medium_present() && job_running() == JOB_NONE, "the drive is back");
    CHECK(read_report(), "the file");
    CHECK(strstr(report, "OpenKey 1.0.0 hardware test\r\n") || strstr(report, "OpenKey 0.1.0 hardware test\r\n"),
          "version: %s", report);
    CHECK(strstr(report, "processor 10016433\r\n") && strstr(report, "serial 0000") &&
              strstr(report, "cpu: OK, id 433, 512 KB, CRC ok\r\n") && strstr(report, "card back: OK, 20 of 20\r\n") &&
              strstr(report, "keys: -\r\n") && strstr(report, "tag: -\r\n"),
          "lines: %s", report);
    CHECK(!strstr(report, "04A1") && !strstr(report, "04 A1"), "nothing about the card");
    CHECK(strstr(say("test"), "report Saved logs/test.txt"), "%s", out);

    /* a PC that keeps writing */
    static uint8_t sector[DRIVE_SECTOR_SIZE];
    CHECK(!report_start(), "start");
    CHECK(hwtest_start(T_CPU) && hwtest_start(T_CARD_BACK) && hwtest_all() && !hwtest_busy(), "a test while saving");
    for (int i = 0; i < 30 && report_busy(); i++) {
        sector[0]++;
        app_usb_write(1500, sector);
        run(500);
    }
    CHECK(!report_busy() && !strcmp(TX(report_text()), "Not saved: PC is busy"), "%s", report_text());

    /* without a drive */
    memset(spi + OK_LAYOUT_OFF, 0, 2 * OK_SPI_SECTOR);
    boot();
    CHECK(report_start() && !report_busy(), "no drive");
    fake_on_write = NULL;

    /* power cuts: the old report or the new one */
    static char old[2048];
    unsigned cuts = 0;
    unit();
    fake_usb = false;
    CHECK(!report_start(), "first");
    report_done();
    CHECK(read_report(), "first file");
    memcpy(old, report, sizeof old);
    fake_snapshot();
    for (long cut = 0;; cut++) {
        fake_restore();
        boot();
        CHECK(!hwtest_start(T_CPU), "cpu");
        finish("cpu");
        fake_arm(cut, (int)(cut & 1));
        if (setjmp(power_lost) == 0) {
            CHECK(!report_start(), "second");
            report_done();
            fake_arm(-1, 0);
            break;
        }
        fake_arm(-1, 0);
        cuts++;
        boot();
        run(10);
        CHECK(read_report() && (!strcmp(report, old) || strstr(report, "cpu: OK")), "cut %ld: %s", cut, report);
    }
    CHECK(read_report() && strstr(report, "cpu: OK"), "the new one");
    printf("  %-44s %5u cut runs\n", "test report", cuts);
}

static void test_commands(void)
{
    unit();
    const char *s = say("test");
    CHECK(strstr(s, "cpu: -\r\n") && strstr(s, "card front: -\r\n") && strstr(s, "tag: -\r\nok"), "%s", s);
    CHECK(strstr(say("help"), "test [all|report|<name>]"), "%s", out);
    CHECK(strstr(say("test cpu"), "ok") && hwtest_running() == T_CPU, "%s", out);
    CHECK(strstr(say("test"), "cpu: running"), "%s", out);
    CHECK(strstr(say("test flash"), "error busy") && strstr(say("test keys"), "error busy"), "%s", out);
    finish("cpu");
    CHECK(strstr(say("test"), "cpu: OK, id 433"), "%s", out);
    CHECK(strstr(say("test all"), "ok"), "%s", out);
    finish("all");
    CHECK(strstr(say("test"), "usb: OK, power yes, PC yes"), "%s", out);
    card_at(1);
    CHECK(strstr(say("test card front"), "ok") && hwtest_running() == T_CARD_FRONT, "%s", out);
    finish("card front");
    CHECK(strstr(say("test"), "card front: OK, 20 of 20"), "%s", out);
    CHECK(strstr(say("test keys"), "ok") && !hwtest_busy(), "%s", out);
    CHECK(strstr(say("test nothing"), "error unknown test") && strstr(say("test card"), "error") &&
              strstr(say("test card back now"), "error too many words"),
          "%s", out);
}

int hwtest_suite(void)
{
    test_parts();
    test_cards();
    test_cancel();
    test_flash();
    test_all();
    test_exclusion();
    test_report();
    test_commands();
    CHECK(longest <= 20, "a step of %u ms", longest);
    printf("  hwtest: longest step %u ms\n", longest);
    printf("  hwtest: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* SPDX-License-Identifier: MIT */
/* Capture keys (docs/KEYS.md): the capture module's store and numbers, the command, and the save
 * to logs/captured.txt. The reader attack solver itself is tested in tests/app/test_keys.py. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "capture.h"
#include "capture_save.h"
#include "cmd.h"
#include "crypto1.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "ff.h"
#include "fake_text.h"
#include "input.h"
#include "volume.h"

int capture_suite(void);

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

#define HAS(part) CHECK(strstr(out, part), "no \"%s\" in:\n%s", part, out)

static uint16_t crc_a(const uint8_t *p, uint32_t n) /* ISO 14443-A CRC, as the reader sends it */
{
    uint32_t crc = 0x6363;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = (p[i] ^ crc) & 0xFFu;
        b = (b ^ (b << 4)) & 0xFFu;
        crc = (crc >> 8) ^ (b << 8) ^ (b << 3) ^ (b >> 4);
    }
    return (uint16_t)crc;
}

static uint32_t login_frame(uint8_t key, uint8_t block, uint8_t *frame)
{
    frame[0] = key;
    frame[1] = block;
    uint16_t c = crc_a(frame, 2);
    frame[2] = (uint8_t)c;
    frame[3] = (uint8_t)(c >> 8);
    return 4;
}

static uint32_t word(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---- the module ---- */

static void test_module(void)
{
    static const uint8_t uid[4] = {0x04, 0xA1, 0xB2, 0xC3};
    uint8_t frame[4], nt1[4], nt2[4], bad[4];
    static const uint8_t answer[8] = {0x1A, 0xD8, 0xDF, 0x2B, 0x1D, 0x31, 0x60, 0x24};

    capture_begin(uid, 123);
    CHECK(capture_active() && capture_count() == 0, "begun");
    CHECK(!memcmp(capture_uid(), uid, 4), "uid kept");

    login_frame(0x60, 0x04, frame);
    CHECK(capture_after_select(frame, 4, nt1) == CAPTURE_NONCE, "a login gets a number");
    CHECK(prng_valid(word(nt1)), "the number is on the 16-bit register");

    CHECK(!capture_reader_answer(answer) && capture_count() == 1, "stored, not full");
    const capture_login_t *l = capture_login(0);
    CHECK(l->cmd[0] == 0x60 && l->cmd[1] == 0x04, "command bytes");
    CHECK(!memcmp(l->nt, nt1, 4) && !memcmp(l->answer, answer, 8), "number and answer on air");

    /* a second login: a fresh number, on the register, different from the first */
    login_frame(0x61, 0x08, frame);
    CHECK(capture_after_select(frame, 4, nt2) == CAPTURE_NONCE && prng_valid(word(nt2)), "second number");
    CHECK(memcmp(nt1, nt2, 4) != 0, "numbers differ");
    capture_reader_answer(answer);
    CHECK(capture_login(1)->cmd[0] == 0x61, "key B kept");

    /* not a login, and a login with a wrong CRC: nothing sent */
    login_frame(0x50, 0x00, bad); /* 50 is halt, not a login */
    CHECK(capture_after_select(bad, 4, nt1) == CAPTURE_WAIT, "halt ignored");
    login_frame(0x60, 0x04, bad);
    bad[3] ^= 0xFF;
    CHECK(capture_after_select(bad, 4, nt1) == CAPTURE_WAIT, "wrong CRC ignored");
    CHECK(capture_count() == 2, "nothing stored for those");

    /* fills to CAPTURE_MAX, then takes no more */
    for (int guard = 0; capture_count() < CAPTURE_MAX && guard < 100; guard++) {
        login_frame(0x60, 0x04, frame);
        bool full = capture_after_select(frame, 4, nt1) == CAPTURE_NONCE && capture_reader_answer(answer);
        CHECK((capture_count() == CAPTURE_MAX) == full, "full reported at the last");
    }
    CHECK(capture_count() == CAPTURE_MAX, "filled to the limit");
    login_frame(0x60, 0x04, frame);
    CHECK(capture_after_select(frame, 4, nt1) == CAPTURE_WAIT, "no number when full");
    CHECK(capture_count() == CAPTURE_MAX, "no more than the limit");

    capture_end();
    CHECK(!capture_active(), "ended");

    /* a fresh seed gives another first number */
    capture_begin(uid, 123);
    login_frame(0x60, 0x04, frame);
    capture_after_select(frame, 4, nt1);
    capture_begin(uid, 999);
    login_frame(0x60, 0x04, frame);
    capture_after_select(frame, 4, nt2);
    CHECK(memcmp(nt1, nt2, 4) != 0, "the seed moves the first number");
    capture_end();
}

/* ---- the unit, for the command and the save ---- */

static void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    memset(iflash, 0xFF, sizeof iflash);
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_freq_reset();
    fake_now = 1000;
    input_init(0);
    if (!have) {
        app_init();
        app_setup();
        for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
            app_step(fake_now += 10, true);
        memcpy(made, spi, sizeof made);
        have = true;
    }
    memcpy(spi, made, sizeof made);
    fake_now = 1000;
    fake_usb = false; /* no PC: the drive write need not wait */
    app_init();
    cmd_init();
}

static void say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    for (const char *p = line; *p; p++)
        cmd_byte((uint8_t)*p);
    cmd_byte('\n');
    for (uint32_t i = 0; i < 8000 && cmd_busy(); i++) {
        ++fake_now;
        app_step(fake_now, true);
        cmd_step();
    }
    out[out_len] = 0;
}

static void test_command(void)
{
    unit();
    say("capture");
    CHECK(strstr(out, "state idle") && strstr(out, "logins 0 of 8"), "idle status:\n%s", out);
    say("capture start");
    CHECK(strstr(out, "error") && strstr(out, "card mode"), "start refused without card mode: %s", out);
    CHECK(!capture_active(), "not started");
    say("capture stop");
    CHECK(strstr(out, "ok"), "stop is harmless: %s", out);
    say("capture wobble");
    CHECK(strstr(out, "error"), "unknown word: %s", out);
}

/* feed logins straight into the store, as the card side will */
static void feed(uint8_t key, uint8_t block, const uint8_t ans[8])
{
    uint8_t frame[4], nt[4];

    login_frame(key, block, frame);
    if (capture_after_select(frame, 4, nt) == CAPTURE_NONCE)
        capture_reader_answer(ans);
}

static char file[1024];

static bool read_file(void)
{
    static FIL f;
    UINT n = 0;
    bool ok;

    file[0] = 0;
    ok = volume_mount() && f_open(&f, CAPTURE_FILE, FA_READ) == FR_OK &&
         f_read(&f, file, sizeof file - 1, &n) == FR_OK;
    file[n] = 0;
    volume_unmount();
    return ok;
}

static void test_save(void)
{
    static const uint8_t uid[4] = {0x04, 0xA1, 0xB2, 0xC3};
    static const uint8_t a0[8] = {0x1D, 0x31, 0x60, 0x24, 0x62, 0x0E, 0xF0, 0x48};
    static const uint8_t a1[8] = {0xC5, 0x20, 0x77, 0xE2, 0x83, 0x7A, 0xC6, 0x1A};

    unit();
    CHECK(capture_save_start() != NULL, "nothing to save with no logins");

    capture_begin(uid, 7);
    feed(0x60, 0x04, a0);
    feed(0x61, 0x08, a1);
    capture_end();
    CHECK(capture_count() == 2, "two logins");

    CHECK(!capture_save_start(), "save starts");
    for (int i = 0; i < 60000 && capture_save_busy(); i++) {
        ++fake_now;
        app_step(fake_now, true);
        if (!app_medium_present())
            app_medium_refused();
    }
    CHECK(!capture_save_busy(), "save ends");
    CHECK(capture_save_text() && strstr(TX(capture_save_text()), "Saved"), "says saved: %s",
          capture_save_text() ? TX(capture_save_text()) : "(none)");

    CHECK(read_file(), "the file is there");
    CHECK(strstr(file, "uid block key nt nr ar"), "a column header:\n%s", file);
    /* nr 1D316024 ar 620EF048 (the card number is a fresh on-register value, so not checked) */
    CHECK(strstr(file, "04A1B2C3 04 A ") && strstr(file, " 1D316024 620EF048\r\n"), "login A line:\n%s", file);
    CHECK(strstr(file, "04A1B2C3 08 B ") && strstr(file, " C52077E2 837AC61A\r\n"), "login B line:\n%s", file);
}

int capture_suite(void)
{
    test_module();
    test_command();
    test_save();
    printf("  capture: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

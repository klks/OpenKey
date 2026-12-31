/* SPDX-License-Identifier: MIT */
/* "hf raw", "mf block" and "mf gen1a" against the fake readers and card. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cmd.h"
#include "fake.h"
#include "fake_nsc.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fm17580.h"
#include "freq.h"
#include "hwtest.h"
#include "input.h"
#include "memcard.h"
#include "ok_layout.h"
#include "pcraw.h"
#include "reading.h"
#include "state.h"

int pcraw_suite(void);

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

static void app_ms(uint32_t ms)
{
    for (uint32_t end = fake_now + ms; fake_now < end;) {
        fake_now += 1;
        app_step(fake_now, true);
    }
}

/* the answer, which has to come within its time */
static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    for (const char *p = line; *p; p++)
        cmd_byte((uint8_t)*p);
    cmd_byte('\n');
    for (int i = 0; i < 1500 && cmd_busy(); i++) {
        app_ms(1);
        cmd_step();
    }
    CHECK(!cmd_busy(), "no end: %s", line);
    return out;
}

static void unit(uint32_t side)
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
    fake_classic(16, side, 4);
    app_ms(20);
}

#define HAS(line, what)                                  \
    do {                                                 \
        const char *s_ = say(line);                      \
        CHECK(strstr(s_, what), "%s:\n%s", line, s_);    \
    } while (0)

static void test_raw(void)
{
    unit(0);
    CHECK(iso_crc_ok((const uint8_t[]){0x50, 0x00, 0x57, 0xCD}, 4) && !iso_crc_ok((const uint8_t[]){0x50, 0x00, 0x57, 0xCE}, 4),
          "CRC_A of HALT");

    /* selected first; a read without a login is not answered */
    const char *s = say("hf raw b 3000 crc");
    CHECK(strstr(s, "card 04A1B2C3 atqa 0400 sak 08") && strstr(s, "no answer") && strstr(s, "field off") &&
              strstr(s, "ok\r\n"),
          "read:\n%s", s);
    CHECK(fake_all_off() && !fake_violations, "left on");

    /* by hand, the field kept: REQA, anticollision, select */
    s = say("hf raw b 26 bits=7 nosel keep");
    CHECK(!strstr(s, "card ") && strstr(s, "rx 2 bits 16 crc none errors none") && strstr(s, "data 0400") &&
              strstr(s, "field on") && !fake_all_off(),
          "REQA:\n%s", s);
    HAS("hf raw b 9320 keep", "data 04A1B2C3D4");
    s = say("hf raw b 937004A1B2C3D4 crc");
    CHECK(strstr(s, "rx 1 bits 8 crc none errors none") && strstr(s, "data 08") && strstr(s, "field off"), "select:\n%s", s);
    CHECK(fake_all_off() && !fake_violations, "left on");

    /* not selected, no answer */
    HAS("hf raw b 3000 crc nosel", "no answer");

    /* a kept field goes off by itself */
    say("hf raw b 26 bits=7 nosel keep");
    app_ms(PCRAW_KEEP_MS - 100);
    CHECK(!fake_all_off() && pcraw_held(), "gone early");
    app_ms(200);
    CHECK(fake_all_off() && !pcraw_held(), "stays");

    /* and at once for anything else */
    say("hf raw b 26 bits=7 nosel keep");
    CHECK(!app_read(WHERE_ALL), "read");
    for (uint32_t i = 0; i < 100000 && reading_active(); i++)
        app_ms(1);
    CHECK(memcard()->kind == CARD_CLASSIC && fake_all_off() && !fake_violations, "read beside a kept field");
    say("hf raw b 26 bits=7 nosel keep");
    HAS("hf raw f 26 bits=7 nosel keep", "no answer");
    CHECK(!fake_violations, "two fields");
    say("off");
    app_ms(2000);
    CHECK(fake_all_off(), "off");

    unit(1);
    HAS("hf raw f 3000 crc", "card 04A1B2C3");
    HAS("hf raw b 3000 crc", "error no card");
    CHECK(fake_all_off(), "left on");
    HAS("hf raw", "error hf raw");
    HAS("hf raw x 26", "error hf raw");
    HAS("hf raw b 2", "error hf raw");
    HAS("hf raw b 26 bits=9", "error hf raw");
    HAS("hf raw b 26 bits=7 crc", "error no CRC");
}

static void test_block(void)
{
    static const uint8_t strange[6] = {1, 2, 3, 4, 5, 7};
    static const uint8_t data[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

    unit(0);
    const char *s = say("mf block read b 4 a FFFFFFFFFFFF");
    char want[48] = "data ";
    for (uint32_t i = 0; i < 16; i++)
        sprintf(want + 5 + 2 * i, "%02X", fake_card.data[64 + i]);
    CHECK(strstr(s, want) && strstr(s, "card 04A1B2C3") && strstr(s, "ok\r\n"), "read:\n%s", s);
    fake_sector(1, strange, (const uint8_t[]){0x78, 0x77, 0x88}, NULL); /* key B reads */
    HAS("mf block read b 4 a FFFFFFFFFFFF", "error login refused");
    HAS("mf block read b 4 b FFFFFFFFFFFF", "ok\r\n");
    HAS("mf block read b 4 a 010203040507", "ok\r\n");
    HAS("mf block read b 200 a FFFFFFFFFFFF", "error login refused");
    CHECK(!fake_writes && !fake_violations && fake_all_off(), "reading wrote");

    /* block 0 and trailers: refused before anything is sent */
    uint32_t exchanges = fake_exchanges;
    HAS("mf block write b 0 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F ok", "error block 0 and trailers need force");
    HAS("mf block write b 7 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F ok", "error block 0 and trailers need force");
    HAS("mf block write b 143 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F ok", "need force");
    HAS("mf block write b 8 a FFFFFFFFFFFF 0001", "error mf block");
    HAS("mf block write b 8 a FFFFFFFFFFFF", "error mf block");
    CHECK(fake_exchanges == exchanges, "sent");

    fake_may_write = true;
    fake_plan[1] = 0x01; /* block 8 */
    HAS("mf block write b 8 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F ok", "written");
    CHECK(!memcmp(fake_card.data + 128, data, 16) && fake_writes == 1 && !fake_violations && fake_all_off(), "block 8");

    /* a trailer with force; access bits that contradict themselves still do not go out */
    fake_plan[1] = 0x08; /* block 11 */
    HAS("mf block write b 11 a FFFFFFFFFFFF FFFFFFFFFFFF00000069FFFFFFFFFFFF force ok", "error not sent");
    CHECK(fake_writes == 1, "sent");
    HAS("mf block write b 11 a FFFFFFFFFFFF A0A1A2A3A4A5FF078069B0B1B2B3B4B5 force ok", "written");
    CHECK(fake_trailer(2)[0] == 0xA0 && !fake_violations, "trailer");

    /* block 0 with force: a fixed one says no */
    fake_plan[0] = 0x01;
    HAS("mf block write b 0 a FFFFFFFFFFFF 01020304000000000000000000000000 force ok", "error bad check byte");
    HAS("mf block write b 0 a FFFFFFFFFFFF 01020304040000000000000000000000 force ok", "error write refused");
    CHECK(!fake_violations && fake_all_off(), "left");
}

static void test_gen1a(void)
{
    unit(0);
    fake_card.gen1a = true;
    fake_may_write = true; /* the wake-up counts as that */
    char want[48] = "data ";
    for (uint32_t i = 0; i < 16; i++)
        sprintf(want + 5 + 2 * i, "%02X", fake_card.data[64 + i]);
    const char *s = say("mf gen1a read b 4");
    CHECK(strstr(s, want) && strstr(s, "ok\r\n"), "gen1a:\n%s", s);
    CHECK(!fake_writes && fake_wakes == 1 && !fake_violations && fake_all_off(), "left");

    fake_card.gen1a = false;
    HAS("mf gen1a read b 4", "error no answer to the Gen1a wake-up");
    HAS("mf gen1a read f 4", "error no answer");
    HAS("mf gen1a write b 4", "error mf gen1a read");
    CHECK(!fake_writes && fake_all_off(), "wrote");
}

/* frames and answers that do not fit an fm_io_t */
static void test_long(void)
{
    static const uint8_t reqb[3] = {0x05, 0x00, 0x01}, sent[FM_TX_MAX + 1] = {0x05};
    fm_io_t io = {0};

    unit(0);
    fake_card_b(0);
    fm_power(0, true);
    fake_now += 10;
    fm_config_b(0);
    fake_now += 20;

    uint32_t before = fake_exchanges;
    io.tx = sent;
    io.tx_len = sizeof sent;
    CHECK(fm_exchange(0, &io) == FM_DEAD && io.errors == FM_ERR_OVERFLOW && !io.rx_len && fake_exchanges == before,
          "a long frame went out");

    io.tx = reqb;
    io.tx_len = sizeof reqb;
    io.type_b = true;
    static const uint8_t lens[] = {34, 35, 50, 63, FM_RX_MAX, FM_RX_MAX + 1, 100, 34};
    for (uint32_t i = 0; i < sizeof lens; i++) { /* the last: the overflow does not stay */
        uint32_t len = lens[i];
        fake_b.atqb_len = len;
        CHECK(fm_exchange(0, &io) == FM_DONE && io.rx_len == (len < FM_RX_MAX ? len : FM_RX_MAX) &&
                  io.errors == (len > FM_RX_MAX ? FM_ERR_OVERFLOW : 0) && !memcmp(io.rx, fake_b.atqb, 12),
              "answer of %u: %u bytes, errors %02X", (unsigned)len, (unsigned)io.rx_len, io.errors);
    }
    fm_power(0, false);
    CHECK(!fake_violations && fake_all_off(), "left");
}

/* RATS by hand: the CRC stays in the data, 64 bytes are the whole FIFO */
static void test_long_raw(void)
{
    static const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    char want[5 + 2 * FM_RX_MAX + 3] = "data ";
    uint16_t crc = 0x6363;

    unit(0);
    fake_nsck(0, uid);
    for (uint32_t i = 0; i < 62; i++) {
        uint32_t b = i ? i : 62u;
        fake_nsc.ats[i] = (uint8_t)b;
        b = (b ^ crc) & 0xFF;
        b = (b ^ b << 4) & 0xFF;
        crc = (uint16_t)(crc >> 8 ^ b << 8 ^ b << 3 ^ b >> 4);
    }
    fake_nsc.ats[62] = (uint8_t)crc;
    fake_nsc.ats[63] = (uint8_t)(crc >> 8);
    fake_nsc.ats_len = FM_RX_MAX;
    for (uint32_t i = 0; i < FM_RX_MAX; i++)
        sprintf(want + 5 + 2 * i, "%02X", fake_nsc.ats[i]);
    strcat(want, "\r\n");
    const char *s = say("hf raw b E050 crc");
    CHECK(strstr(s, "rx 64 bits 512 crc ok errors none") && strstr(s, want), "64 bytes:\n%s", s);

    fake_nsc.ats_len = FM_RX_MAX + 1;
    s = say("hf raw b E050 crc");
    CHECK(strstr(s, "rx 64 bits 512 crc ok errors overflow") && strstr(s, want), "65 bytes:\n%s", s);
    CHECK(!fake_violations && fake_all_off(), "left");
}

/* a line that is not ours must reach the later parsers whole */
static void test_not_ours(void)
{
    unit(0);
    HAS("mf blocks read", "error too many words"); /* of the general parser */
    HAS("hfx raw b", "error unknown command");
    HAS("keysx list", "error unknown command");
}

/* frames that write need the word; the layer below holds them back too */
static void test_ok(void)
{
    static const uint8_t writes[] = {0xA0, 0xA8, 0xA1, 0xC0, 0xC1, 0xC2, 0xB0, 0xA2, 0xA5, 0xA6, 0x1B, 0x40, 0x41, 0x43,
                                     0x20, 0x23, 0xE1, 0xE2, 0x54, 0xCF, 0xF0, 0xF1, 0xF6, 0xF8, 0xF9, 0xFE, 0x90, 0x00,
                                     0xAA};
    static const uint8_t reads[] = {0x26, 0x52, 0x93, 0x95, 0x97, 0x50, 0x30, 0x38, 0x39, 0x3A, 0x3C, 0x60, 0x61, 0x64,
                                    0x65, 0x80, 0xE0, 0x1A};
    char line[64];

    unit(0);
    uint32_t before = fake_exchanges;
    for (uint32_t i = 0; i < sizeof writes; i++) {
        snprintf(line, sizeof line, "hf raw b %02X00 crc", writes[i]);
        HAS(line, "error hf raw: writes to the card: add ok");
    }
    HAS("hf raw b 40 bits=7 nosel", "add ok");
    HAS("hf raw b C3 bits=7 nosel", "add ok"); /* goes out as 43 */
    CHECK(fake_exchanges == before && fake_all_off(), "sent");
    for (uint32_t i = 0; i < sizeof reads; i++)
        CHECK(!iso_pc_writes(&reads[i], 1, 0), "%02X", reads[i]);
    HAS("hf raw b 3000 crc", "no answer");

    fm_power(0, true);
    fake_now += 10;
    fm_config(0);
    fake_now += 20;
    before = fake_exchanges;
    for (uint32_t i = 0; i < sizeof writes; i++) {
        fm_io_t io = {.tx = &writes[i], .tx_len = 1, .wait = true};
        CHECK(iso_pc_frame(0, &io, false) == FM_DEAD, "%02X", writes[i]);
    }
    CHECK(fake_exchanges == before, "the lowest layer sent");
    fm_power(0, false);

    /* with the word it goes out */
    fake_card.gen1a = true;
    fake_may_write = true;
    HAS("hf raw b 40 bits=7 nosel keep ok", "data 0A");
    HAS("hf raw b 43 nosel ok", "data 0A");

    unit(0);
    HAS("mf block write b 8 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F", "error mf block write: writes to the card: add ok");
    HAS("mf block write b 0 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F force", "add ok");
    HAS("mf block write b 8 a FFFFFFFFFFFF 000102030405060708090A0B0C0D0E0F yes", "error mf block read|write");
    CHECK(!fake_exchanges && !fake_writes, "sent");
}

/* a chip that is not there is said so; a kept field gives way to the tests */
static void test_chip_and_tests(void)
{
    unit(0);
    fake_chip_missing[0] = true;
    HAS("hf raw b 26 bits=7 nosel", "error The reader does not answer.");
    HAS("mf block read b 4 a FFFFFFFFFFFF", "error The reader does not answer.");
    CHECK(fake_all_off(), "left on");

    unit(0);
    say("hf raw b 26 bits=7 nosel keep");
    CHECK(pcraw_held() && !freq_start() && !pcraw_held(), "freq beside a kept field");
    freq_stop();
    unit(0);
    say("hf raw b 26 bits=7 nosel keep");
    CHECK(pcraw_held() && !hwtest_start((hwtest_t)0) && !pcraw_held(), "test beside a kept field");
    hwtest_stop();
}

/* ms of the first line of the trace with what, -1: none */
static long traced_at(const char *what)
{
    const char *p = strstr(fake_trace, what);
    if (!p)
        return -1;
    while (p > fake_trace && p[-1] != '\n')
        p--;
    return strtol(p, NULL, 10);
}

/* the bring-up of fm17580.h: reset, boot, field, as its constants say */
static void test_bring_up(void)
{
    uint8_t v = 0;

    unit(0);
    fm_power(0, false);
    uint32_t on = fake_now;
    fm_power(0, true);
    CHECK(fm_boot_step(0, on + FM_BOOT_MS - 1, on, &v) == FM_BOOTING && !v, "early");
    CHECK(fm_boot_step(0, on + FM_BOOT_MS, on, &v) == FM_UP && v != 0x00 && v != 0xFF, "up: %02X", v);
    fake_fifo_bad = true;
    CHECK(fm_boot_step(0, on + FM_BOOT_LIMIT_MS - 1, on, NULL) == FM_BOOTING, "bad FIFO, early");
    CHECK(fm_boot_step(0, on + FM_BOOT_LIMIT_MS, on, NULL) == FM_ABSENT, "bad FIFO");
    fake_fifo_bad = false;
    fake_chip_missing[0] = true;
    CHECK(fm_boot_step(0, on + FM_BOOT_LIMIT_MS, on, &v) == FM_ABSENT && (v == 0x00 || v == 0xFF), "missing");
    fake_chip_missing[0] = false;
    fm_power(0, false);

    /* a job: chip on after FM_RESET_MS, set up after FM_BOOT_MS, its frame after FM_FIELD_MS */
    unit(0);
    fake_trace[0] = 0;
    fake_tracing = true;
    long asked = (long)fake_now;
    say("hf raw b 26 bits=7 nosel");
    fake_tracing = false;
    long chip = traced_at("chip on"), set = traced_at("soft reset"), field = traced_at("field on"), tx = traced_at("tx 26");
    /* the frame goes in the round after the field's time */
    CHECK(chip - asked == FM_RESET_MS && set - chip == FM_BOOT_MS && field == set && tx - field == FM_FIELD_MS + 1,
          "times: %ld %ld %ld %ld %ld\n%s", asked, chip, set, field, tx, fake_trace);

    /* no chip: given up FM_BOOT_LIMIT_MS after NPD high */
    unit(0);
    fake_chip_missing[0] = true;
    fake_trace[0] = 0;
    fake_tracing = true;
    say("hf raw b 26 bits=7 nosel");
    fake_tracing = false;
    chip = traced_at("chip on");
    long off = traced_at("chip power-down");
    CHECK(chip >= 0 && off - chip == FM_BOOT_LIMIT_MS, "no chip: %ld %ld\n%s", chip, off, fake_trace);
    fake_chip_missing[0] = false;
}

int pcraw_suite(void)
{
    test_bring_up();
    test_ok();
    test_chip_and_tests();
    test_not_ours();
    test_long();
    test_long_raw();
    test_raw();
    test_block();
    test_gen1a();
    printf("  pc: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

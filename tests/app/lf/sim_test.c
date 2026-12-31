/* SPDX-License-Identifier: MIT */
/* SIMULATE (docs/SIMULATE.md): the distances against the test values and two decoders, and the job
 * with every way it starts, is refused and ends. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_nsc.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_text.h"
#include "fake_test_hw.h"
#include "em4100.h"
#include "freq.h"
#include "hwreport.h"
#include "keymem.h"
#include "lf_em.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "memcard.h"
#include "nsc.h"
#include "plat.h"
#include "reading.h"
#include "sim.h"
#include "sim_lf.h"
#include "ui.h"
#include "volume.h"

int sim_suite(void);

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

/* ---- the distances ---- */

static uint32_t seed = 1;

static uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

/* country 999, number 123456789012, animal */
#define FDXB_ANIMAL (123456789012ull | 999ull << 38 | 1ull << 63)

static uint32_t halves(const sim_wave_t *w, uint32_t i)
{
    return sim_distance(w, i) / w->shorter;
}

/* digits, blanks between them left out */
static void expect(const sim_wave_t *w, const char *want, uint32_t n, const char *what)
{
    uint32_t i = 0, sum = 0;

    for (; *want; want++) {
        if (*want == ' ')
            continue;
        CHECK(i < w->n && halves(w, i) == (uint32_t)(*want - '0'), "%s: distance %u", what, (unsigned)i);
        i++;
    }
    for (uint32_t k = 0; k < w->n; k++)
        sum += halves(w, k);
    CHECK(i == n && w->n == n, "%s: %u distances", what, w->n);
    CHECK(sum == (n == 100 ? 128u : 256u), "%s: sum %u", what, (unsigned)sum);
}

static void test_values(void)
{
    static const uint8_t id[EM4100_ID] = {0x12, 0x34, 0x56, 0x78, 0x90};
    static const uint8_t number[8] = {0x14, 0x1A, 0x99, 0xBE, 0xDC, 0xF9, 0x00, 0x80};
    sim_wave_t w;

    CHECK(sim_em4100(&w, id, 64, 125), "refused");
    CHECK(w.shorter == 10752 && w.longer == 21504, "half %u", w.shorter);
    expect(&w, "2111111111 1111111211 1121121122 2211211211 2211222222 1121121111 2111111112 1111211211 "
               "2211111111 1111111122", 100, "EM4100");
    CHECK(fdxb_crc(number, 8) == 0xB70B, "crc %04X", fdxb_crc(number, 8));
    sim_fdxb(&w, FDXB_ANIMAL, 0);
    CHECK(w.shorter == 5008 && w.longer == 10016, "half %u", w.shorter);
    expect(&w, "1111111111 1111111111 2111121121 1111121121 1221111112 2111122111 1221122222 1122111122 "
               "2112222111 1222222111 1111111111 1112111111 1111111122 2211211111 1112222112 2112211111 "
               "1111111111 1211111111 1111111121 1111111111 111112", 206, "FDX-B");
}

/* the app's reader hears the frame over and over, in whole us as its timer gives them */
static void test_em_random(void)
{
    static em4100_t d;

    for (uint32_t k = 0; k < 1000; k++) {
        uint8_t id[EM4100_ID], got[EM4100_ID];
        for (uint32_t i = 0; i < EM4100_ID; i++)
            id[i] = (uint8_t)rnd();
        uint32_t khz = k % 2 ? 125 : lf_carriers[rnd() % LF_CARRIERS];
        uint32_t periods = khz == 125 ? 16u << rnd() % 3 : 64, p = 0;
        sim_wave_t w;
        CHECK(sim_em4100(&w, id, periods, khz), "refused %u %u", (unsigned)periods, (unsigned)khz);
        CHECK(w.n <= 128 && !(w.n & 1), "%u distances: the polarity turns", w.n);
        em4100_init(&d, khz);
        uint64_t ticks = 0;
        uint32_t found = 0, i = rnd() % w.n;
        for (uint32_t e = 0; e < 6u * w.n; e++, i = (i + 1) % w.n) {
            uint64_t before = ticks / SIM_TICKS_US;
            ticks += sim_distance(&w, i);
            if (em4100_edge(&d, (uint32_t)(ticks / SIM_TICKS_US - before), got, &p)) {
                CHECK(!memcmp(got, id, sizeof id) && p == periods, "EM4100 %u: another ID", (unsigned)k);
                found++;
            }
        }
        CHECK(found, "EM4100 %u not read, %u kHz %u", (unsigned)k, (unsigned)khz, (unsigned)periods);
    }
}

/* the app's readers hear the frame over and over from anywhere, in whole us */
static void test_fdxb_random(void)
{
    static lf_fdxb_t d;

    for (uint32_t k = 0; k < 1000; k++) {
        uint64_t data = (uint64_t)rnd() << 40 ^ (uint64_t)rnd() << 20 ^ rnd(), got = 0;
        uint32_t app = k % 2 ? rnd() & FDXB_APP_MOST : 0, got_app = 0;
        if (k < 4)
            data = k & 1 ? ~0ull : 0, app = k & 2 ? FDXB_APP_MOST : 0;
        sim_wave_t w;
        sim_fdxb(&w, data, app);
        CHECK(w.n >= 128 && w.n <= 256, "%u distances", w.n);
        fdxb_init(&d);
        uint64_t ticks = 0;
        uint32_t found = 0, i = rnd() % w.n;
        for (uint32_t e = 0; e < 4u * w.n; e++, i = (i + 1) % w.n) {
            uint64_t before = ticks / SIM_TICKS_US;
            ticks += sim_distance(&w, i);
            if (fdxb_edge(&d, (uint32_t)(ticks / SIM_TICKS_US - before), &got, &got_app)) {
                CHECK(got == data && got_app == app, "FDX-B %u: another number", (unsigned)k);
                found++;
            }
        }
        CHECK(found, "FDX-B %u not read back", (unsigned)k);
    }
}

static void test_hid_random(void)
{
    static lf_hid_t d;

    for (uint32_t k = 0; k < 1000; k++) {
        uint64_t bits = ((uint64_t)rnd() << 24 ^ rnd()) & HID_MOST, got = 0;
        if (k < 2)
            bits = k ? HID_MOST : 0;
        sim_wave_t w;
        sim_hid(&w, bits);
        CHECK(w.n == 1080, "%u distances", w.n);
        uint64_t ticks = 0, frame = 0;
        for (uint32_t i = 0; i < w.n; i++)
            frame += sim_distance(&w, i);
        CHECK(frame == 38400 * SIM_TICKS_US, "frame of %u ticks", (unsigned)frame);
        hid_init(&d);
        uint32_t found = 0, i = rnd() % w.n;
        for (uint32_t e = 0; e < 4u * w.n; e++, i = (i + 1) % w.n) {
            uint64_t before = ticks / SIM_TICKS_US;
            ticks += sim_distance(&w, i);
            uint16_t edge = (uint16_t)((ticks / SIM_TICKS_US - before) | (i & 1 ? LF_HIGH : 0));
            if (hid_edge(&d, edge, &got)) {
                CHECK(got == bits, "HID %u: another number", (unsigned)k);
                found++;
            }
        }
        CHECK(found, "HID %u not read back", (unsigned)k);
    }
}

static void test_rates(void)
{
    static const uint8_t id[EM4100_ID] = {1, 2, 3, 4, 5};

    for (uint32_t c = 0; c < LF_CARRIERS; c++) {
        for (uint32_t periods = 16; periods <= 64; periods *= 2) {
            uint32_t khz = lf_carriers[c];
            bool fast = periods * 500u < SIM_SHORTEST_US * khz;
            sim_wave_t w;
            bool ok = sim_em4100(&w, id, periods, khz);
            CHECK(ok == !fast, "%u periods at %u kHz", (unsigned)periods, (unsigned)khz);
            if (ok)
                CHECK(w.shorter * 2u * khz == periods * SIM_TICKS_US * 1000u, "half %u at %u", w.shorter, (unsigned)khz);
        }
    }
}

/* ---- the unit ---- */

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; cmd_busy() && i < 10000; i++) {
        app_step(fake_now += 10, true); /* files take their time */
        cmd_step();
    }
    return out;
}

static bool said(const char *line, const char *part)
{
    return strstr(say(line), part) != NULL;
}

#define OK(line) CHECK(said(line, "ok\r\n"), "%s: %s", line, out)
#define HAS(line, part) CHECK(said(line, part), "%s: %s", line, out)

static void run(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        fake_now += 10;
        app_step(fake_now, true);
    }
}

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
    app_init();
    cmd_init();
}

static void stopped(const char *what)
{
    CHECK(!sim_busy() && !fake_sim.on && fake_all_off(), "still on after %s", what);
}

static void em_in_memory(void)
{
    unit();
    OK("edit new em4100");
    OK("edit id 1234567890");
}

static void test_no_start(void)
{
    unit();
    HAS("simulate", "card Read a card first, or make a new one with EDIT.");
    HAS("simulate start", "error Read a card first");
    OK("edit new 1k");
    OK("simulate start"); /* not known yet: the start finds out */
    run(100);
    HAS("simulate", "state no card mode");
    HAS("simulate start", "error Needs a reader chip with card mode.");
    stopped("no card mode");
    em_in_memory();
    OK("open simulate");
    run(60000);
    CHECK(!fake_sim.starts, "started by itself");
    stopped("opening the page");
    HAS("simulate start 200", "error 125, 175");
    HAS("simulate start x", "error simulate start");
    HAS("simulate start 125 up", "error");
    uint32_t own = sim_carrier();
    HAS("simulate go", "error");
    OK("edit periods 16");
    HAS("simulate start 175", "error Too fast for this carrier.");
    HAS("simulate start 500", "error Too fast");
    OK("open about");
    HAS("simulate start 500", "error Too fast");
    CHECK(!strcmp(ui_page(), "about"), "a refused start moved to %s", ui_page());
    CHECK(sim_carrier() == own, "a refused start left %u kHz", (unsigned)sim_carrier());
    OK("open simulate");
    CHECK(!fake_sim.starts, "a refused start");
    stopped("refusals");
}

static void test_job(void)
{
    static const uint8_t id[EM4100_ID] = {0x12, 0x34, 0x56, 0x78, 0x90};
    sim_wave_t w;

    em_in_memory();
    OK("simulate start");
    CHECK(fake_sim.on && !fake_sim.high && fake_sim.khz == 125, "start");
    sim_em4100(&w, id, 64, 125);
    CHECK(fake_sim.wave.n == w.n && !memcmp(fake_sim.wave.two, w.two, sizeof w.two), "another frame");
    HAS("simulate", "state sending");
    HAS("simulate", "card em4100 1234567890");
    HAS("simulate", "carrier 125");
    HAS("simulate", "polarity normal");
    run(1000);
    HAS("simulate", "frames 30"); /* 32.8 ms each */
    fake_sim.late = 3;
    HAS("simulate", "late 3");
    HAS("simulate start", "error busy");

    static const char *const no[] = {"detect", "read ok", "write look", "freq start", "lf em 125", "lf read 0 0",
                                     "lf", "readers", "test cpu", "edit id 0000000000"};
    for (uint32_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        HAS(no[i], "busy");
        CHECK(sim_busy() && fake_sim.on && !fake_lf_khz() && !fake_tx_on(), "%s while sending", no[i]);
    }
    OK("simulate stop");
    stopped("stop");
    HAS("simulate", "state idle");
    HAS("simulate", "late 3"); /* of the last run */
    fake_sim.late = 0;
    OK("simulate stop");

    OK("simulate start inverted");
    CHECK(fake_sim.on && fake_sim.high, "inverted");
    HAS("simulate", "polarity inverted");
    OK("simulate stop");
    OK("simulate start 500 inverted");
    CHECK(fake_sim.khz == 500 && fake_sim.wave.shorter == 2688, "500 kHz");
    OK("simulate stop");
    HAS("simulate", "carrier 500"); /* chosen */
    stopped("the last stop");
}

static void test_ends(void)
{
    em_in_memory();
    OK("simulate start");
    run(SIM_LIMIT_MS - 1000);
    CHECK(sim_busy() && fake_sim.on, "ended early");
    run(2000);
    stopped("5 minutes");
    HAS("simulate", "state ended");
    HAS("simulate", "seconds 300");
    OK("edit id 0000000001");
    run(100);
    HAS("simulate", "state idle");

    static const char *const ends[] = {"off", "reboot", "recovery", "format ok", "edit new 1k ok",
                                       "simulate stop"};
    for (uint32_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        em_in_memory();
        OK("simulate start");
        run(100);
        say(ends[i]);
        if (!strncmp(ends[i], "edit", 4)) {
            CHECK(strstr(out, "busy") != NULL, "edit while sending: %s", out);
            OK("simulate stop");
        }
        run(20);
        stopped(ends[i]);
    }

    /* the card in memory is replaced by a file */
    em_in_memory();
    OK("save one");
    run(3000);
    OK("simulate start");
    OK("load one.rfid");
    run(3000);
    stopped("another card");

    em_in_memory();
    OK("simulate start");
    run(100);
    app_later(ACTION_OFF);
    stopped("switching off");
}

/* made for another carrier: a file says so */
static void test_made_for(void)
{
    em_in_memory();
    memcard_writable()->khz = 250;
    CHECK(sim_carrier() == 250, "made for 250: %u", (unsigned)sim_carrier());
    memcard_writable()->khz = 0;
    CHECK(sim_carrier() == 125, "unknown");
    OK("save two");
    run(3000);
    memcard_writable()->khz = 375;
    OK("save three");
    run(3000);
    OK("load two.rfid");
    run(3000);
    CHECK(sim_carrier() == 125, "%u", (unsigned)sim_carrier());
    OK("load three.rfid");
    run(3000);
    CHECK(sim_carrier() == 375, "%u", (unsigned)sim_carrier());
    OK("simulate start");
    CHECK(fake_sim.khz == 375, "%u", (unsigned)fake_sim.khz);
    OK("simulate stop");
}

static void test_fdxb_card(void)
{
    sim_wave_t w;

    unit();
    OK("edit new fdxb");
    HAS("card", "type FDX-B");
    HAS("card", "country 000");
    HAS("card", "number 000000000000");
    OK("edit country 999");
    OK("edit number 123456789012");
    OK("edit animal yes");
    HAS("card", "number 123456789012");
    HAS("card", "animal yes");
    HAS("edit country 1000", "error bad value");
    HAS("edit number 274877906944", "error at most");
    HAS("edit number 1234567890123", "error bad value");
    HAS("edit number 12a", "error bad value");
    HAS("edit animal maybe", "error bad value");
    HAS("edit id 1234567890", "error not an EM4100");
    HAS("edit uid 01020304", "error this card has none");
    OK("edit number 274877906943");
    OK("edit number 123456789012");
    HAS("card", "country 999");

    HAS("edit new em4100", "add ok"); /* it would be lost */

    HAS("simulate", "card fdx-b 999 123456789012");
    HAS("simulate", "carrier 134.2");
    HAS("simulate start 125", "error FDX-B is 134.2 kHz only");
    CHECK(!fake_sim.starts, "started");
    OK("simulate start");
    CHECK(fake_sim.on && fake_sim.khz == SIM_FDXB_KHZ && fake_sim.high, "start");
    sim_fdxb(&w, FDXB_ANIMAL, 0);
    CHECK(fake_sim.wave.n == 206 && !memcmp(fake_sim.wave.two, w.two, sizeof w.two), "another frame");
    run(1000);
    OK("simulate stop");
    OK("simulate start 134 inverted");
    CHECK(!fake_sim.high, "inverted");
    OK("simulate stop");

    OK("edit new em4100 ok");
    HAS("edit country 1", "error not an FDX-B tag");
}

static void test_hid_card(void)
{
    sim_wave_t w;

    unit();
    OK("edit new hid");
    OK("edit facility 118");
    OK("edit number 1603");
    HAS("simulate", "card hid 02006EC0C86");
    HAS("simulate", "carrier 125");
    HAS("simulate start 134", "error HID is 125 kHz only");
    CHECK(!fake_sim.starts, "started");
    OK("simulate start");
    CHECK(fake_sim.on && fake_sim.khz == 125 && fake_sim.high, "start");
    sim_hid(&w, 0x02006EC0C86ull);
    CHECK(fake_sim.wave.n == 1080 && !memcmp(fake_sim.wave.two, w.two, sizeof w.two) && fake_sim.wave.shorter == 1344 &&
              fake_sim.wave.longer == 1680,
          "another frame");
    run(1000);
    OK("simulate stop");
}

/* the frame in the distances the unit was asked to send, at PA8's 84 MHz */
static bool nsc_sent(uint8_t frame[NSC_FRAME])
{
    uint16_t at[400];
    uint32_t t = 0;

    for (uint32_t i = 0; i < 400; i++) {
        at[i] = (uint16_t)t;
        t += 2u * fake_sim.nsc[i % fake_sim.nsc_n];
    }
    return nsc_decode(at, 400, frame);
}

static void nsc_in_memory(void)
{
    unit();
    OK("edit new nsc");
    OK("edit id 1234567890");
}

static void test_nsc_card(void)
{
    static const uint8_t id[NSC_ID] = {0x12, 0x34, 0x56, 0x78, 0x90};
    uint8_t frame[NSC_FRAME], want[NSC_FRAME];

    nsc_frame(id, want);
    nsc_in_memory();
    HAS("simulate", "card nsc 1234567890");
    HAS("simulate", "carrier 13560");
    HAS("simulate start 125", "error NSC is 13.56 MHz only");
    CHECK(!fake_sim.starts, "started");
    OK("simulate start");
    HAS("simulate", "state sending");
    HAS("simulate", "frames 0");
    run(100);
    CHECK(fake_sim.on && fake_sim.nsc && fake_sim.high, "start");
    CHECK(nsc_sent(frame) && !memcmp(frame, want, NSC_FRAME), "another frame");
    fake_sim.again(); /* the FIFO once more */
    run(1000);
    HAS("simulate", "frames 3");
    HAS("detect", "busy");
    HAS("edit id 0000000000", "busy");
    HAS("simulate start", "error busy");
    OK("simulate stop");
    stopped("stop");
    HAS("simulate", "state idle");

    /* stopped while the reader chip still boots */
    OK("simulate start");
    OK("simulate stop");
    run(100);
    CHECK(fake_sim.starts == 1, "started after the stop");
    stopped("an early stop");

    OK("simulate start inverted");
    run(100);
    CHECK(fake_sim.on && !fake_sim.high, "inverted");
    run(SIM_LIMIT_MS);
    HAS("simulate", "state ended");
    stopped("5 minutes");

    /* reading a card afterwards is as ever */
    OK("simulate start");
    run(100);
    OK("simulate stop");
    static const uint8_t other[NSC_ID] = {0x58, 0x00, 0x85, 0x66, 0xDB};
    fake_nsc_card(other);
    OK("read ok");
    run(5000);
    HAS("card", "id 580085" "66DB");
}

/* NSC: 6 ms of reset, then version and FIFO; without them nothing is sent */
static void test_nsc_chip(void)
{
    nsc_in_memory();
    OK("simulate start");
    for (uint32_t i = 0; i < 5; i++)
        app_step(++fake_now, true);
    CHECK(fake_all_off(), "out of reset before 6 ms");
    app_step(++fake_now, true);
    CHECK(!fake_all_off() && !fake_sim.on, "not out of reset after 6 ms");
    run(20);
    CHECK(fake_sim.on && fake_sim.nsc, "not sending");
    OK("simulate stop");

    static const char *const what[] = {"no chip", "version 00", "version FF", "bad FIFO"};
    for (uint32_t i = 0; i < 4; i++) {
        nsc_in_memory();
        fake_chip_missing[0] = i == 0;
        fake_version = i == 1 ? 0x00 : i == 2 ? 0xFF : 0xA1;
        fake_fifo_bad = i == 3;
        OK("simulate start");
        run(20);
        HAS("simulate", "state sending"); /* still within the 20 ms */
        run(20);
        HAS("simulate", "state no reader");
        HAS("simulate", "frames 0");
        HAS("simulate", "rate 0/s");
        CHECK(!fake_sim.starts, "%s: sent", what[i]);
        stopped(what[i]);
    }
    /* the next try starts anew, and another card forgets it */
    fake_fifo_bad = false;
    OK("simulate start");
    run(100);
    HAS("simulate", "state sending");
    OK("simulate stop");
    fake_chip_missing[0] = true;
    OK("simulate start");
    run(100);
    OK("edit id 0000000001");
    run(10);
    HAS("simulate", "state idle");
}

/* frames a second and the longest round, kept after the end */
static void test_measures(void)
{
    nsc_in_memory();
    OK("simulate start");
    run(1000);
    HAS("simulate", "rate 3");
    CHECK(sim_round_ms() >= 10 && sim_round_ms() < 20, "round %u", (unsigned)sim_round_ms());
    app_step(fake_now += 250, true);
    run(100);
    CHECK(sim_round_ms() >= 250 && sim_round_ms() < 260, "long round %u", (unsigned)sim_round_ms());
    HAS("simulate", "loop 25");
    OK("simulate stop");
    HAS("simulate", "loop 25");
    HAS("simulate", "rate 3");
    OK("simulate start");
    run(100);
    CHECK(sim_round_ms() < 20, "not anew: %u", (unsigned)sim_round_ms());
    OK("simulate stop");
}

/* the firmware's own drive writes go on beside it, for EM4100 and NSC */
static void test_beside_drive(void)
{
    static const uint8_t key[6] = {0x5A, 0x01, 0x02, 0x03, 0x04, 0x05};

    for (uint32_t nsc = 0; nsc < 2; nsc++) {
        if (nsc)
            nsc_in_memory();
        else
            em_in_memory();
        OK("simulate start");
        run(100);
        keymem_add(key, NULL);
        run(3000);
        CHECK(sim_busy() && !keymem_pending() && !keymem_writing() && !keymem_error(), "keys while sending: %u",
              (unsigned)keymem_pending());
        OK("save beside");
        run(3000);
        CHECK(sim_busy() && !cards_busy() && !cards_error(), "a card saved while sending");
        OK("test report");
        run(8000);
        CHECK(sim_busy() && !report_busy() && !strcmp(TX(report_text()), "Saved logs/test.txt"), "report while sending: %s",
              TX(report_text()));
        OK("simulate stop");
        stopped("the drive's writes");
    }
}

int sim_suite(void)
{
    test_values();
    test_em_random();
    test_fdxb_random();
    test_hid_random();
    test_rates();
    test_no_start();
    test_job();
    test_ends();
    test_made_for();
    test_fdxb_card();
    test_hid_card();
    test_nsc_card();
    test_nsc_chip();
    test_measures();
    test_beside_drive();
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    printf("  simulate: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

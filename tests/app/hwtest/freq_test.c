/* SPDX-License-Identifier: MIT */
/* The frequency measurement (docs/FREQUENCY.md) against a foreign field: values, what does not
 * count, both sides, missing parts, every way it ends, and that nothing is ever sent. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "freq.h"
#include "hwreport.h"
#include "hwtest.h"
#include "reading.h"
#include "sound.h"
#include "update.h"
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
static uint8_t block[512]; /* of an update */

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
    CHECK(!fake_lf_khz() || !freq_busy(), "own carrier while measuring");
    CHECK(!fake_tx_on() || !freq_busy(), "a transmitter while measuring");
}

static void run(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++)
        step();
}

/* as run(), by the clock: the bus takes its own time */
static void run_until(uint32_t at)
{
    while ((int32_t)(fake_now - at) < 0)
        step();
}

static freq_t get(void)
{
    freq_t f;
    freq_get(&f);
    return f;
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

static void clean(const char *what)
{
    CHECK(!freq_busy(), "%s: still measuring", what);
    CHECK(fake_freq_idle(), "%s: pins or capture left", what);
    CHECK(fake_all_off(), "%s: a reader chip awake", what);
    CHECK(!fake_freq_violations && !fake_violations, "%s: %u/%u violations", what, fake_freq_violations,
          fake_violations);
}

static uint32_t sounds(void)
{
    uint32_t n;
    bool played;
    sound_last(&n, &played);
    return n;
}

static bool near(uint32_t hz, uint32_t want, uint32_t thousandths)
{
    uint32_t off = hz > want ? hz - want : want - hz;
    return off <= (uint64_t)want * thousandths / 1000;
}

static void test_values(void)
{
    static const uint32_t hz[] = {49990, 50100, 125000, 134200, 175000, 500000};

    for (uint32_t i = 0; i < sizeof hz / sizeof hz[0]; i++) {
        for (uint32_t jitter = 0; jitter <= 2; jitter += 2) {
            unit();
            fake_freq_hz = hz[i];
            fake_freq_jitter = jitter;
            uint32_t n = sounds();
            CHECK(!freq_start(), "start");
            run(1500);
            freq_t f = get();
            CHECK(near(f.hz, hz[i], 1), "%u Hz, jitter %u: %u", hz[i], jitter, f.hz);
            CHECK(f.age < 300 && f.u8 && f.u8_known && f.setting == 1 && f.level == 480 && !f.hf,
                  "age %u setting %u level %u", f.age, f.setting, f.level);
            CHECK(sounds() == n + 1, "one sound: %u", sounds() - n);
            run(1000);
            CHECK(sounds() == n + 1 && get().age < 300, "stays, and silent");
            f = get();
            freq_stop();
            clean("values");
            CHECK(get().state == FREQ_STOPPED && get().hz == f.hz, "the value stays");
        }
    }

    /* 125.0 and 124.8 kHz, one tick apart: rounded */
    unit();
    fake_freq_hz = 125000;
    freq_start();
    run(1500);
    CHECK(get().hz == 125000, "exact: %u", get().hz);
    freq_stop();

    /* the setting with the highest level */
    for (uint32_t best = 0; best < 6; best++) {
        unit();
        fake_freq_hz = 125000;
        fake_freq_level[best] = 900;
        freq_start();
        run(1500);
        CHECK(get().setting == best + 1 && get().level == 900, "setting %u: %u", best + 1, get().setting);
        freq_stop();
        clean("setting");
    }
}

static void test_no_number(void)
{
    static const struct {
        uint32_t hz, jitter;
        bool noise;
    } bad[] = {{40000, 0, false}, {700000, 0, false}, {125000, 120, false}, {0, 0, true}, {0, 0, false}};

    for (uint32_t i = 0; i < 5; i++) {
        unit();
        fake_freq_hz = bad[i].hz;
        fake_freq_jitter = bad[i].jitter;
        fake_freq_noise = bad[i].noise;
        uint32_t n = sounds();
        freq_start();
        for (int ms = 0; ms < 3000; ms++) {
            step();
            CHECK(!get().hz, "case %u: a number, %u", i, get().hz);
        }
        CHECK(sounds() == n, "silent");
        freq_stop();
        clean("no number");
    }
}

static void test_changes(void)
{
    unit();
    fake_freq_hz = 125000;
    uint32_t n = sounds();
    freq_start();
    run(2000);

    /* a small step is averaged and silent */
    fake_freq_hz = 125500;
    run(250);
    CHECK(get().hz > 125000 && get().hz < 125500, "mean: %u", get().hz);
    run(1500);
    CHECK(near(get().hz, 125500, 1) && sounds() == n + 1, "settled: %u", get().hz);

    /* a jump shows the new value alone */
    fake_freq_hz = 134200;
    uint32_t at = fake_now;
    while (get().hz < 130000 && fake_now - at < 1000)
        step();
    CHECK(near(get().hz, 134200, 1) && fake_now - at <= 260, "jump: %u after %u ms", get().hz, fake_now - at);
    CHECK(sounds() == n + 2, "a new frequency sounds");

    /* the field goes away: the value stays and ages */
    fake_freq_hz = 0;
    run(FREQ_GONE_MS + 200);
    freq_t f = get();
    CHECK(f.state == FREQ_MEASURING && near(f.hz, 134200, 1) && f.age >= FREQ_GONE_MS, "gone: %u %u", f.hz, f.age);
    run(5000);
    CHECK(get().age >= 6000, "older: %u", get().age);
    fake_freq_hz = 134200;
    run(800);
    CHECK(get().age < 300 && sounds() == n + 2, "back, and the same: silent");
    fake_freq_hz = 0;
    run(2000);
    fake_freq_hz = 250000;
    fake_freq_level[2] = 800;
    run(800);
    CHECK(near(get().hz, 250000, 1) && get().setting == 3 && sounds() == n + 3, "another: %u setting %u", get().hz,
          get().setting);

    /* a reader that pauses */
    unit();
    fake_freq_hz = 125000;
    fake_freq_on_ms = 300;
    fake_freq_off_ms = 100;
    freq_start();
    run(1500);
    for (int ms = 0; ms < 3000; ms++) {
        step();
        CHECK(near(get().hz, 125000, 1) && get().age < FREQ_GONE_MS, "pulsed: %u, %u ms old", get().hz, get().age);
    }
    freq_stop();
    clean("pulsed");
}

/* hardware captures: a setting tuned to a harmonic gives 2 or 3 edges per period */
static void test_patterns(void)
{
    static const struct {
        uint32_t hz, best;           /* 0: no number; setting kept, 0: any */
        uint32_t pattern[6][6];      /* per setting, all 0: no edges */
        uint32_t level[6];           /* 0: as the fake has it */
    } cases[] = {
        {60000, 0, {{0}, {455, 475, 470}, {0}, {0}, {0}, {0}}, {0}},
        {60000, 0, {{0}, {455, 475, 470}, {0}, {559, 841}, {0}, {0}}, {0}},
        {60000, 4, {{0}, {455, 475, 470}, {0}, {559, 841}, {0}, {0}}, {0, 100, 0, 400}},
        {54545, 0, {{0}, {538, 513, 489}, {0}, {1542, 1537, 1542}, {0}, {1541, 1540, 1538}}, {0}},
        {54545, 0, {{0}, {538, 513, 489}, {0}, {0}, {0}, {0}}, {0}},
        {75000, 0, {{0}, {0}, {705, 415}, {0}, {0}, {0}}, {0}},
        {80000, 0, {{0}, {0}, {326, 365, 359}, {0}, {0}, {0}}, {0}},
        {93750, 0, {{0}, {0}, {0}, {254, 318, 324}, {0}, {188, 539, 169}}, {0}},
        {93750, 6, {{0}, {0}, {0}, {254, 318, 324}, {0}, {188, 539, 169}}, {0, 0, 0, 100, 0, 400}},
        {100000, 0, {{840}, {0}, {0}, {231, 609}, {840, 841, 839}, {660, 180}}, {0}},
        {100000, 4, {{840}, {0}, {0}, {231, 609}, {840, 841, 839}, {660, 180}}, {100, 0, 0, 900, 100, 0}},
        {100000, 6, {{840}, {0}, {0}, {231, 609}, {840, 841, 839}, {660, 180}}, {100, 0, 0, 100, 100, 900}},
        {50000, 0, {{547, 1134}, {1680, 1681, 1679}, {662, 1018}, {0}, {685, 995}, {0}}, {0}},
        {50000, 0, {{547, 1134}, {0}, {662, 1018}, {0}, {685, 995}, {0}}, {0}},
        {166667, 0, {{0}, {0}, {0}, {0}, {0}, {159, 181, 164}}, {0}},
        {0, 0, {{500, 700, 650, 900, 400, 800}, {0}, {0}, {0}, {0}, {0}}, {0}},
        {0, 0, {{455, 475, 470, 455, 475, 300}, {0}, {0}, {0}, {0}, {0}}, {0}},
    };

    for (uint32_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        unit();
        fake_freq_hz = cases[c].hz ? cases[c].hz : 60000;
        for (uint32_t i = 0; i < 6; i++) {
            fake_freq_deaf[i] = !cases[c].pattern[i][0];
            memcpy(fake_freq_pattern[i], cases[c].pattern[i], sizeof fake_freq_pattern[i]);
            if (cases[c].level[i])
                fake_freq_level[i] = cases[c].level[i];
        }
        freq_start();
        for (int ms = 0; ms < 3000; ms++) {
            step();
            uint32_t hz = get().hz;
            CHECK(cases[c].hz ? !hz || near(hz, cases[c].hz, 1) : !hz, "case %u: %u Hz", c, hz);
        }
        CHECK(!cases[c].hz || (near(get().hz, cases[c].hz, 1) && get().age < 300), "case %u: shows %u, %u ms old", c,
              get().hz, get().age);
        CHECK(!cases[c].best || get().setting == cases[c].best, "case %u: setting %u", c, get().setting);
        freq_stop();
        clean("pattern");
    }
}

/* single edges moved by jitter: never half the frequency */
static void test_moved(void)
{
    static const uint32_t hz[] = {500000, 545455};

    for (uint32_t c = 0; c < 4; c++) {
        unit();
        fake_freq_hz = hz[c % 2];
        if (c < 2) {
            fake_freq_moved[21] = 3; /* inside a pair: both periods off, their sum right */
            fake_freq_moved[41] = -3;
            fake_freq_moved[5] = 3;
        } else {
            fake_freq_kicks = 4;
        }
        freq_start();
        for (int ms = 0; ms < 3000; ms++) {
            step();
            uint32_t got = get().hz;
            CHECK(!got || near(got, hz[c % 2], 1), "case %u: %u Hz", c, got);
        }
        CHECK(c < 2 ? !get().hz : near(get().hz, hz[c % 2], 1) && get().age < FREQ_GONE_MS, "case %u: %u, %u ms old", c,
              get().hz, get().age);
        freq_stop();
        clean("moved");
    }
}

/* an uneven capture is taken again, within the same 25 ms */
static void test_pause(void)
{
    unit();
    fake_freq_hz = 125000;
    freq_start();
    run(2000);

    fake_freq_pauses = 1;
    uint32_t before, again = 0;
    for (int ms = 0; ms < 1000; ms++) {
        before = fake_freq_captures;
        bool paused = fake_freq_pauses;
        step();
        CHECK(get().hz == 125000 && get().age < 300, "a pause: %u, %u ms old", get().hz, get().age);
        if (paused && !fake_freq_pauses)
            again = fake_freq_captures - before;
    }
    CHECK(!fake_freq_pauses && again == 1, "once more: %u", again);

    /* paused all the time: given up after 25 ms, and no number from it */
    fake_freq_pauses = 1000000;
    before = fake_freq_captures;
    uint32_t age = get().age, at = fake_now;
    run(400);
    CHECK(get().age >= age + (fake_now - at) - 1 && fake_freq_captures - before > 10, "age %u, %u captures",
          get().age, fake_freq_captures - before);
    run(2000);
    CHECK(get().hz == 125000 && get().age >= FREQ_GONE_MS, "the old one: %u %u", get().hz, get().age);
    fake_freq_pauses = 0;
    run(800);
    CHECK(get().age < 300, "back: %u", get().age);
    freq_stop();
    clean("pause");
}

static void test_hf(void)
{
    unit();
    uint32_t n = sounds();
    freq_start();
    run(2000);
    CHECK(!get().hf, "no field, nothing noticed");
    fake_hf_idle = true; /* the receiver stops by itself: no sign of a field */
    run(2000);
    CHECK(!get().hf && sounds() == n, "nothing noticed");
    fake_hf_idle = false;
    fake_hf_field = true;
    run(400);
    CHECK(get().hf && get().hf_age < 200 && !get().hz && sounds() == n + 1, "noticed, one sound: %u", sounds() - n);
    for (int ms = 0; ms < 3000; ms++) {
        step();
        CHECK(get().hf_age < FREQ_GONE_MS, "stays: %u", get().hf_age);
    }
    CHECK(sounds() == n + 1, "once");
    fake_hf_field = false;
    run(2000);
    CHECK(get().hf && get().hf_age >= 1900, "old: %u", get().hf_age);
    fake_hf_field = true;
    run(400);
    CHECK(sounds() == n + 1, "back soon: silent");

    /* both */
    fake_freq_hz = 125000;
    run(1500);
    CHECK(get().hz && get().hf && get().hf_age < 200 && get().age < 300, "both");
    freq_stop();
    clean("hf");
}

static void test_parts(void)
{
    unit();
    fake_freq_u8 = false;
    fake_freq_hz = 125000;
    fake_hf_field = true;
    freq_start();
    run(2000);
    freq_t f = get();
    CHECK(f.u8_known && !f.u8 && !f.hz && f.hf && f.hf_age < 200, "without U8: 13.56 all the same");
    CHECK(fake_freq_idle(), "125 kHz pins given back");
    freq_stop();
    clean("no U8");

    unit();
    fake_chip_missing[0] = true;
    fake_freq_hz = 125000;
    fake_hf_field = true;
    freq_start();
    run(2000);
    CHECK(get().hz && !get().hf && get().no_reader, "without reader 1");
    freq_stop();
    clean("no reader");

    unit(); /* version answered, FIFO broken: no chip, not "no foreign reader" */
    fake_fifo_bad = true;
    fake_hf_field = true;
    freq_start();
    run(2000);
    CHECK(!get().hf && get().no_reader, "bad FIFO");
    CHECK(fake_all_off(), "bad FIFO: reader left on");
    freq_stop();
    clean("bad FIFO");

    unit();
    fake_chip_missing[0] = true;
    fake_freq_u8 = false;
    freq_start();
    run(2000);
    CHECK(!get().hz && !get().hf && get().no_reader && !get().u8 && get().state == FREQ_MEASURING, "without both");
    freq_stop();
    clean("neither");
}

/* each way of ending, after every step of the first round and of a measurement */
static void test_ends(void)
{
    for (int way = 0; way < 4; way++) {
        for (uint32_t n = 0; n < 1400; n += n < 450 ? 1 : 37) {
            unit();
            fake_freq_hz = 125000;
            fake_hf_field = n & 1;
            CHECK(!freq_start(), "start");
            run(n);
            if (way == 0) {
                freq_stop();
            } else if (way == 1) {
                freq_reset(); /* another page */
            } else if (way == 2) {
                update_block(block, fake_now);
                CHECK(update_state() == UPDATE_RECEIVING, "an update arrives: %d", (int)update_state());
                step();
            } else {
                app_later(ACTION_OFF);
            }
            clean(way == 0 ? "stop" : way == 1 ? "page" : way == 2 ? "update" : "off");
        }
    }

    /* 2 minutes without any field */
    unit();
    fake_usb = false;
    uint32_t at = fake_now;
    freq_start();
    run_until(at + FREQ_LIMIT_MS - 100);
    CHECK(freq_busy() && app_pending() == ACTION_NONE, "awake, and still measuring: %d %d at %u", (int)freq_busy(),
          (int)app_pending(), fake_now);
    run_until(at + FREQ_LIMIT_MS + 100);
    clean("time limit");
    CHECK(get().state == FREQ_STOPPED, "stopped");

    /* a field starts the time again */
    unit();
    freq_start();
    run(60000);
    fake_hf_field = true;
    run(1000);
    fake_hf_field = false;
    run_until(fake_now + FREQ_LIMIT_MS - 2000);
    CHECK(freq_busy(), "two minutes from the last field");
    run(3000);
    clean("time limit again");
}

static void test_exclusion(void)
{
    unit();
    fake_classic(16, 0, 4);
    CHECK(!app_read(WHERE_ALL), "read");
    CHECK(freq_start() && !freq_busy(), "not while a card is read");
    reading_cancel();
    CHECK(!hwtest_start(T_CPU), "test");
    CHECK(freq_start() != NULL, "not while a test runs");
    hwtest_stop();
    CHECK(!report_start(), "report");
    CHECK(freq_start() != NULL, "not while the report is written");
    for (int i = 0; i < 20000 && report_busy(); i++) {
        step();
        if (!app_medium_present())
            app_medium_refused();
    }
    run(10);

    CHECK(!freq_start(), "start");
    CHECK(!freq_start(), "again is no error");
    CHECK(app_read(WHERE_ALL) && app_detect(WHERE_ALL) && !reading_active(), "no card pass meanwhile");
    CHECK(cards_save("x") != NULL && report_start() != NULL, "no file work");
    CHECK(strstr(say("readers"), "error busy") && strstr(say("lf"), "error busy") && strstr(say("read"), "error"),
          "by command: %s", out);
    CHECK(freq_busy(), "still measuring");
    CHECK(!app_format() && !freq_busy(), "format ends it");
    clean("format");
}

static void test_commands(void)
{
    unit();
    CHECK(strstr(say("freq"), "idle\r\nlf none\r\nhf none\r\nu8 unknown\r\nok"), "%s", out);
    CHECK(strstr(say("help"), "freq [start|stop]"), "%s", out);
    fake_freq_hz = 125000;
    fake_hf_field = true;
    CHECK(strstr(say("freq start"), "ok") && freq_busy(), "%s", out);
    run(1500);
    const char *s = say("freq");
    CHECK(strstr(s, "measuring\r\nlf 125000 Hz\r\nlevel 480\r\nsetting 1\r\nage ") && strstr(s, "hf noticed\r\nage ") &&
              strstr(s, "u8 yes\r\nok"),
          "%s", s);
    CHECK(strstr(say("freq stop"), "ok") && !freq_busy(), "%s", out);
    clean("command");
    CHECK(strstr(say("freq"), "stopped\r\nlf 125000 Hz"), "%s", out);
    CHECK(strstr(say("freq now"), "error") && strstr(say("freqs"), "error unknown"), "%s", out);
    CHECK(!hwtest_start(T_CPU), "test");
    CHECK(strstr(say("freq start"), "error busy"), "%s", out);
    hwtest_stop();
}

int freq_suite(const char *images)
{
    char path[1024];

    snprintf(path, sizeof path, "%s/new_s.uf2", images);
    FILE *file = fopen(path, "rb");
    if (!file || fread(block, 1, sizeof block, file) != sizeof block) {
        printf("FAIL: no %s\n", path);
        return 1;
    }
    fclose(file);
    test_values();
    test_no_number();
    test_changes();
    test_pause();
    test_patterns();
    test_moved();
    test_hf();
    test_parts();
    test_ends();
    test_exclusion();
    test_commands();
    CHECK(longest <= 20, "a step of %u ms", longest);
    printf("  freq: longest step %u ms\n", longest);
    printf("  freq: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

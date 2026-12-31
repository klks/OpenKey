/* SPDX-License-Identifier: MIT */
/* The buzzer: patterns on a fake timer, the setting, when nothing sounds, with and without the pack. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "cmd.h"
#include "fake.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_text.h"
#include "memcard.h"
#include "ok_layout.h"
#include "reading.h"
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

static void run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 5) {
        fake_now += 5;
        app_step(fake_now, true);
    }
}

static void boot(void)
{
    app_init();
    cmd_init();
}

static void unit(void)
{
    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    ok_layout_create();
    fake_plat_reset();
    fake_rf_reset();
    fake_now = 1000;
    boot();
}

static uint32_t counted(void)
{
    uint32_t n;
    bool played;
    sound_last(&n, &played);
    return n;
}

/* the last one asked for, and whether it was heard */
static bool asked(const char *name, bool heard)
{
    uint32_t n;
    bool played;
    const char *last = sound_last(&n, &played);
    return last && !strcmp(last, name) && played == heard;
}

typedef struct {
    uint32_t hz, ms;
} want_t;

static void test_patterns(void)
{
    static const want_t key[] = {{2700, 15}}, good[] = {{2300, 80}, {2700, 80}}, bad[] = {{2300, 300}},
                        ask[] = {{2700, 60}, {0, 60}, {2700, 60}, {0, 60}, {2700, 60}};
    static const struct {
        sound_t s;
        const want_t *part;
        uint32_t parts, ms;
    } all[] = {{SOUND_KEY, key, 1, 15}, {SOUND_GOOD, good, 2, 160}, {SOUND_BAD, bad, 1, 300},
               {SOUND_ASK, ask, 5, 300}};

    unit();
    for (uint32_t i = 0; i < 4; i++) {
        fake_tone_clear();
        sound_play(all[i].s);
        fake_now += all[i].ms - 1;
        CHECK(plat_tone_running(), "%s ends too early", sound_name(all[i].s));
        fake_now += 2;
        CHECK(!plat_tone_running() && !fake_buzzer, "%s: still on, or the pin high", sound_name(all[i].s));
        CHECK(fake_part_count == all[i].parts, "%s: %u parts", sound_name(all[i].s), fake_part_count);
        for (uint32_t k = 0; k < all[i].parts && k < fake_part_count; k++) {
            const fake_part_t *p = &fake_parts[k];
            const want_t *w = &all[i].part[k];
            uint32_t us = p->half_us * p->halves;
            CHECK(us <= w->ms * 1000 && us + 500 >= w->ms * 1000, "%s part %u: %u us", sound_name(all[i].s), k, us);
            if (w->hz) {
                uint32_t hz = 1000000 / (2 * p->half_us);
                CHECK(hz + 10 >= w->hz && hz <= w->hz + 10, "%s part %u: %u Hz", sound_name(all[i].s), k, hz);
                CHECK(p->rises >= p->halves / 2, "%s part %u: no square wave", sound_name(all[i].s), k);
            } else {
                CHECK(!p->rises, "%s part %u: not silent", sound_name(all[i].s), k);
            }
        }
    }
}

static void test_priority(void)
{
    unit();
    sound_play(SOUND_GOOD);
    uint32_t starts = fake_starts;
    sound_play(SOUND_KEY);
    CHECK(asked("key", false) && fake_starts == starts, "a key never cuts off another");
    run(200);
    sound_play(SOUND_KEY);
    CHECK(asked("key", true), "after it");
    sound_play(SOUND_BAD);
    CHECK(asked("bad", true), "a new one replaces a key");
    sound_play(SOUND_ASK);
    CHECK(asked("ask", true) && counted() == 5, "and replaces another: %u", counted());
}

static void test_setting(void)
{
    unit();
    CHECK(strstr(say("sound"), "none 0\r\nok"), "nothing yet: %s", out);
    CHECK(strstr(say("set"), "sound all"), "default: %s", out);
    CHECK(strstr(say("sound key"), "ok") && strstr(say("sound"), "key 1 played"), "%s", out);
    run(50);

    say("set sound results");
    CHECK(asked("good", true), "choosing plays good");
    run(400);
    say("sound key");
    CHECK(asked("key", false), "no key clicks");
    for (const char *const *n = (const char *const[]){"sound good", "sound bad", "sound ask", NULL}; *n; n++) {
        say(*n);
        CHECK(strstr(say("sound"), "played"), "%s: %s", *n, out);
        run(400);
    }

    say("sound good");
    fake_buzzer = true;
    uint32_t n = counted(), starts = fake_starts;
    say("set sound off");
    CHECK(!plat_tone_running() && !fake_buzzer && counted() == n && fake_starts == starts, "off: nothing");
    for (int s = 0; s < SOUND_COUNT; s++) {
        sound_play((sound_t)s);
        CHECK(asked(sound_name((sound_t)s), false), "off leaves out %s", sound_name((sound_t)s));
    }
    CHECK(fake_starts == starts, "not one");
    sound_force(SOUND_BAD);
    CHECK(asked("bad", true), "the buzzer test is heard");
    run(100);
    CHECK(plat_tone_running(), "and not cut");
    run(400);

    say("set sound all");
    CHECK(asked("good", true), "good again");
    run(400);
    n = counted();
    say("set sound all");
    CHECK(counted() == n, "the same value again: nothing");

    CHECK(strstr(say("sound loud"), "error") && strstr(say("set sound loud"), "error") &&
              strstr(say("set sound"), "error") && strstr(say("sound key key"), "error"),
          "refused: %s", out);

    /* stored over a restart */
    say("set sound off");
    run(1500);
    boot();
    CHECK(settings_get(SET_SOUND) == SOUND_SET_OFF, "after a restart");
}

static void test_field(void)
{
    unit();
    reading_read(fake_now, WHERE_ALL);
    sound_play(SOUND_GOOD);
    CHECK(asked("good", false) && !plat_tone_running(), "not while a card is searched for");
    reading_cancel();
    sound_play(SOUND_GOOD);
    CHECK(plat_tone_running(), "after it");
    reading_read(fake_now, WHERE_ALL);
    run(10);
    CHECK(!plat_tone_running() && !fake_buzzer, "a search stops it");
    reading_cancel();
    CHECK(!plat_tone_running(), "cancelled: silent");
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t t = 0; t < 2000 && reading_active(); t += 5)
        run(5);
    CHECK(!reading_active() && asked("bad", true), "no card: told after the pass");
}

static void test_off(void)
{
    static const char *const ways[] = {"reboot", "off", "recovery"};

    for (int i = 0; i < 3; i++) {
        unit();
        say(ways[i]);
        run(300);
        sound_play(SOUND_BAD);
        fake_buzzer = true;
        run(150);
        CHECK(fake_reboots + fake_offs + fake_recoveries == 1 && !plat_tone_running() && !fake_buzzer,
              "%s: the pin low", ways[i]);
    }
}

static void file_done(void)
{
    for (int i = 0; i < 4000 && cards_busy(); i++)
        run(5);
    run(5);
}

static void test_files(void)
{
    card_t c;

    unit();
    fake_usb = false;
    CHECK(!app_format(), "format");
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        run(5);
    memset(&c, 0, sizeof c);
    c.kind = CARD_EM4100;
    c.periods = 64;
    memcard_set(&c);

    uint32_t n = counted();
    CHECK(!cards_save("One"), "save");
    file_done();
    CHECK(counted() == n + 1 && asked("good", true), "saved: good");
    run(500);
    CHECK(!cards_rename("One.rfid", "Two"), "rename");
    file_done();
    CHECK(counted() == n + 2 && asked("good", true), "renamed: good");
    run(500);
    CHECK(!cards_load("Two.rfid"), "load");
    file_done();
    CHECK(counted() == n + 2, "loading says nothing");
    CHECK(!cards_delete("Two.rfid"), "delete");
    file_done();
    CHECK(counted() == n + 3 && asked("good", true), "deleted: good");
    run(500);
    CHECK(!cards_delete("Two.rfid"), "delete again");
    file_done();
    CHECK(counted() == n + 4 && asked("bad", true), "failed: bad");
    run(500);

    fake_usb = true;
    static uint8_t sector[4096];
    app_usb_write(1500, sector);
    CHECK(!cards_delete("Two.rfid"), "the PC is writing");
    run(100);
    cards_cancel();
    run(100);
    CHECK(counted() == n + 4, "cancelled: nothing");

    /* the same without the pack's texts */
    fake_texts_need_pack = true;
    CHECK(!text_from_pack(), "no pack");
    CHECK(!cards_delete("Two.rfid"), "the PC is writing, no pack");
    run(100);
    cards_cancel();
    run(100);
    CHECK(cards_stopped() && counted() == n + 4, "cancelled without the pack: nothing");
    fake_texts_need_pack = false;
}

int sound_suite(void)
{
    test_patterns();
    test_priority();
    test_setting();
    test_field();
    test_off();
    test_files();
    printf("  sound: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

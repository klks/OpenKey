/* SPDX-License-Identifier: MIT */
/* HID and FDX-B: the decoders against the values of docs/spec/lf_formats.md and signals made here,
 * then reading, files, editing and the commands on the models. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cmd.h"
#include "em4100.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "input.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_rhythm.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "t5577.h"
#include "volume.h"

int lf_suite(void);

static long checks, failures;
static uint32_t longest_step;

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

static uint32_t seed = 3;

static uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

/* 118, 1603 and 999 123456789012 of the spec */
#define SPEC_HID  0x02006EC0C86ull
#define SPEC_DATA 0x8000F9DCBE991A14ull

static const uint32_t spec_hid[HID_WORDS] = {0x1D555955u, 0x5569A9A5u, 0x55A59569u};
static const uint32_t spec_fdxb[FDXB_WORDS] = {0x0025158Cu, 0xCDF6779Fu, 0x80407A1Eu, 0xD8040201u};

static void test_values(void)
{
    static const uint8_t number[8] = {0x14, 0x1A, 0x99, 0xBE, 0xDC, 0xF9, 0x00, 0x80};
    uint32_t w[4];
    char hex[HID_DIGITS + 1];

    CHECK(hid_26(118, 1603) == SPEC_HID && hid_is_26(SPEC_HID), "26 bit");
    CHECK(hid_facility(SPEC_HID) == 118 && hid_number(SPEC_HID) == 1603, "facility, number");
    for (uint32_t b = 0; b < 44; b++)
        CHECK(b >= 26 || !hid_is_26(SPEC_HID ^ 1ull << b) == (b != 37), "bit %u wrong", b);
    hid_hex(hex, SPEC_HID);
    CHECK(!strcmp(hex, "02006EC0C86"), "%s", hex);
    hid_frame(SPEC_HID, w);
    CHECK(!memcmp(w, spec_hid, sizeof spec_hid), "blocks %08X %08X %08X", w[0], w[1], w[2]);
    CHECK(fdxb_crc(number, 8) == 0xB70B, "crc");
    fdxb_frame(SPEC_DATA, 0, w);
    CHECK(!memcmp(w, spec_fdxb, sizeof spec_fdxb), "blocks %08X %08X %08X %08X", w[0], w[1], w[2], w[3]);
}

/* ---- signals ---- */

#define MOST 8192u

/* distances in us; level: after the edge that ends each */
static struct {
    uint16_t us[MOST];
    uint8_t high[MOST];
    uint32_t n;
    uint8_t level;
} sig;

static void clear(void)
{
    sig.n = 0;
    sig.level = 0;
}

static void edge(uint32_t us)
{
    if (sig.n < MOST) {
        sig.level ^= 1;
        sig.us[sig.n] = (uint16_t)us;
        sig.high[sig.n++] = sig.level;
    }
}

static uint32_t bit_of(const uint32_t *w, uint32_t i)
{
    return w[i / 32] >> (31 - i % 32) & 1;
}

/* FSK as a chip counts it: what is left of a bit goes to the next, whatever its kind */
static void hid_signal(const uint32_t *w, uint32_t passes)
{
    uint32_t spare = 0;

    for (uint32_t i = 0; i < 96 * passes; i++) {
        uint32_t one = bit_of(w, i % 96), wave = one ? 10 : 8;
        for (spare += 50; spare >= wave; spare -= wave) {
            edge(wave * 4);
            edge(wave * 4);
        }
    }
}

/* differential biphase, half a bit is us */
static void fdxb_signal(const uint32_t *w, uint32_t passes, uint32_t us)
{
    for (uint32_t i = 0; i < 128 * passes; i++) {
        if (bit_of(w, i % 128)) {
            edge(2 * us);
        } else {
            edge(us);
            edge(us);
        }
    }
}

/* Manchester as EM4100, SID and GID; with the terminator H L H H H L H H before each pass */
static void manchester_signal(const uint32_t *w, uint32_t words, uint32_t passes, uint32_t half, bool mark)
{
    uint32_t level = 0, run = 0;

    for (uint32_t p = 0; p < passes; p++) {
        for (uint32_t i = 0; i < words * 64 + (mark ? 8 : 0); i++) {
            uint32_t k = mark ? i - 8 : i;
            uint32_t now = mark && i < 8 ? 0xBBu >> (7 - i) & 1 : bit_of(w, k / 2) ^ (k & 1);
            if (now != level && run) {
                edge(run * half);
                run = 0;
            }
            level = now;
            run++;
        }
    }
}

typedef struct {
    uint32_t from, jitter, late; /* first distance; us either way; a falling edge later */
    uint32_t lose;               /* every nth edge is lost, 0: none */
    uint32_t zero;               /* every nth distance the capture lost edges, 0: none */
} how_t;

/* the distances as the unit would see them; feed() gets each with the level after it */
static void play(const how_t *h, void (*feed)(uint16_t edge))
{
    int32_t owed = 0;
    uint32_t held = 0;

    for (uint32_t i = h->from; i < sig.n; i++) {
        int32_t shift = h->jitter ? (int32_t)(rnd() % (2 * h->jitter + 1)) - (int32_t)h->jitter : 0;
        if (!sig.high[i])
            shift += (int32_t)h->late;
        uint32_t us = (uint32_t)((int32_t)sig.us[i] + shift - owed);
        owed = shift;
        if (h->lose && i % h->lose == h->lose / 2) { /* this edge and the next do not show */
            held += us;
            continue;
        }
        if (h->lose && held && i % h->lose == h->lose / 2 + 1) {
            held += us;
            continue;
        }
        feed((uint16_t)((us + held) | (sig.high[i] ? LF_HIGH : 0)));
        held = 0;
        if (h->zero && i % h->zero == h->zero - 1)
            feed(0);
    }
}

static lf_hid_t hid;
static lf_fdxb_t fdxb;
static em4100_t em;
static lf_rhythm_t rhythm;

static struct {
    uint32_t hid, fdxb, em; /* frames accepted */
    uint64_t hid_bits, data;
    uint32_t app;
} heard;

static void feed_hid(uint16_t e)
{
    heard.hid += hid_edge(&hid, e, &heard.hid_bits);
}

static void feed_fdxb(uint16_t e)
{
    heard.fdxb += fdxb_edge(&fdxb, e & ~LF_HIGH, &heard.data, &heard.app);
}

static void feed_all(uint16_t e)
{
    uint8_t id[EM4100_ID];
    uint32_t periods;

    feed_hid(e);
    feed_fdxb(e);
    heard.em += em4100_edge(&em, e & ~LF_HIGH, id, &periods);
    lf_rhythm_edge(&rhythm, e & ~LF_HIGH);
}

static void listen_anew(void)
{
    hid_init(&hid);
    fdxb_init(&fdxb);
    em4100_init(&em, 125);
    lf_rhythm_init(&rhythm);
    memset(&heard, 0, sizeof heard);
}

static uint64_t random_hid(void)
{
    return ((uint64_t)rnd() << 24 ^ rnd()) & HID_MOST;
}

static void test_hid_decoder(void)
{
    uint32_t w[3], words[3];

    for (uint32_t k = 0; k < 1000; k++) {
        uint64_t bits = k % 3 ? random_hid() : hid_26(rnd() % 256, rnd() % 65536);
        how_t h = {.from = rnd() % 1000, .jitter = k % 2 ? 3 : 0, .late = k % 4 < 2 ? 0 : 6};
        hid_frame(bits, w);
        clear();
        hid_signal(w, 5);
        listen_anew();
        play(&h, feed_hid);
        CHECK(heard.hid && heard.hid_bits == bits && !hid.bad && hid.signal, "%u: %u frames, %u bad", k, heard.hid,
              hid.bad);
    }

    /* the form in which others show it, three bits further: the same on air */
    static const uint32_t turned[3] = {0xEAAACAAAu, 0xAB4D4D2Au, 0xAD2CAB48u};
    clear();
    hid_signal(turned, 5);
    listen_anew();
    play(&(how_t){0}, feed_hid);
    CHECK(heard.hid && heard.hid_bits == SPEC_HID, "rotated");

    /* one frame is not enough, two that do not follow each other are */
    clear();
    hid_signal(spec_hid, 1);
    for (uint32_t i = 0; i < 20; i++)
        edge(32);
    listen_anew();
    play(&(how_t){0}, feed_hid);
    CHECK(!heard.hid && hid.frames <= 1, "one frame");
    clear();
    for (uint32_t k = 0; k < 2; k++) {
        hid_signal(spec_hid, 1);
        for (uint32_t i = 0; i < 30; i++) /* ends the last bit */
            edge(32);
        for (uint32_t i = 0; i < 40; i++)
            edge(300);
    }
    listen_anew();
    play(&(how_t){0}, feed_hid);
    CHECK(heard.hid && heard.hid_bits == SPEC_HID, "not one after the other: %u", hid.frames);

    /* lost edges: a pass is spoilt, the next ones count; and nothing wrong comes out */
    for (uint32_t k = 0; k < 2; k++) {
        how_t h = {.lose = k ? 0 : 2717, .zero = k ? 2900 : 0, .jitter = 3};
        clear();
        hid_signal(spec_hid, 7);
        listen_anew();
        play(&h, feed_hid);
        CHECK(heard.hid && heard.hid_bits == SPEC_HID, "%s: %u frames", k ? "buffer full" : "lost edge", hid.frames);
    }
    for (uint32_t every = 7; every < 1200; every += 13) {
        clear();
        hid_signal(spec_hid, 4);
        listen_anew();
        play(&(how_t){.lose = every}, feed_hid);
        CHECK(!heard.hid || heard.hid_bits == SPEC_HID, "every %uth lost: another number", every);
        listen_anew();
        play(&(how_t){.zero = every}, feed_hid);
        CHECK(!heard.hid || heard.hid_bits == SPEC_HID, "full every %u: another number", every);
    }

    /* one wrong bit: a pair that is none */
    for (uint32_t b = 0; b < 96; b++) {
        memcpy(words, spec_hid, sizeof words);
        words[b / 32] ^= 0x80000000u >> b % 32;
        clear();
        hid_signal(words, 4);
        listen_anew();
        play(&(how_t){0}, feed_hid);
        CHECK(!heard.hid && !hid.frames, "bit %u wrong: accepted", b);
        /* at the end a wrong bit can make a run too long to be one */
        CHECK(b < 8 ? !hid.bad : b == 95 || hid.bad > 0, "bit %u wrong: %u bad", b, hid.bad);
    }

    /* noise */
    listen_anew();
    for (uint32_t i = 0; i < 2000000; i++) {
        uint32_t v = rnd(), us = i % 7 ? 24 + v % 70 : 20 + v % 1500;
        feed_hid((uint16_t)(v % 9000 ? us | (i & 1 ? LF_HIGH : 0) : 0));
    }
    CHECK(!heard.hid && !hid.frames, "noise: %u", hid.frames);
    listen_anew();
    for (uint32_t i = 0; i < 100000; i++)
        feed_hid((uint16_t)((20 + rnd() % 700) | (i & 1 ? LF_HIGH : 0)));
    CHECK(!hid.signal, "noise is no signal");
    /* one frequency only */
    listen_anew();
    for (uint32_t i = 0; i < 20000; i++)
        feed_hid((uint16_t)(32 | (i & 1 ? LF_HIGH : 0)));
    CHECK(!hid.frames && !hid.bad, "a plain carrier");
}

static void test_fdxb_decoder(void)
{
    uint32_t w[4], words[4];

    for (uint32_t k = 0; k < 1000; k++) {
        uint64_t data = (uint64_t)rnd() << 40 ^ (uint64_t)rnd() << 20 ^ rnd();
        uint32_t app = k % 3 ? 0 : rnd() & FDXB_APP_MOST;
        how_t h = {.from = rnd() % 200, .jitter = k % 2 ? 10 : 0, .late = k % 4 < 2 ? 0 : 3};
        fdxb_frame(data, app, w);
        clear();
        fdxb_signal(w, 4, 119);
        listen_anew();
        play(&h, feed_fdxb);
        CHECK(heard.fdxb && heard.data == data && heard.app == app && fdxb.signal, "%u: %u frames, %u bad", k,
              heard.fdxb, fdxb.bad);
    }
    clear();
    fdxb_signal(spec_fdxb, 1, 119);
    listen_anew();
    play(&(how_t){0}, feed_fdxb);
    CHECK(!heard.fdxb && fdxb.frames == 1, "one frame");

    for (uint32_t k = 0; k < 2; k++) {
        how_t h = {.lose = k ? 0 : 419, .zero = k ? 500 : 0, .jitter = 8};
        clear();
        fdxb_signal(spec_fdxb, 8, 119);
        listen_anew();
        play(&h, feed_fdxb);
        CHECK(heard.fdxb && heard.data == SPEC_DATA, "%s: %u frames", k ? "buffer full" : "lost edge", fdxb.frames);
    }
    /* a lone short one is skipped */
    clear();
    for (uint32_t p = 0; p < 3; p++) {
        fdxb_signal(spec_fdxb, 1, 119);
        edge(238);
        edge(119);
        edge(238);
    }
    listen_anew();
    play(&(how_t){0}, feed_fdxb);
    CHECK(fdxb.frames >= 2 && heard.data == SPEC_DATA, "lone short: %u", fdxb.frames);

    for (uint32_t every = 5; every < 400; every += 7) {
        clear();
        fdxb_signal(spec_fdxb, 5, 119);
        listen_anew();
        play(&(how_t){.lose = every}, feed_fdxb);
        CHECK(!heard.fdxb || heard.data == SPEC_DATA, "every %uth lost: another number", every);
    }

    /* one wrong bit anywhere: header, a fixed one, data or CRC */
    for (uint32_t b = 0; b < 128; b++) {
        memcpy(words, spec_fdxb, sizeof words);
        words[b / 32] ^= 0x80000000u >> b % 32;
        clear();
        fdxb_signal(words, 4, 119);
        listen_anew();
        play(&(how_t){0}, feed_fdxb);
        /* the application bits are not covered by the CRC */
        bool app = b >= 101 && (b - 11) % 9 != 8;
        CHECK(app ? heard.fdxb && heard.app : !heard.fdxb && !fdxb.frames, "bit %u wrong", b);
        bool covered = b >= 11 && b < 101 && (b - 11) % 9 != 8;
        CHECK(covered ? fdxb.bad > 0 : !fdxb.bad, "bit %u wrong: %u CRC errors", b, fdxb.bad);
    }

    listen_anew();
    for (uint32_t i = 0; i < 2000000; i++) {
        uint32_t v = rnd(), us = i % 50 ? (1 + v % 2) * 119 + v % 21 - 10 : 20 + v % 900;
        feed_fdxb((uint16_t)(v % 9000 ? us : 0));
    }
    CHECK(!heard.fdxb, "noise: %u", heard.fdxb);
    listen_anew();
    for (uint32_t i = 0; i < 100000; i++)
        feed_fdxb((uint16_t)(20 + rnd() % 700));
    CHECK(!fdxb.signal, "noise is no signal");
}

/* no decoder takes the frames of another kind for its own */
static void test_cross(void)
{
    uint32_t w[7];

    for (uint32_t k = 0; k < 40; k++) {
        uint8_t id[EM4100_ID];
        for (uint32_t i = 0; i < EM4100_ID; i++)
            id[i] = (uint8_t)rnd();
        uint64_t f = em4100_frame(id);
        w[0] = (uint32_t)(f >> 32);
        w[1] = (uint32_t)f;
        /* EM4100 at 64, 32 and 16 periods, at 125 and at 134.2 kHz */
        for (uint32_t half = 64; half <= 256; half *= 2) {
            for (uint32_t slow = 0; slow < 2; slow++) {
                clear();
                manchester_signal(w, 2, 6, slow ? half * 125 / 134 : half, false);
                listen_anew();
                play(&(how_t){.jitter = 4}, feed_all);
                CHECK(!heard.hid && !heard.fdxb && !hid.frames && !fdxb.frames, "EM4100 %u us taken", half);
            }
        }
        /* SID and GID at 32, 40, 50 and 64 periods */
        static const uint32_t halves[4] = {128, 160, 200, 256};
        uint32_t words = 1 + k % 7;
        for (uint32_t i = 0; i < words; i++)
            w[i] = rnd() << 16 ^ rnd();
        for (uint32_t r = 0; r < 4; r++) {
            for (uint32_t slow = 0; slow < 2; slow++) {
                clear();
                manchester_signal(w, words, 4, slow ? halves[r] * 125 / 134 : halves[r], k & 1);
                listen_anew();
                play(&(how_t){.jitter = 4}, feed_all);
                CHECK(!heard.hid && !heard.fdxb && !heard.em && !hid.frames && !fdxb.frames, "%s %u us taken",
                      k & 1 ? "SID" : "GID", halves[r]);
            }
        }
    }
    for (uint32_t k = 0; k < 40; k++) {
        hid_frame(random_hid(), w);
        clear();
        hid_signal(w, 4);
        listen_anew();
        play(&(how_t){.jitter = 3}, feed_all);
        CHECK(heard.hid && !heard.fdxb && !heard.em && !fdxb.frames, "HID taken");
        CHECK(lf_rhythm_found(&rhythm) == RHYTHM_NONE, "HID has no rhythm");
        fdxb_frame((uint64_t)rnd() << 40 ^ rnd(), 0, w);
        for (uint32_t half = 119; half <= 128; half += 9) { /* read at 134.2 and at 125 kHz */
            clear();
            fdxb_signal(w, 4, half);
            listen_anew();
            play(&(how_t){.jitter = 4}, feed_all);
            CHECK(heard.fdxb && !heard.hid && !heard.em && !hid.frames, "FDX-B taken");
        }
    }
}

/* ---- reading ---- */

static void step(void)
{
    fake_now += 1;
    uint64_t before = fake_now;
    reading_step(fake_now);
    if (fake_now - before > longest_step)
        longest_step = (uint32_t)(fake_now - before);
}

static void finish(void)
{
    for (uint32_t i = 0; i < 20000 && reading_active(); i++)
        step();
    CHECK(!reading_active() && fake_all_off() && !fake_violations, "%u violations", (unsigned)fake_violations);
}

static void fresh(void)
{
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
}

static uint32_t run(void)
{
    uint32_t from = fake_now;

    reading_read(fake_now, WHERE_ALL);
    finish();
    return fake_now - from;
}

static uint32_t look(void)
{
    uint32_t from = fake_now;

    reading_detect(fake_now, WHERE_ALL);
    finish();
    return fake_now - from;
}

/* a tag with these words; t55: a T5577 set for them */
static void tag(uint32_t kind, const uint32_t *w, bool t55)
{
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .late_us = kind == 4 ? 3 : 8, .jitter_us = 3,
                            .other = (uint8_t)kind, .t55 = t55};
    fake_tag.at125 = true;
    fake_tag.at134 = kind == 4 || t55;
    memcpy(fake_tag.page0 + 1, w, (kind == 4 ? 4 : 3) * sizeof w[0]);
    if (t55) {
        fake_tag.page0[0] = kind == 4 ? T55_FDXB_CONFIG : T55_HID_CONFIG;
        fake_tag.page1[1] = 0xE0158A46u;
    }
}

static void check_entry(const char *type, const char *number)
{
    char got_type[24], id[2 * ISO_UID_MAX + 1];

    CHECK(reading_end() == END_FOUND && reading_found_count() == 1, "%s: %u listed, end %d", type,
          (unsigned)reading_found_count(), reading_end());
    if (!reading_found_count())
        return;
    reading_describe(reading_found(0), got_type, sizeof got_type, id);
    CHECK(!strcmp(got_type, type) && !strcmp(id, number), "%s %s listed as %s %s", type, number, got_type, id);
}

static void test_reading(void)
{
    const uint64_t other = 0x12345678ABCull;
    uint32_t w[4], most_hid = 0, most_fdxb = 0;

    for (uint32_t t55 = 0; t55 < 2; t55++) {
        for (uint32_t start = 0; start < 3; start++) {
            fresh();
            tag(3, spec_hid, t55);
            fake_tag.start_half = start * 53;
            uint32_t ms = run();
            const card_t *c = memcard();
            CHECK(reading_end() == END_CARD && c->kind == CARD_HID && c->hid == SPEC_HID && c->khz == 125,
                  "HID %u/%u: kind %d end %d", t55, start, c->kind, reading_end());
            most_hid = ms > most_hid ? ms : most_hid;
            CHECK(!fake_lf_commands, "a command to a HID tag");

            look();
            check_entry("HID", "118,1603");
            CHECK(reading_read_found(fake_now, 0), "chosen");
            finish();
            CHECK(memcard()->kind == CARD_HID && memcard()->hid == SPEC_HID, "chosen HID");
        }

        /* application and reserved bits are kept */
        uint64_t data = SPEC_DATA | 0x5A5Bull << 48;
        fdxb_frame(data, 0xC0FFEE, w);
        fresh();
        tag(4, w, t55);
        uint32_t ms = run();
        const card_t *c = memcard();
        CHECK(reading_end() == END_CARD && c->kind == CARD_FDXB && card_fdxb_data(c) == data &&
                  c->fdx_app == 0xC0FFEE && c->fdx_country == 999 && c->fdx_number == 123456789012ull &&
                  c->fdx_animal,
              "FDX-B %u: kind %d end %d", t55, c->kind, reading_end());
        most_fdxb = ms > most_fdxb ? ms : most_fdxb;
        CHECK(!fake_lf_commands, "a command to an FDX-B tag");
        ms = look();
        CHECK(ms < 600, "FDX-B ends the low frequency part: %u ms", ms);
        check_entry("FDX-B", "999 123456789012");
        CHECK(reading_read_found(fake_now, 0), "chosen");
        finish();
        CHECK(memcard()->kind == CARD_FDXB && card_fdxb_data(memcard()) == data, "chosen FDX-B");
    }

    fresh();
    hid_frame(other, w);
    tag(3, w, false);
    run();
    CHECK(memcard()->kind == CARD_HID && memcard()->hid == other, "other HID");
    look();
    check_entry("HID", "12345678ABC");

    /* another tag than the chosen one */
    hid_frame(SPEC_HID, w);
    tag(3, w, false);
    CHECK(reading_read_found(fake_now, 0), "chosen");
    finish();
    CHECK(reading_end() == END_NOT_FOUND && memcard()->hid == other, "changed: end %d", reading_end());
    fake_tag.present = false;
    CHECK(reading_read_found(fake_now, 0), "chosen");
    finish();
    CHECK(reading_end() == END_NOT_FOUND, "gone: end %d", reading_end());

    /* beside a 13.56 MHz card, and only where the low frequencies are looked at */
    fresh();
    tag(3, spec_hid, false);
    fake_classic(16, 0, 4);
    look();
    CHECK(reading_found_count() == 2 && reading_found(1)->kind == FOUND_HID, "both: %u",
          (unsigned)reading_found_count());
    fake_card.present = false;
    reading_detect(fake_now, WHERE_BACK);
    finish();
    CHECK(reading_end() == END_NOTHING, "back reader only");
    reading_detect(fake_now, WHERE_LF);
    finish();
    check_entry("HID", "118,1603");

    /* HID is for 125 kHz, FDX-B for 134.2 */
    fresh();
    tag(3, spec_hid, false);
    fake_tag.at125 = false;
    fake_tag.at134 = fake_tag.at175 = true;
    look();
    CHECK(reading_end() == END_NOTHING, "HID elsewhere: end %d", reading_end());
    fresh();
    tag(4, spec_fdxb, false);
    fake_tag.at134 = false;
    fake_tag.at125 = fake_tag.at175 = true;
    look();
    CHECK(!reading_found_count() || reading_found(0)->kind == FOUND_UNKNOWN, "FDX-B at 125 kHz");

    for (uint32_t t = 1; t < 1200; t += 11) {
        fresh();
        tag(t & 1 ? 3 : 4, t & 1 ? spec_hid : spec_fdxb, true);
        reading_read(fake_now, WHERE_LF);
        for (uint32_t i = 0; i < t && reading_active(); i++)
            step();
        reading_cancel();
        CHECK(fake_all_off(), "cancel after %u ms", t);
    }

    fresh();
    uint32_t none = look();
    CHECK(reading_end() == END_NOTHING && none <= READ_PASS_MS, "%u ms", none);
    printf("  %-44s %5u ms, READ of HID %u ms, of FDX-B %u ms\n", "a DETECT without a card", none, most_hid,
           most_fdxb);
}

/* ---- the unit ---- */

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; cmd_busy() && i < 100000; i++) {
        app_step(++fake_now, true);
        cmd_step();
    }
    return out;
}

#define HAS(line, part) CHECK(strstr(say(line), part) != NULL, "%s -> %s", line, out)
#define OK(line)        HAS(line, "ok\r\n")

static void wait(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++)
        app_step(++fake_now, true);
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
    app_init();
    cmd_init();
}

static void test_edit_and_files(void)
{
    unit();
    OK("edit new hid");
    HAS("card", "type HID\r\nbits 02004000001\r\nfacility 0\r\nnumber 0\r\n");
    OK("edit facility 118");
    OK("edit number 1603");
    HAS("card", "bits 02006EC0C86\r\nfacility 118\r\nnumber 1603\r\nchanged yes");
    HAS("edit facility 256", "error bad value");
    HAS("edit number 65536", "error bad value");
    HAS("edit hid 2006EC0C86", "error bad value");
    HAS("edit hid 002006EC0C86", "error bad value");
    HAS("edit hid 0200 6EC0C86", "error");
    HAS("edit hid 02006EC0C8G", "error bad value");
    HAS("edit country 1", "error not an FDX-B tag");
    HAS("edit id 1234567890", "error not an EM4100");
    HAS("edit uid 01020304", "error this card has none");

    OK("save");
    wait(3000);
    HAS("cards", "HID 118 1603.rfid");
    OK("edit hid 12345678abc");
    HAS("card", "bits 12345678ABC\r\nchanged yes");
    HAS("edit facility 1", "error not the 26-bit form");
    HAS("edit number 1", "error not the 26-bit form");
    OK("save");
    wait(3000);
    HAS("cards", "HID 12345678ABC.rfid");

    OK("edit new fdxb ok");
    OK("edit country 999");
    OK("edit number 123456789012");
    OK("edit animal yes");
    OK("save");
    wait(3000);
    HAS("cards", "FDXB 999 123456789012.rfid");
    HAS("cards", " FDX-B");

    OK("edit new em4100");
    OK("load HID 118 1603.rfid ok");
    wait(3000);
    HAS("card", "type HID\r\nbits 02006EC0C86");
}

static void test_commands(void)
{
    unit();
    tag(3, spec_hid, false);
    HAS("lf hid", "pb3 high\r\nbits 02006EC0C86\r\nframes ");
    CHECK(strstr(out, "bad pairs 0\r\nshort 6") && strstr(out, "long 7") && !fake_pb3_low, "%s", out);
    HAS("lf hid low", "pb3 low\r\nbits 02006EC0C86\r\n");
    CHECK(fake_pb3_low && fake_all_off(), "PB3 low");
    HAS("lf hid high", "error lf hid [low]");
    HAS("lf hid low now", "error");
    HAS("lf fdxb low", "error lf fdxb");
    HAS("lf fdxb", "number none\r\nframes 0\r\ncrc errors 0\r\nshort none\r\nlong none\r\nok");
    tag(4, spec_fdxb, false);
    HAS("lf fdxb", "country 999\r\nnumber 123456789012\r\napplication 000000\r\nframes ");
    CHECK(strstr(out, "crc errors 0\r\nshort 1") && strstr(out, "long 2"), "%s", out);
    fake_tag.present = false;
    HAS("lf hid", "bits none\r\nframes 0\r\nbad pairs 0\r\n");

    tag(3, spec_hid, true);
    OK("read");
    HAS("lf hid", "error busy");
    HAS("lf fdxb", "error busy");
    wait(4000);
    HAS("card", "state done\r\ntype HID\r\nbits 02006EC0C86\r\nfacility 118\r\nnumber 1603\r\nchanged no");
    OK("detect");
    wait(4000);
    HAS("found", "1 HID 118,1603 back");

    uint32_t w[4];
    fdxb_frame(SPEC_DATA, 0x000102, w);
    tag(4, w, true);
    OK("read");
    wait(4000);
    HAS("card", "type FDX-B\r\ncountry 999\r\nnumber 123456789012\r\nanimal yes\r\napplication 000102\r\n");
    OK("detect lf");
    wait(4000);
    HAS("found", "1 FDX-B 999 123456789012 back");
}

int lf_suite(void)
{
    test_values();
    test_hid_decoder();
    test_fdxb_decoder();
    test_cross();
    test_reading();
    test_edit_and_files();
    test_commands();
    CHECK(longest_step <= 20, "a step of %u ms", (unsigned)longest_step);
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    printf("  lf: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* SPDX-License-Identifier: MIT */
/* SID and GID: the decoder against docs/spec/lf_formats.md section 2 and signals made here, then
 * reading, files, editing, writing and acting as one on the models. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cardfile.h"
#include "cmd.h"
#include "em4100.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "fake_text.h"
#include "input.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "sim_lf.h"
#include "t5577.h"
#include "volume.h"

int lfid_suite(void);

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

static uint32_t seed = 11;

static uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

/* ---- signals ---- */

#define MOST 40000u

/* half bits of the stream, 1 = high */
static uint8_t stream[MOST];
static uint32_t halves;

static void clear(void)
{
    halves = 0;
}

static void half(uint32_t h)
{
    if (halves < MOST)
        stream[halves++] = (uint8_t)h;
}

/* passes of the content, each behind the terminator if mark */
static void content(const uint32_t *w, uint32_t n, uint32_t passes, bool mark)
{
    for (uint32_t p = 0; p < passes; p++) {
        for (uint32_t i = 0; mark && i < 8; i++)
            half(0xBBu >> (7 - i) & 1);
        for (uint32_t i = 0; i < 64 * n; i++)
            half((w[i / 64] >> (31 - i / 2 % 32) & 1) ^ (i & 1));
    }
}

typedef struct {
    uint32_t from, jitter, late, lose; /* half bits skipped, us, us, every nth edge */
    bool inverted;
} how_t;

typedef void (*feed_t)(uint16_t edge);

/* the edges of the stream: a falling edge is late by `late` */
static void play(uint32_t half_us, const how_t *h, feed_t feed)
{
    uint32_t level = 2, last = 0, n = 0, held = 0;

    for (uint32_t i = h->from; i < halves; i++) {
        uint32_t now = stream[i] ^ h->inverted;
        if (now == level)
            continue;
        uint32_t at = (i - h->from) * half_us + 50;
        if (!now)
            at += h->late;
        if (h->jitter)
            at += rnd() % (2 * h->jitter + 1) - h->jitter;
        if (level != 2) {
            uint32_t us = at - last;
            if (h->lose && ++n % h->lose == 0)
                held += us;
            else {
                feed((uint16_t)((us + held > 0x7FFF ? 0x7FFF : us + held) | (now ? LF_HIGH : 0)));
                held = 0;
            }
        }
        level = now;
        last = at;
    }
}

static lfid_t dec;
static lfid_found_t found;
static uint32_t hits, wrong;
static lfid_found_t want;

static bool same_found(const lfid_found_t *a, const lfid_found_t *b)
{
    return a->n == b->n && a->periods == b->periods && a->mark == b->mark && !memcmp(a->w, b->w, a->n * 4u);
}

static void feed_id(uint16_t e)
{
    if (lfid_edge(&dec, e, &found)) {
        hits++;
        wrong += !same_found(&found, &want);
    }
}

static void listen(void)
{
    lfid_init(&dec);
    hits = wrong = 0;
    memset(&found, 0, sizeof found);
}

/* the content turned left by `by`, n words */
static void turn(const uint32_t *w, uint32_t n, uint32_t by, uint32_t *out)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t at = (by / 32 + i) % n, s = by % 32;
        out[i] = s ? w[at] << s | w[(at + 1) % n] >> (32 - s) : w[at];
    }
}

static void smallest(const uint32_t *w, uint32_t n, uint32_t *out)
{
    uint32_t t[LFID_WORDS];

    memcpy(out, w, n * 4);
    for (uint32_t by = 1; by < 32 * n; by++) {
        turn(w, n, by, t);
        for (uint32_t i = 0; i < n; i++) {
            if (t[i] != out[i]) {
                if (t[i] < out[i])
                    memcpy(out, t, n * 4);
                break;
            }
        }
    }
}

static void expect(const uint32_t *w, uint32_t n, uint32_t periods, bool mark)
{
    memset(&want, 0, sizeof want);
    want.n = (uint8_t)n;
    want.periods = (uint8_t)periods;
    want.mark = mark;
    if (mark)
        memcpy(want.w, w, n * 4);
    else
        smallest(w, n, want.w);
}

/* the values of the spec, and what a unit read of the GID ones */
static const struct {
    bool mark;
    uint8_t periods, n;
    uint32_t w[2], read;
} spec[] = {
    {true, 32, 1, {0xC0DE1234u}, 0},
    {true, 40, 2, {0x0F1E2D3Cu, 0x4B5A6978u}, 0},
    {true, 50, 2, {0x44332211u, 0x00FFEEDDu}, 0},
    {true, 64, 2, {0x55667788u, 0x99AABBCCu}, 0},
    {false, 32, 1, {0x11223344u}, 22},
    {false, 40, 2, {0xA1B2C3D4u, 0xE5F60718u}, 45},
    {false, 50, 2, {0x11223344u, 0x55667799u}, 22},
    {false, 64, 2, {0x11223344u, 0x55667788u}, 39},
};

/* one pass of SID 32 C0DE1234 in half bits, from the first bit of the word (the spec's table) */
static const char *const spec_pass =
    "H1 L1 H1 L2 H1 L1 H1 L1 H1 L1 H1 L1 H1 L1 H2 L1 H1 L2 H2 L1 H1 L1 H1 L1 H1 L2 H1 L1 H1 L1 H1 L1 H2 L2 H1 L1 H2 L2 "
    "H1 L1 H1 L1 H2 L1 H1 L2 H2 L2 H1 L1 H2 L1 H3 L1 H2";

static uint32_t half_us_of(uint32_t periods)
{
    return 4 * periods;
}

static void test_values(void)
{
    static const how_t clean = {.late = 40};

    for (uint32_t i = 0; i < sizeof spec / sizeof spec[0]; i++) {
        const uint32_t n = spec[i].n, periods = spec[i].periods;
        for (uint32_t shift = 0; shift < 200; shift += 7) {
            clear();
            content(spec[i].w, n, 20, spec[i].mark);
            expect(spec[i].w, n, periods, spec[i].mark);
            listen();
            how_t h = clean;
            h.from = shift;
            play(half_us_of(periods), &h, feed_id);
            CHECK(hits && !wrong, "spec %u from %u: %u hits, %u wrong", i, shift, hits, wrong);
        }
        if (spec[i].read) { /* what the unit saw is a rotation of it, and reads the same */
            uint32_t t[2], a[2], b[2];
            turn(spec[i].w, n, spec[i].read, t);
            smallest(t, n, a);
            smallest(spec[i].w, n, b);
            CHECK(!memcmp(a, b, n * 4), "rotation %u", i);
        }
    }
    CHECK(spec[4].w[0] == 0x11223344u, "table");
    uint32_t t;
    turn(spec[4].w, 1, 22, &t);
    CHECK(t == 0xD104488Cu, "%08X", t);

    /* the listed pass is what is made here: terminator last */
    clear();
    content(spec[0].w, 1, 1, true);
    char made[512];
    uint32_t o = 0, run = 0;
    for (uint32_t i = 8; i <= halves + 8; i++) {
        uint32_t level = stream[i % halves];
        run++;
        if (i + 1 > halves + 7 || stream[(i + 1) % halves] != level) {
            o += (uint32_t)snprintf(made + o, sizeof made - o, "%s%c%u", o ? " " : "", level ? 'H' : 'L', run);
            run = 0;
            if (i + 1 > halves + 7)
                break;
        }
    }
    CHECK(!strcmp(made, spec_pass), "%s", made);

    /* measured on the unit from the SID 32 value, low first: a piece of the pass */
    static const float us[] = {104.5f, 143.5f, 111, 143.5f, 111.5f, 143.5f, 111.5f, 143, 112, 268.5f, 114.5f, 141, 243,
                               269.5f, 112, 143.5f, 111.5f, 143, 112, 143, 240.5f, 147, 107, 147, 108, 146.5f};
    uint32_t runs[96], levels[96], n = 0, at = 0, found_at = 0;
    for (uint32_t i = 0; i < 72; i++) {
        if (n && stream[i] == levels[n - 1]) {
            runs[n - 1]++;
        } else {
            levels[n] = stream[i];
            runs[n++] = 1;
        }
    }
    for (at = 0; at < n; at++) {
        uint32_t i = 0;
        while (i < sizeof us / sizeof us[0] && levels[(at + i) % n] == (i & 1) &&
               runs[(at + i) % n] == ((uint32_t)us[i] + 64) / 128)
            i++;
        found_at += i == sizeof us / sizeof us[0];
    }
    CHECK(found_at, "the measured edges are not in the pass");

    /* and those edges, over and over, after the pass they are a piece of, decode */
    listen();
    want = (lfid_found_t){.w = {0xC0DE1234u}, .n = 1, .periods = 32, .mark = true};
    clear();
    content(spec[0].w, 1, 4, true);
    how_t h = {.late = 40};
    play(128, &h, feed_id);
    CHECK(hits && !wrong, "SID 32 pass");
}

static void random_words(uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        w[i] = (rnd() & 0xFFFF) << 16 | (rnd() & 0xFFFF);
}

static void test_random(void)
{
    static const uint32_t periods[4] = {32, 40, 50, 64};
    uint32_t missed = 0;

    for (uint32_t i = 0; i < 600; i++) {
        uint32_t w[LFID_WORDS], n = 1 + rnd() % LFID_WORDS, p = periods[rnd() % 4];
        bool mark = i & 1;
        random_words(w, n);
        expect(w, n, p, mark);
        clear();
        content(w, n, mark ? 6 : (960 + 64 * n) / (64 * n) + 2, mark);
        /* high longer by up to 30 us, or shorter by up to 30 */
        how_t h = {.from = rnd() % (64 * n), .jitter = rnd() % 6, .late = rnd() % 31};
        h.inverted = false;
        listen();
        play(half_us_of(p), &h, feed_id);
        missed += !hits;
        CHECK(!wrong, "random %u: n %u p %u mark %d late %u", i, n, p, mark, h.late);

        /* edges lost now and then: nothing wrong may come out */
        how_t l = h;
        l.lose = 37 + rnd() % 300;
        listen();
        play(half_us_of(p), &l, feed_id);
        CHECK(!wrong, "lost %u", i);

        /* upside down: a SID has no terminator then, a GID is the complement */
        how_t v = h;
        v.inverted = true;
        v.late = 0;
        if (!mark) {
            uint32_t c[LFID_WORDS];
            for (uint32_t k = 0; k < n; k++)
                c[k] = ~w[k];
            expect(c, n, p, false);
        }
        listen();
        play(half_us_of(p), &v, feed_id);
        CHECK(mark ? !hits : !wrong, "inverted %u: %u hits %u wrong", i, hits, wrong);

        /* one bit wrong in every other pass: never two equal ones but the right */
        if (mark) {
            clear();
            for (uint32_t pass = 0; pass < 6; pass++) {
                uint32_t t[LFID_WORDS];
                memcpy(t, w, sizeof t);
                if (pass & 1)
                    t[rnd() % n] ^= 1u << (rnd() % 32);
                content(t, n, 1, true);
            }
            expect(w, n, p, true);
            listen();
            play(half_us_of(p), &h, feed_id);
            CHECK(!wrong, "a wrong bit %u", i);
        }
    }
    CHECK(!missed, "%u of 600 not decoded", missed);
}

static void test_refused(void)
{
    static const uint32_t flat[] = {0, 0xFFFFFFFFu, 0x55555555u, 0xAAAAAAAAu};
    static const uint32_t periods[4] = {32, 40, 50, 64};

    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t p = 0; p < 4; p++) {
            for (uint32_t mark = 0; mark < 2; mark++) {
                /* all equal, or alternating (equal ones of twice the time) */
                if (mark && i >= 2)
                    continue;
                uint32_t w[2] = {flat[i], flat[i]};
                clear();
                content(w, 2, 30, mark);
                how_t h = {.late = 20};
                listen();
                play(half_us_of(periods[p]), &h, feed_id);
                CHECK(!hits, "flat %08X %u %u", flat[i], periods[p], mark);
            }
        }
    }

    /* noise */
    listen();
    for (uint32_t i = 0; i < 300000; i++) {
        uint32_t us = i % 3 ? 100 + rnd() % 700 : 24 + rnd() % 2000;
        if (rnd() % 4 == 0)
            us = (1 + rnd() % 3) * 128;
        lfid_edge(&dec, (uint16_t)(us | (rnd() & 1 ? LF_HIGH : 0)), &found) ? hits++ : 0;
    }
    CHECK(!hits, "noise: %u", hits);
}

/* ---- other kinds ---- */

static lf_hid_t hid;
static em4100_t em;
static lf_fdxb_t fdx;
static uint32_t others;

static void feed_others(uint16_t e)
{
    uint8_t id[EM4100_ID];
    uint32_t periods, app;
    uint64_t data;

    others += em4100_edge(&em, e & ~LF_HIGH, id, &periods);
    others += hid_edge(&hid, e, &data);
    others += fdxb_edge(&fdx, e & ~LF_HIGH, &data, &app);
}

static void anew(void)
{
    em4100_init(&em, 125);
    hid_init(&hid);
    fdxb_init(&fdx);
    others = 0;
}

static void test_cross(void)
{
    for (uint32_t i = 0; i < 200; i++) {
        /* EM4100 at its three rates, and FDX-B as 125 kHz hears it */
        uint8_t id[EM4100_ID];
        uint32_t w[4];
        for (uint32_t k = 0; k < EM4100_ID; k++)
            id[k] = (uint8_t)rnd();
        uint64_t f = em4100_frame(id);
        w[0] = (uint32_t)(f >> 32);
        w[1] = (uint32_t)f;
        for (uint32_t p = 16; p <= 64; p *= 2) {
            clear();
            content(w, 2, 20, false);
            how_t h = {.late = 20, .from = rnd() % 128};
            listen();
            play(half_us_of(p), &h, feed_id);
            CHECK(!hits, "EM4100 %u at %u: %08X %08X %u", i, p, found.w[0], found.w[1], found.periods);
        }
        /* HID, FSK2a */
        uint32_t fsk[HID_WORDS];
        hid_frame(hid_26(rnd() & 255, rnd() & 65535), fsk);
        listen();
        uint32_t spare = 0;
        for (uint32_t b = 0; b < 96 * 8; b++) {
            uint32_t one = fsk[b % 96 / 32] >> (31 - b % 96 % 32) & 1, wave = one ? 10 : 8;
            for (spare += 50; spare >= wave; spare -= wave) {
                lfid_edge(&dec, (uint16_t)(wave * 4), &found) ? hits++ : 0;
                lfid_edge(&dec, (uint16_t)(wave * 4 | LF_HIGH), &found) ? hits++ : 0;
            }
        }
        CHECK(!hits, "HID %u", i);
        /* FDX-B: differential biphase, at 134.2 and as 125 kHz hears it */
        fdxb_frame((uint64_t)rnd() << 24 | rnd(), rnd() & 0xFFFFFF, w);
        for (uint32_t half_us = 119; half_us <= 128; half_us += 9) {
            listen();
            uint32_t level = 0;
            for (uint32_t b = 0; b < 128 * 12; b++) {
                uint32_t one = w[b % 128 / 32] >> (31 - b % 128 % 32) & 1;
                level ^= 1;
                if (!one) {
                    lfid_edge(&dec, (uint16_t)(half_us | (level ? LF_HIGH : 0)), &found) ? hits++ : 0;
                    level ^= 1;
                }
                lfid_edge(&dec, (uint16_t)((one ? 2 * half_us : half_us) | (level ? LF_HIGH : 0)), &found) ? hits++ : 0;
            }
            CHECK(!hits, "FDX-B %u at %u: %u words %08X periods %u", i, half_us, found.n, found.w[0], found.periods);
        }

        /* and the other decoders take no SID or GID for theirs */
        uint32_t c[LFID_WORDS], n = 1 + rnd() % LFID_WORDS;
        random_words(c, n);
        clear();
        content(c, n, 12, i & 1);
        anew();
        how_t h = {.late = 20};
        play(half_us_of(i & 2 ? 64 : 32), &h, feed_others);
        CHECK(!others, "%u taken by another decoder", i);
    }
}

/* ---- on the models ---- */

static void step(void)
{
    fake_now += 1;
    reading_step(fake_now);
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

/* a chip that holds this content; deaf: it goes on with it, asked or not */
static void tag(const uint32_t *w, uint32_t n, uint32_t periods, bool mark, bool deaf)
{
    fake_tag = (fake_tag_t){.present = true, .at125 = true, .t55 = true, .t55_deaf = deaf, .late_us = 8, .jitter_us = 3};
    fake_tag.periods = periods;
    fake_tag.page0[0] = lfid_config(periods, n, mark);
    memcpy(fake_tag.page0 + 1, w, n * 4);
    fake_tag.page1[1] = 0xE0158A46u;
}

static void test_reading(void)
{
    static const uint32_t periods[4] = {32, 40, 50, 64};

    for (uint32_t i = 0; i < 32; i++) {
        uint32_t w[LFID_WORDS], n = i % LFID_WORDS + 1, p = periods[i / 8];
        bool mark = i & 4 ? true : false;
        random_words(w, n);
        expect(w, n, p, mark);

        fresh();
        tag(w, n, p, mark, true);
        fake_tag.start_half = i * 13;
        reading_read(fake_now, WHERE_ALL);
        finish();
        const card_t *c = memcard();
        CHECK(reading_end() == END_CARD && c->kind == (mark ? CARD_SID : CARD_GID) && lfid_words(c) == n &&
                  c->periods == p && !memcmp(c->t55 + T55_PAGE0 + 1, want.w, n * 4),
              "%u: end %d kind %d, n %u p %u mark %d", i, reading_end(), c->kind, n, p, mark);

        reading_detect(fake_now, WHERE_LF);
        finish();
        char type[24], id[2 * ISO_UID_MAX + 1], hex[9];
        CHECK(reading_end() == END_FOUND && reading_found_count() == 1, "%u listed %u", i,
              (unsigned)reading_found_count());
        if (reading_found_count()) {
            reading_describe(reading_found(0), type, sizeof type, id);
            snprintf(hex, sizeof hex, "%08X", want.w[0]);
            CHECK(!strcmp(type, mark ? "SID" : "GID") && !strncmp(id, hex, 8), "%s %s, %s", type, id, hex);
            CHECK(reading_read_found(fake_now, 0), "chosen");
            finish();
            CHECK(card_is_id(memcard()) && !memcmp(memcard()->t55 + T55_PAGE0 + 1, want.w, n * 4),
                  "%u: chosen", i);
        }

        /* one that answers stays a T5577 */
        fresh();
        tag(w, n, p, mark, false);
        reading_read(fake_now, WHERE_ALL);
        finish();
        CHECK(memcard()->kind == CARD_T5577, "%u: answering, kind %d", i, memcard()->kind);
        card_t copy = *memcard();
        CHECK(lfid_from_t55(&copy) && copy.kind == (mark ? CARD_SID : CARD_GID) &&
                  !memcmp(copy.t55 + T55_PAGE0 + 1, w, n * 4) && copy.periods == p,
              "%u: from the T5577", i);
    }
    /* a number wins */
    fresh();
    fake_tag = (fake_tag_t){.present = true, .at125 = true, .periods = 64, .late_us = 8};
    memcpy(fake_tag.id, "\x12\x34\x56\x78\x90", 5);
    reading_read(fake_now, WHERE_LF);
    finish();
    CHECK(memcard()->kind == CARD_EM4100, "EM4100 stays");
}

/* ---- files ---- */

static const char *file_of(const card_t *c)
{
    static char text[512];
    char line[CARDFILE_LINE];

    text[0] = 0;
    for (uint32_t i = 0, n; (n = cardfile_line(c, i, line)) != 0; i++)
        strncat(text, line, n);
    return text;
}

static const char *parse(card_t *to, const char *text, uint32_t n)
{
    cardfile_t p;

    cardfile_begin(&p, to, FILE_T55);
    cardfile_feed(&p, (const uint8_t *)text, n);
    return cardfile_end(&p);
}

static void test_files(void)
{
    static card_t c, back;
    static const uint32_t periods[4] = {32, 40, 50, 64};

    for (uint32_t i = 0; i < 56; i++) {
        uint32_t w[LFID_WORDS], n = i % 7 + 1;
        random_words(w, n);
        lfid_new(&c, i & 8 ? CARD_SID : CARD_GID);
        uint8_t data[LFID_BYTES];
        for (uint32_t k = 0; k < 4 * n; k++)
            data[k] = (uint8_t)(w[k / 4] >> (24 - 8 * (k % 4)));
        CHECK(!lfid_set_data(&c, data, 4 * n) && !lfid_set_periods(&c, periods[i % 4]), "set %u", i);
        CHECK(!strcmp(TX(cardfile_ext(&c)), ".t55"), "ext");
        const char *text = file_of(&c);
        const char *why = parse(&back, text, (uint32_t)strlen(text));
        CHECK(!why && back.kind == c.kind && back.periods == c.periods && back.t55_known == c.t55_known &&
                  !memcmp(back.t55 + T55_PAGE0, c.t55 + T55_PAGE0, (n + 1) * 4),
              "round trip %u: %s", i, why ? why : text);
        for (uint32_t cut = 0; cut + 1 < strlen(text); cut++) { /* never a half card */
            why = parse(&back, text, cut);
            CHECK(why || (back.kind == c.kind && !memcmp(back.t55 + T55_PAGE0, c.t55 + T55_PAGE0, (n + 1) * 4)),
                  "cut %u", cut);
        }
        CHECK(cardfile_peek((const uint8_t *)text, (uint32_t)strlen(text), FILE_T55) ==
                  (c.kind == CARD_SID ? CARDFILE_SID : CARDFILE_GID), "peek");
    }
    c.kind = CARD_SID;
    lfid_new(&c, CARD_SID);
    CHECK(!strcmp(file_of(&c), "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBytes: 4\nData: 01 23 45 67\n"), "%s", file_of(&c));
    static const char *const bad[] = {
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBytes: 4\nData: 00 00 00 00\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 16\nBytes: 4\nData: 01 23 45 67\n",
        "Filetype: OpenKey SID\nVersion: 1\nBytes: 4\nData: 01 23 45 67\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBytes: 4\nData: 01 23 45\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\n",
        "Filetype: OpenKey SID\nVersion: 2\nPeriods: 64\nBytes: 4\nData: 01 23 45 67\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBytes: 4\nData: 01 23 45 67\nData: 01 23 45 67\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBytes: 8\nData: 01 23 45 67\n",
        "Filetype: OpenKey SID\nVersion: 1\nPeriods: 64\nBlock 0: 00 00 00 00\n",
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        CHECK(parse(&back, bad[i], (uint32_t)strlen(bad[i])) && back.kind == CARD_NONE, "bad %u", i);
    CHECK(!strcmp(TX(cardfile_kind_name(CARDFILE_SID)), "SID") && !strcmp(TX(cardfile_kind_name(CARDFILE_GID)), "GID"), "names");
}

/* ---- the unit: commands, writing, simulating ---- */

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

/* what was sent, read back by the decoder: distances in ticks, the first level high */
static void heard_wave(const sim_wave_t *w, uint32_t passes)
{
    uint32_t level = 1;

    for (uint32_t p = 0; p < passes; p++) {
        for (uint32_t i = 0; i < w->n; i++) {
            uint32_t us = sim_distance(w, i) / SIM_TICKS_US;
            level ^= 1;
            feed_id((uint16_t)(us | (level ? LF_HIGH : 0)));
        }
    }
}

static void test_commands(void)
{
    unit();
    OK("edit new sid");
    HAS("card", "type SID\r\nperiods 64\r\ndata 01234567\r\nchanged yes");
    OK("edit periods 32");
    OK("edit data C0DE1234");
    HAS("card", "type SID\r\nperiods 32\r\ndata C0DE1234\r\n");
    OK("edit length 8");
    HAS("card", "data C0DE123400000000\r\n");
    HAS("edit length 3", "error 4 to 28");
    HAS("edit data 0000000000000000", "error all bits equal");
    HAS("edit data 012345", "error");
    HAS("edit periods 16", "error 32, 40, 50 or 64");
    HAS("card", "data C0DE123400000000\r\n");
    OK("save");
    wait(3000);
    HAS("cards", "SID C0DE1234.t55 SID");
    OK("edit new gid");
    HAS("card", "type GID\r\n");
    OK("save");
    wait(3000);
    HAS("cards", "GID 01234567.t55 GID");
    OK("load SID C0DE1234.t55 ok");
    wait(3000);
    HAS("card", "type SID\r\nperiods 32\r\ndata C0DE123400000000\r\n");
    OK("edit data C0DE1234");

    HAS("edit as id", "error no SID or GID content");

    /* simulate: the spec's pass */
    OK("simulate start");
    CHECK(fake_sim.on && fake_sim.khz == 125 && !fake_sim.high, "simulate");
    HAS("simulate", "card sid C0DE1234\r\ncarrier 125\r\n");
    want = (lfid_found_t){.w = {0xC0DE1234u}, .n = 1, .periods = 32, .mark = true};
    listen();
    heard_wave(&fake_sim.wave, 8);
    CHECK(hits && !wrong, "sent SID: %u %u", hits, wrong);
    uint32_t ticks = 0;
    for (uint32_t i = 0; i < fake_sim.wave.n; i++)
        ticks += sim_distance(&fake_sim.wave, i);
    CHECK(ticks == 72 * 128 * SIM_TICKS_US, "one pass is 72 half bits: %u", ticks);
    OK("simulate stop");
    HAS("simulate start 250", "error SID and GID are 125 kHz only");
    OK("simulate stop");

    static sim_wave_t wave;
    static const uint32_t periods[4] = {32, 40, 50, 64};
    for (uint32_t i = 0; i < 400; i++) {
        uint32_t w[LFID_WORDS], n = i % 7 + 1, p = periods[i / 7 % 4];
        bool mark = i & 1;
        random_words(w, n);
        CHECK(sim_id(&wave, w, n, p, mark, 125), "wave %u", i);
        expect(w, n, p, mark);
        listen();
        heard_wave(&wave, (960 / (64 * n)) + 5);
        CHECK(hits && !wrong, "sent %u: n %u p %u mark %d: %u %u", i, n, p, mark, hits, wrong);
    }
    CHECK(!sim_id(&wave, (const uint32_t[]){1}, 1, 32, false, 500), "too fast");

    /* write it onto a T5577 */
    static const uint32_t passwords[2] = {0, 0x51243648u};
    for (uint32_t pw = 0; pw < 2; pw++) {
        for (uint32_t kind = 0; kind < 2; kind++) {
            for (uint32_t i = 0; i < 4; i++) {
                uint32_t n = i == 3 ? 7 : i + 1, p = periods[i];
                unit();
                char line[128], data[2 * LFID_BYTES + 1];
                uint32_t w[LFID_WORDS];
                random_words(w, n);
                for (uint32_t k = 0; k < n; k++)
                    snprintf(data + 8 * k, 9, "%08X", w[k]);
                OK(kind ? "edit new sid ok" : "edit new gid ok");
                snprintf(line, sizeof line, "edit data %s", data);
                OK(line);
                snprintf(line, sizeof line, "edit periods %u", p);
                OK(line);
                fake_tag = (fake_tag_t){.present = true, .at125 = true, .periods = 32, .t55 = true, .late_us = 22,
                                        .page0 = {0x000880E8u}, .last_block = 7};
                fake_tag.page1[1] = 0xE0158A46u;
                if (passwords[pw]) { /* with a number: a blank one with a password cannot be told */
                    uint64_t f = em4100_frame((const uint8_t *)"\x0F\x03\x68\x56\x8B");
                    fake_tag.periods = 64;
                    fake_tag.page0[0] = 0x00148040u | 0x10u;
                    fake_tag.page0[1] = (uint32_t)(f >> 32);
                    fake_tag.page0[2] = (uint32_t)f;
                    fake_tag.page0[7] = fake_tag.password = passwords[pw];
                }
                fake_may_write = true;
                OK("write look");
                wait(3000);
                HAS("write", "start possible");
                CHECK(strstr(out, "New T5577 content"), "%s", out);
                OK("write go lf");
                wait(8000);
                HAS("write", "result complete");
                uint32_t block0 = lfid_config(p, n, kind);
                CHECK(fake_tag.page0[0] == block0 && !memcmp(fake_tag.page0 + 1, w, n * 4), "%u/%u/%u: %08X %08X", pw, kind,
                      i, fake_tag.page0[0], fake_tag.page0[1]);
                CHECK(!fake_violations, "violations");
                /* the settings of the spec */
                CHECK((block0 >> 16 & 0xFF) == (p == 32 ? 8u : p == 40 ? 0x0Cu : p == 50 ? 0x10u : 0x14u) &&
                          (block0 & 0xFF00u) == 0x8000u && (block0 & 0xFF) == n * 32 + (kind ? 8u : 0),
                      "block 0 %08X", block0);
            }
        }
    }

    /* a T5577 read, then as SID */
    unit();
    uint32_t w[2] = {0x0F1E2D3Cu, 0x4B5A6978u};
    tag(w, 2, 40, true, false);
    OK("read");
    wait(4000);
    HAS("card", "type T5577");
    OK("edit as id");
    HAS("card", "type SID\r\nperiods 40\r\ndata 0F1E2D3C4B5A6978\r\nchanged yes");
}

int lfid_suite(void)
{
    test_values();
    test_random();
    test_refused();
    test_cross();
    test_reading();
    test_files();
    test_commands();
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    printf("  lfid: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

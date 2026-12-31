/* SPDX-License-Identifier: MIT */
/* The K8678: frames against the values of docs/spec/k8678.md section 12, the decoders, and
 * "lf hts" on the model of hts_tag.h. */
#include "hts_test.h"

int hts_suite(void);

long checks, failures;
uint32_t longest_step;

static uint32_t seed = 11;

uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8 ^ seed << 13;
}

/* ---- the values of the data sheet and section 12 ---- */

/* n bits as sent, the last byte filled up with zeros */
static bool is_bytes(const lf_frame_t *f, uint32_t n, const uint8_t *want)
{
    if (f->n != n)
        return false;
    for (uint32_t i = 0; i < (n + 7) / 8 * 8; i++) {
        uint32_t bit = i < n ? f->bits[i / 8] >> (i % 8) & 1u : 0;
        if (bit != (want[i / 8] >> (7 - i % 8) & 1u))
            return false;
    }
    return true;
}

static uint8_t crc_of(uint64_t v, uint32_t n)
{
    return hts_crc(HTS_CRC_START, v, n);
}

static uint32_t length_us(const lf_frame_t *f)
{
    lf_timing_t t;
    uint32_t us = 0;

    hts_timing(HTS_BREAK, &t);
    for (uint32_t i = 0; i < lf_segments(f); i++)
        us += lf_segment_us(f, &t, i);
    return us + 36 * 8; /* the end of 44 periods, the break counted */
}

static void test_values(void)
{
    lf_frame_t f;

    hts_uid_frame(&f);
    CHECK(is_bytes(&f, 5, (const uint8_t[]){0xC8}) && length_us(&f) == 1344, "uid request");
    hts_select_frame(0x2C680DB4u, &f);
    CHECK(is_bytes(&f, 45, (const uint8_t[]){0x01, 0x63, 0x40, 0x6D, 0xA4, 0xF0}), "select, the data sheet's");
    CHECK(crc_of(0x2C680DB4u, 37) == 0x9E, "crc %02X", crc_of(0x2C680DB4u, 37));
    hts_select_frame(0x11223344u, &f);
    CHECK(is_bytes(&f, 45, (const uint8_t[]){0x00, 0x89, 0x11, 0x9A, 0x24, 0x00}) && length_us(&f) == 8256, "select");
    hts_login_frame(&f);
    CHECK(is_bytes(&f, 20, (const uint8_t[]){0x84, 0x09, 0x50}) && length_us(&f) == 3936, "login");

    CHECK(hts_password_frame(0xBBDD3399u, &f) && is_bytes(&f, 40, (const uint8_t[]){0xBB, 0xDD, 0x33, 0x99, 0xEC}) &&
              length_us(&f) == 8352,
          "password");
    CHECK(hts_password_frame(0xAAAAAAAAu, &f) && is_bytes(&f, 40, (const uint8_t[]){0xAA, 0xAA, 0xAA, 0xAA, 0x90}),
          "the other password");
    CHECK(crc_of(0x11223344u, 32) == 0x5F, "crc of 11223344");
    CHECK(!hts_password_frame(0x11223344u, &f) && !hts_password_frame(0, &f) && !hts_password_frame(0xBBDD3398u, &f),
          "an unknown password");

    static const struct {
        uint32_t page;
        uint8_t bytes[3];
    } reads[] = {{1, {0xC0, 0x1B, 0x60}}, {4, {0xC0, 0x4D, 0xF0}}, {5, {0xC0, 0x5C, 0x20}}, {43, {0xC2, 0xBE, 0x30}}};
    for (uint32_t i = 0; i < 4; i++)
        CHECK(hts_read_frame(reads[i].page, &f) && is_bytes(&f, 20, reads[i].bytes), "read page %u", reads[i].page);
    CHECK(!hts_read_frame(64, &f) && !hts_read_frame(~0u, &f), "no such page");

    /* writes and data: no frame can be made of them, the CRC is the same */
    CHECK(crc_of(0x804, 12) == 0xF2 && crc_of(0x805, 12) == 0xEF && crc_of(0x801, 12) == 0x9B, "write commands");
    CHECK(crc_of(0xDAA40000u, 32) == 0x6F, "data");
    CHECK(crc_of(0xFF83C033u, 32) == 0x02 && crc_of(0x22A646E4u, 32) == 0xA7 && crc_of(0xFF8CA64Au, 32) == 0x02 &&
              crc_of(0x98F8C802u, 32) == 0xED,
          "EM4100 pages");
    CHECK(crc_of(0xDAA400FFu, 32) == 0xAB && crc_of(0x680439E0u, 32) == 0x87, "answers");

    /* breaks of 6 to 10 periods: a whole 0 stays 20, a whole 1 28 */
    for (uint32_t b = HTS_BREAK_LEAST; b <= HTS_BREAK_MOST; b++) {
        lf_timing_t t;
        hts_timing(b, &t);
        CHECK(t.lead == b * 8 && t.gap == b * 8 && t.zero + t.gap == 160 && t.one + t.gap == 224, "break %u", b);
    }
}

/* ---- the decoders ---- */

uint16_t e[1024];

/* an answer of the model; bits behind its start mark */
uint32_t answer(hts_tag_t *t, bool ac, uint64_t v, uint32_t bits)
{
    hts_wave_t w = {.n = 0};

    if (ac)
        hts_tag_bits(&w, 7, 3, true);
    else
        hts_tag_bits(&w, 0x3F, 6, false);
    hts_tag_bits(&w, v, bits, ac);
    return hts_tag_edges(t, &w, e, 1024);
}

static void test_decoders(void)
{
    hts_tag_t t = {.late_us = 22};
    uint32_t uid, taken = 0;
    uint64_t v;

    for (uint32_t k = 0; k < 4000; k++) {
        t.late_us = rnd() % 30;
        t.jitter_us = k % 2 ? 12 : 0;
        t.delay_us = 1597 + rnd() % 51; /* 1622 +-25, under the jitter */
        uint32_t want = k < 3 ? (uint32_t[]){0, ~0u, 1}[k] : rnd();
        uint32_t n = answer(&t, true, want, 32);
        CHECK(hts_decode_ac(e, n, &uid) && uid == want, "AC %08X: %08X", want, uid);
        uint32_t bits = k % 3 ? 40 : 2;
        uint64_t data = ((uint64_t)rnd() << 32 | want) & ((1ull << bits) - 1);
        n = answer(&t, false, data, bits);
        CHECK(hts_decode_manchester(e, n, HTS_ANSWER_AT, bits, &v) && v == data, "Manchester %u bits %08X", bits, (uint32_t)data);
        /* the one coding is not the other */
        CHECK(!hts_decode_ac(e, n, &uid), "Manchester as AC %08X", (uint32_t)data);
        n = answer(&t, true, want, 32);
        CHECK(!hts_decode_manchester(e, n, HTS_ANSWER_AT, 40, &v), "AC as Manchester %08X", want);
    }

    t = (hts_tag_t){.late_us = 22};
    for (uint32_t k = 0; k < 200; k++) {
        uint32_t want = rnd(), n;
        /* too long, too short */
        n = answer(&t, true, (uint64_t)want << 1 | 1, 33);
        CHECK(!hts_decode_ac(e, n, &uid), "33 bits as 32");
        n = answer(&t, true, want >> 2, 30);
        CHECK(!hts_decode_ac(e, n, &uid), "30 bits as 32");
        n = answer(&t, false, want, 32);
        CHECK(!hts_decode_manchester(e, n, HTS_ANSWER_AT, 2, &v), "32 bits as 2");
        /* a lost marker */
        n = answer(&t, false, want, 32);
        e[rnd() % n] = 0;
        CHECK(!hts_decode_manchester(e, n, HTS_ANSWER_AT, 32, &v) || v == want, "lost edges");
        /* edges before the answer can be, as ringing after a break */
        n = answer(&t, true, want, 32);
        memmove(e + 2, e, n * sizeof e[0]);
        e[0] = 40 | LF_HIGH;
        e[1] = 30;
        e[2] = (uint16_t)(e[2] - 70);
        CHECK(hts_decode_ac(e, n + 2, &uid) && uid == want, "early edges");
    }
    CHECK(!hts_decode_ac(e, 0, &uid) && !hts_decode_manchester(e, 0, HTS_ANSWER_AT, 40, &v), "nothing");

    /* noise is not an answer */
    for (uint32_t k = 0; k < 100000; k++) {
        uint32_t n = 4 + rnd() % 90;
        for (uint32_t i = 0; i < n; i++)
            e[i] = (uint16_t)((k % 2 ? 128 * (1 + rnd() % 4) : 40 + rnd() % 700) | (i & 1 ? 0 : LF_HIGH));
        e[0] = 1700 | LF_HIGH;
        taken += hts_decode_ac(e, n, &uid);
        taken += hts_decode_manchester(e, n, HTS_ANSWER_AT, 40, &v);
    }
    CHECK(!taken, "noise taken %u times", taken);
}

/* edges as times after the frame, then as distances again; skip: rises left out */
uint32_t times(const uint16_t *from, uint32_t n, uint32_t *at, bool *high)
{
    uint32_t t = 0;

    for (uint32_t i = 0; i < n; i++) {
        t += from[i] & ~LF_HIGH;
        at[i] = t;
        high[i] = from[i] & LF_HIGH;
    }
    return n;
}

uint32_t put_edge(uint16_t *to, uint32_t n, uint32_t *last, uint32_t at, bool high)
{
    to[n] = (uint16_t)((at - *last) | (high ? LF_HIGH : 0));
    *last = at;
    return n + 1;
}

/* what a receiver that stays high leaves of an answer: a rise at 98 us, high until just before
 * the given rise, then the answer from there */
uint32_t swallowed(const uint16_t *from, uint32_t n, uint32_t until, uint16_t *to)
{
    uint32_t at[256], last = 0, m = 0;
    bool high[256];

    times(from, n, at, high);
    m = put_edge(to, m, &last, 98, true);
    m = put_edge(to, m, &last, until - 6, false);
    for (uint32_t i = 0; i < n; i++)
        if (at[i] + 20 >= until)
            m = put_edge(to, m, &last, at[i], high[i]);
    return m;
}

static bool word_of(const uint16_t *edges, uint32_t n, uint32_t *w, bool *right)
{
    uint64_t v;

    if (!hts_decode_manchester(edges, n, HTS_ANSWER_AT, 40, &v))
        return false;
    *w = (uint32_t)(v >> 8);
    *right = crc_of(*w, 32) == (uint8_t)v;
    return true;
}

uint32_t page_answer(hts_tag_t *t, uint32_t w)
{
    hts_wave_t wave = {.n = 0};

    hts_tag_word(t, &wave, w);
    return hts_tag_edges(t, &wave, e, 1024);
}

/* the answer to SELECT of a K8678 as measured: the first edge and 24 distances */
static void test_measured(void)
{
    static const struct {
        char level;
        uint16_t us;
    } seen[24] = {{'H', 2287}, {'L', 6},   {'H', 214}, {'L', 44},  {'H', 200}, {'L', 57}, {'H', 193}, {'L', 63},
                  {'H', 189},  {'L', 68},  {'H', 185}, {'L', 200}, {'H', 308}, {'L', 81}, {'H', 171}, {'L', 213},
                  {'H', 298},  {'L', 215}, {'H', 293}, {'L', 219}, {'H', 290}, {'L', 223}, {'H', 160}, {'L', 97}};
    static uint16_t heard[256];
    static uint32_t at[256];
    static bool high[256];
    hts_tag_t t = {.late_us = 22};
    uint32_t n = 0, last = 0, now = 98, w = 0;
    bool right = false;

    n = put_edge(heard, n, &last, now, true);
    for (uint32_t i = 0; i < 24; i++) {
        now += seen[i].us;
        /* the level held, then the edge that ends it */
        n = put_edge(heard, n, &last, now, seen[i].level == 'L');
    }
    CHECK(now == 6372, "the trace ends at %u", now);
    uint32_t m = times(e, page_answer(&t, 0xDAA40000u), at, high); /* the rest, as the model sends it */
    for (uint32_t i = 0; i < m; i++)
        if (at[i] > now + 40)
            n = put_edge(heard, n, &last, at[i], high[i]);
    CHECK(word_of(heard, n, &w, &right) && w == 0xDAA40000u && right, "measured: %08X, crc %d", w, right);
}

static void test_swallowed(void)
{
    static const uint32_t words[] = {0xDAA40000u, 0xCA240000u, 0xFF800000u, 0x0051F596u, 0x680439E0u};
    static uint16_t cut[256];
    hts_tag_t t = {.late_us = 22};
    uint32_t w = 0, n, m;
    bool right = false;
    uint64_t v;

    for (uint32_t i = 0; i < 2000; i++) {
        uint32_t want = i < 5 ? words[i] : rnd();
        t.delay_us = 1622;
        t.jitter_us = 0;
        n = page_answer(&t, want);
        for (uint32_t lost = 1; lost <= 5; lost++) {
            m = swallowed(e, n, 1622 + lost * 256, cut);
            bool got = word_of(cut, m, &w, &right);
            CHECK(lost <= 4 ? got && w == want && right : !got, "%u ones lost of %08X: %d %08X", lost, want, got, w);
        }
        /* the whole answer earlier or later, and jitter */
        for (uint32_t k = 0; k < 2; k++) {
            t.delay_us = k ? 1652 : 1592;
            n = page_answer(&t, want);
            CHECK(word_of(e, n, &w, &right) && w == want && right, "shifted to %u: %08X", t.delay_us, want);
            m = swallowed(e, n, t.delay_us + 3 * 256, cut);
            CHECK(word_of(cut, m, &w, &right) && w == want && right, "shifted and cut: %08X", want);
        }
        t.delay_us = 1622;
        t.jitter_us = 12;
        n = page_answer(&t, want);
        CHECK(word_of(e, n, &w, &right) && w == want && right, "jitter: %08X", want);
    }

    t.jitter_us = 0;
    for (uint32_t i = 0; i < 5; i++) { /* a whole bit late: never another word that looks right */
        t.delay_us = 1622 + 256;
        n = page_answer(&t, words[i]);
        CHECK(!word_of(e, n, &w, &right) || !right || w == words[i], "a bit late: %08X as %08X", words[i], w);
    }

    /* "01" of a login */
    hts_wave_t wave = {.n = 0};
    hts_tag_bits(&wave, 0x3F, 6, false);
    hts_tag_bits(&wave, 1, 2, false);
    t.delay_us = 1622;
    n = hts_tag_edges(&t, &wave, e, 1024);
    for (uint32_t lost = 0; lost <= 5; lost++) {
        m = swallowed(e, n, 1622 + lost * 256, cut);
        bool got = hts_decode_manchester(cut, m, HTS_ANSWER_AT, 2, &v) && v == 1;
        CHECK(got == (lost <= 4), "01 with %u ones lost: %d", lost, got);
    }
    t.delay_us = 1622 + 256;
    n = hts_tag_edges(&t, &wave, e, 1024);
    CHECK(!hts_decode_manchester(e, n, HTS_ANSWER_AT, 2, &v) || v != 1, "01 a bit late");

    /* rises before the answer that are no start of a one do no harm; a hole does */
    t.delay_us = 1622;
    n = page_answer(&t, 0xDAA40000u);
    static uint32_t at[256];
    static bool high[256];
    times(e, n, at, high);
    for (uint32_t noise = 1100; noise < 2300; noise += 7) {
        uint32_t last = 0;
        bool fits = false;
        for (uint32_t k = 0; k <= 4; k++)
            fits |= noise + 40 >= 1622 + k * 256 && noise <= 1622 + k * 256 + 40;
        if (fits || noise + 100 > 1622 + 3 * 256)
            continue;
        m = put_edge(cut, 0, &last, noise, true);
        m = put_edge(cut, m, &last, noise + 30, false);
        for (uint32_t i = 0; i < n; i++)
            if (at[i] >= 1622 + 3 * 256 - 20)
                m = put_edge(cut, m, &last, at[i], high[i]);
        CHECK(word_of(cut, m, &w, &right) && w == 0xDAA40000u && right, "noise at %u", noise);
    }
    uint32_t last = 0;
    m = 0;
    for (uint32_t i = 0; i < n; i++)
        if (at[i] < 1622 + 2 * 256 - 20 || at[i] > 1622 + 2 * 256 + 100) /* the third one's rise and fall */
            m = put_edge(cut, m, &last, at[i], high[i]);
    CHECK(!word_of(cut, m, &w, &right), "a hole in the mark");
}

/* ---- the command ---- */

void unit(void)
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

/* the line, and the steps until its answer is complete; how long that took */
uint32_t say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    for (const char *p = line; *p; p++)
        cmd_byte((uint8_t)*p);
    cmd_byte('\n');
    uint32_t from = fake_now;
    for (uint32_t i = 0; i < 8000 && cmd_busy(); i++) {
        uint64_t before = ++fake_now;
        app_step(fake_now, true);
        cmd_step();
        if (fake_now - before > longest_step)
            longest_step = (uint32_t)(fake_now - before);
    }
    CHECK(!cmd_busy() && fake_all_off() && !fake_violations, "%s: %u violations, busy %d off %d\n%s", line, (unsigned)fake_violations, cmd_busy(), fake_all_off(), out);
    CHECK(!fake_hts.wrong, "%s: %u frames that must not be", line, (unsigned)fake_hts.wrong);
    return fake_now - from;
}

static void tag(bool aut)
{
    unit();
    hts_tag_new(&fake_hts);
    if (!aut)
        fake_hts.page[1] = 0xCA240000u;
}

static void test_commands(void)
{
    tag(true);
    uint32_t took = say("lf hts");
    HAS("pb3 low, pb4 low, break 8, wait 400, repeat 5, cold\r\nuid request 1: first edge 1622 us, ");
    HAS("uid A65301C2\r\nselect: first edge 1622 us");
    HAS("config DAA40000, crc right\r\nok");
    HAS(" H278 L106 ");
    NOT("login");
    CHECK(fake_hts.frames == 2 && fake_pb3_low && took < 1000, "%u frames, %u ms", fake_hts.frames, took);

    say("lf hts page 4");
    HAS("config DAA40000, crc right\r\nneeds login\r\nok");
    CHECK(fake_hts.frames == 4 && !fake_hts.logged, "no login: %u", fake_hts.frames);

    fake_hts.frames = 0;
    say("lf hts login page 4");
    HAS("login: first edge ");
    HAS("password: first edge ");
    HAS("page 4: first edge ");
    HAS("data FF800000, crc right\r\nok");
    CHECK(fake_hts.frames == 5 && fake_hts.logged, "%u frames", fake_hts.frames);
    say("lf hts login page 43 high break 6");
    HAS("pb3 high, pb4 low, break 6, wait 400, repeat 5, cold\r\n");
    HAS("data 680439E0, crc right\r\nok");
    CHECK(!fake_pb3_low, "PB3 high");
    for (uint32_t b = 6; b <= 10; b++) {
        char line[32];
        snprintf(line, sizeof line, "lf hts login page 5 break %u", b);
        say(line);
        HAS("data 0051F596, crc right");
    }

    tag(false); /* no login is needed, and none is sent */
    say("lf hts page 1");
    HAS("page 1: first edge ");
    HAS("data CA240000, crc right\r\nok");
    CHECK(fake_hts.frames == 3, "%u frames", fake_hts.frames);
    fake_hts.frames = 0;
    say("lf hts login page 4");
    HAS("data FF800000, crc right\r\nok");
    NOT("password");
    CHECK(fake_hts.frames == 3, "with login: %u frames", fake_hts.frames);

    tag(true);
    fake_hts.page[2] = 0x12345678u;
    say("lf hts login page 4");
    HAS("password: no answer, wrong password?\r\nok");
    NOT("page 4");
    CHECK(fake_hts.frames == 4, "once: %u frames", fake_hts.frames);

    tag(true);
    fake_hts.bad_crc = true;
    say("lf hts login page 4");
    HAS("config DAA40000, crc wrong\r\nok");
    CHECK(fake_hts.frames == 2, "no login after a wrong CRC: %u", fake_hts.frames);
    tag(false);
    say("lf hts");
    HAS("config CA240000, crc right");

    tag(true);
    fake_hts.inverted = true; /* the distances are shown all the same */
    say("lf hts");
    HAS("uid request 5: first edge ");
    HAS("no answer: not decoded\r\nok");
    NOT("select");

    unit(); /* no tag */
    took = say("lf hts login page 4");
    HAS("repeat 5, cold\r\nuid request 1: no answer\r\nuid request 2: no answer\r\nuid request 3: no answer\r\n"
        "uid request 4: no answer\r\nuid request 5: no answer\r\nok");
    CHECK(took < 500, "%u ms", took);
    say("lf hts repeat 1");
    HAS("repeat 1, cold\r\nuid request: no answer\r\nok");

    for (uint32_t i = 0; i < 2; i++) { /* a T5577 there */
        unit();
        fake_tag = (fake_tag_t){.present = true, .periods = i ? 64 : 32, .at125 = true, .t55 = true};
        fake_tag.page0[0] = i ? 0x00148040u : 0x000880E0u;
        fake_tag.page0[1] = i ? 0x12345678u : 0;
        fake_tag.page0[2] = i ? 0x9ABCDEF0u : 0;
        took = say("lf hts login page 4");
        HAS("no answer");
        NOT("select");
        CHECK(took < 1000 && !fake_lf_writes, "T5577: %u ms", took);
    }

    tag(true);
    /* the options, in any order */
    tag(true);
    say("lf hts load warm wait 280");
    HAS("pb3 low, pb4 high, break 8, wait 280, repeat 5, warm\r\n");
    HAS("config DAA40000, crc right");
    CHECK(fake_pb4_high && fake_pb3_low && fake_all_off(), "load");
    took = say("lf hts wait 520 break 10 high warm page 4 load login");
    HAS("pb3 high, pb4 high, break 10, wait 520, repeat 5, warm\r\n");
    HAS("data FF800000, crc right\r\nok");
    CHECK(took >= 105 && took < 500, "%u ms", took);
    say("lf hts");
    HAS("pb3 low, pb4 low, break 8, wait 400, repeat 5, cold\r\n");
    CHECK(!fake_pb4_high, "no load");

    fake_hts.frames = 0;
    say("lf hts none");
    HAS("pb3 low, pb4 low, cold, none\r\ncarrier: no edge\r\nok");
    say("lf hts warm none load high");
    HAS("pb3 high, pb4 high, warm, none\r\ncarrier: no edge\r\nok");
    CHECK(!fake_hts.frames, "a frame with none");
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .t55 = true};
    fake_tag.page0[0] = 0x00148040u;
    fake_tag.page0[1] = 0x12345678u;
    say("lf hts none");
    HAS("carrier: first edge ");
    HAS(" H");
    NOT("no answer");

    tag(true);
    static const char *const bad[] = {"lf hts page", "lf hts page 64", "lf hts page x", "lf hts login",
                                      "lf hts wait 279", "lf hts wait 521", "lf hts wait", "lf hts load load",
                                      "lf hts warm cold", "lf hts none page 1", "lf hts none wait 400",
                                      "lf hts none break 8", "lf hts login page 1 none", "lf hts page 1 page 2",
                                      "lf hts page 5-4", "lf hts page 4-64", "lf hts page -4", "lf hts page 4-", "lf hts page 1-2-3",
                                      "lf hts none page 1-2", "lf hts repeat 0", "lf hts repeat 9", "lf hts repeat", "lf hts none repeat 2",
                                      "lf hts login page", "lf hts break 5", "lf hts break 11", "lf hts break",
                                      "lf hts high low",
                                      "lf hts write page 4", "lf hts login page 4 high break 8 x",
                                      "lf hts login page 4 password 12345678",
                                      "lf hts khz", "lf hts khz 134", "lf hts khz 200", "lf hts khz 500 khz 250"};
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        say(bad[i]);
        HAS("error lf hts [[login] page <n>|<a>-<b>] [high] [load] [warm] [wait <n>] [break <n>] [repeat <n>] [khz <n>] [none]");
    }
    CHECK(!fake_hts_sessions, "nothing was sent");
    say("lf hts high page 1");
    HAS("needs login");
    say("lf hts page 1 login");
    HAS("data DAA40000, crc right");
    say("lf htsx");
    HAS("error lf read");
    say("help");
    HAS("hts ...");

    /* while something else runs, and one that never ends */
    say("read lf");
    say("lf hts");
    HAS("error busy");
    for (uint32_t i = 0; i < 5000; i++)
        app_step(++fake_now, true), cmd_step();
    fake_hts_stuck = true;
    took = say("lf hts");
    HAS("error stopped");
    CHECK(took < 1000, "%u ms", took);
}

/* a receiver that needs a while after the carrier comes on */
static void test_repeat(void)
{
    tag(true);
    fake_hts.deaf_us = 15000;
    say("lf hts login page 4");
    HAS("uid request 1: first edge ");
    HAS(" edges, not decoded\r\nuid request 2: first edge 1622 us, ");
    NOT("uid request 3");
    HAS("uid A65301C2\r\nselect: ");
    HAS("data FF800000, crc right\r\nok");
    CHECK(fake_hts.frames == 6 && fake_hts_sessions == 1 && fake_hts.logged, "%u frames", fake_hts.frames);

    tag(true);
    fake_hts.deaf_us = 15000;
    say("lf hts repeat 1 login page 4");
    HAS("uid request: first edge ");
    HAS("no answer: not decoded\r\nok");
    NOT("select");
    CHECK(fake_hts.frames == 1, "%u frames", fake_hts.frames);

    /* the longest there is: warm, the longest wait and breaks, the eighth request, then all */
    tag(true);
    fake_hts.deaf_us = 163000;
    uint32_t took = say("lf hts warm wait 520 break 10 repeat 8 login page 43");
    HAS("uid request 7: ");
    HAS("uid request 8: first edge ");
    HAS("data 680439E0, crc right\r\nok");
    CHECK(fake_hts.frames == 12 && took >= 300 && took < 500, "%u frames, %u ms", fake_hts.frames, took);
}

/* "01" of the login and of the password as measured */
static void test_acks(void)
{
    static uint16_t got[32];
    static const uint16_t login[] = {118 | LF_HIGH, 1990, 29 | LF_HIGH, 206, 51 | LF_HIGH, 196, 60 | LF_HIGH,
                                     191,           66 | LF_HIGH, 186, 199 | LF_HIGH, 310};
    static const uint16_t password[] = {98 | LF_HIGH,  5849, 30 | LF_HIGH, 206, 51 | LF_HIGH, 195, 61 | LF_HIGH, 191,
                                        66 | LF_HIGH,  186,  71 | LF_HIGH, 182, 203 | LF_HIGH, 306};
    uint64_t v = 0;

    for (uint32_t i = 0; i < sizeof login / 2; i++)
        got[i] = login[i];
    CHECK(hts_decode_manchester(got, sizeof login / 2, HTS_ANSWER_AT, 2, &v) && v == 1, "the login's 01");
    CHECK(!hts_decode_manchester(got, sizeof login / 2, HTS_DATA_AT, 2, &v), "it is early for a data frame");
    for (uint32_t i = 0; i < sizeof password / 2; i++)
        got[i] = password[i];
    v = 0;
    CHECK(hts_decode_manchester(got, sizeof password / 2, HTS_DATA_AT, 2, &v) && v == 1, "the password's 01");
    CHECK(!hts_decode_manchester(got, sizeof password / 2, HTS_ANSWER_AT, 2, &v), "it is late for a command");

    /* an 01 as early as after a command does not count after the password */
    tag(true);
    fake_hts.early_ack = true;
    say("lf hts login page 4");
    HAS("password: first edge 1622 us");
    HAS("no answer: not decoded\r\nok");
    NOT("page 4");

    tag(true);
    say("lf hts login page 4");
    HAS("password: first edge 5722 us");
    HAS("page 4: first edge 1622 us");
}

static void test_pages(void)
{
    tag(true);
    for (uint32_t i = 8; i < 64; i++)
        fake_hts.page[i] = i * 0x01010101u;
    uint32_t took = say("lf hts login page 0-63");
    HAS("password: first edge ");
    HAS("page 0: A65301C2 crc right\r\npage 1: DAA40000 crc right\r\n");
    HAS("page 4: FF800000 crc right\r\npage 5: 0051F596 crc right\r\n");
    HAS("page 43: 2B2B2B2B crc right\r\n");
    HAS("page 63: 3F3F3F3F crc right\r\nok");
    NOT("page 4: first edge");
    CHECK(fake_hts.frames == 4 + 64 && took > 1000 && took < 2500, "%u frames, %u ms", fake_hts.frames, took);

    /* none of them readable: each twice, and the time for it */
    tag(true);
    fake_hts.mute_from = 4;
    took = say("lf hts warm wait 520 break 10 login page 0-63");
    HAS("page 3: 00000000 crc right\r\npage 4: not decoded\r\n");
    HAS("page 63: not decoded\r\nok");
    CHECK(fake_hts.frames == 4 + 4 + 2 * 60 && took < 500 + 64 * 50, "%u frames, %u ms", fake_hts.frames, took);

    tag(true);
    fake_hts.bad_once = true;
    say("lf hts login page 4-5");
    HAS("page 4: FF800000 crc right\r\npage 5: 0051F596 crc right\r\nok");
    CHECK(fake_hts.frames == 4 + 3, "asked again: %u", fake_hts.frames);

    tag(false);
    say("lf hts page 63-63");
    HAS("page 63: 00000000 crc right\r\nok");
    tag(true);
    say("lf hts page 4-5");
    HAS("needs login");
    NOT("page 4:");
    unit();
    say("lf hts login page 4-5");
    NOT("page 4");
}

/* "lf read ... raw": the read of a T5577, with what came after the command */
static void test_read_raw(void)
{
    unit();
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .t55 = true};
    fake_tag.page0[0] = 0x00148040u;
    fake_tag.page0[1] = 0x12345678u;
    fake_tag.page0[2] = 0x9ABCDEF0u;
    fake_tag.page1[1] = 0xE0150A20u;
    fake_tag.page1[2] = 0x8D0329C3u;

    say("lf read 0 1");
    HAS("word 12345678 periods 64");
    NOT("read: ");
    say("lf read 0 1 raw");
    HAS("word 12345678 periods 64");
    HAS("read: first edge ");
    HAS(" edges\r\n");
    uint32_t distances = 0;
    for (const char *p = out; (p = strstr(p, " H")) != NULL; p++)
        distances++;
    for (const char *p = out; (p = strstr(p, " L")) != NULL; p++)
        distances++;
    CHECK(distances == HTS_RAW, "%u distances:\n%s", distances, out);
    say("lf read 1 1 raw");
    HAS("word E0150A20");
    HAS("read: first edge ");

    unit(); /* nothing there */
    say("lf read 0 0 raw");
    HAS("no answer\r\nread: no edge\r\nok");

    static const char *const bad[] = {"lf read 0 0 raw x", "lf read 0 0 x", "lf read 0 raw", "lf read 0 0 0"};
    for (uint32_t i = 0; i < 4; i++) {
        say(bad[i]);
        HAS("error lf read <page> <block> [raw]");
    }
}

int hts_suite(void)
{
    test_values();
    test_decoders();
    test_measured();
    test_swallowed();
    test_commands();
    test_repeat();
    test_acks();
    test_pages();
    test_read_raw();
    test_lock();
    test_write_plain();
    test_write_disturbed();
    test_uid_cut();
    test_write_unclear();
    test_carriers();
    test_far_answers();
    CHECK(longest_step <= 20, "a step of %u ms", (unsigned)longest_step);
    printf("  hts: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

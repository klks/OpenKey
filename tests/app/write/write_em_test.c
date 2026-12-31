/* SPDX-License-Identifier: MIT */
/* EM4305: its frames, telling it apart, writing and checking. docs/spec/em4305.md */
#include "write_test.h"

#include "em4305.h"
#include "erase.h"

static const uint8_t em_new[5] = {0x12, 0x34, 0x56, 0x78, 0x90};

/* ---- the frames ---- */

/* after the start gap and the extra 0, as sent */
static void sent_is(em4305_op_t op, uint32_t word, uint32_t data, const char *want)
{
    em4305_cmd_t c = {(uint8_t)op, (uint8_t)word, data, EM4305_LEAD_US};
    lf_frame_t f;
    char s[80] = "";

    CHECK(em4305_frame(&c, &f), "no frame %s", want);
    for (uint32_t i = 1; i < f.n && i < sizeof s; i++)
        s[i - 1] = lf_bit(&f, i) ? '1' : '0';
    CHECK(!lf_bit(&f, 0) && !strcmp(s, want), "%s\nnot  %s", s, want);
}

static bool refused(em4305_op_t op, uint32_t word, uint32_t data)
{
    em4305_cmd_t c = {(uint8_t)op, (uint8_t)word, data, EM4305_LEAD_US};
    lf_frame_t f;

    return !em4305_frame(&c, &f) && !plat_lf_em4305(&c);
}

static void test_frames(void)
{
    uint32_t w5, w6;

    em4305_em4100(em4100_frame((const uint8_t[5]){0x01, 0x23, 0x45, 0x67, 0x89}), &w5, &w6);
    CHECK(w5 == 0x4CA601FFu && w6 == 0x4263E32Au, "words %08X %08X", (unsigned)w5, (unsigned)w6);

    em4305_lock_close();
    CHECK(refused(EM4305_WRITE, 5, w5) && refused(EM4305_WRITE, 4, EM4305_CONFIG_EM4100), "closed");
    /* a setting that would lock, or silence the chip, opens nothing */
    static const uint32_t locks[4] = {0x0015805Fu, 0x0005805Fu, 0x0101805Fu, 0x0011805Fu};
    for (uint32_t i = 0; i < 4; i++)
        CHECK(!em4305_lock_open(locks[i], w5, w6) && refused(EM4305_WRITE, 4, locks[i]) &&
                  refused(EM4305_WRITE, 5, w5),
              "config %08X", (unsigned)locks[i]);

    /* the factory setting only with words 5 and 6 zero; nothing near it */
    CHECK(!em4305_lock_open(EM4305_CONFIG_FACTORY, w5, 0) && !em4305_lock_open(EM4305_CONFIG_FACTORY, 0, w6) &&
              !em4305_lock_open(0x0002008Eu, 0, 0) && !em4305_lock_open(0x0006008Fu, 0, 0),
          "factory lock");
    CHECK(em4305_lock_open(EM4305_CONFIG_FACTORY, 0, 0) && refused(EM4305_WRITE, 4, EM4305_CONFIG_EM4100) &&
              refused(EM4305_WRITE, 2, 0) && refused(EM4305_WRITE, 5, w5),
          "factory: what is not in the lock");
    CHECK(em4305_lock_open(EM4305_CONFIG_EM4100, w5, w6), "open");
    sent_is(EM4305_LOGIN, 0, 0x00000000u, "0011000000000000000000000000000000000000000000000");
    sent_is(EM4305_LOGIN, 0, 0x84AC15E2u, "0011010001110101010001001101010001000010111110110");
    sent_is(EM4305_WRITE, 5, w5, "01011010000111111110100000001011001010001100101001010000");
    sent_is(EM4305_WRITE, 6, w6, "01010110000010101001110001111110001100010000100000101110");
    sent_is(EM4305_READ, 0, 0, "10010000000");
    for (uint32_t word = 0; word < 16; word++) {
        if (word < 4 || word > 6)
            CHECK(refused(EM4305_WRITE, word, 0) && refused(EM4305_WRITE, word, 0x84AC15E2u), "word %u", (unsigned)word);
    }
    CHECK(refused(EM4305_WRITE, 4, 0x0015805Fu) && refused(EM4305_WRITE, 5, w6) && refused(EM4305_LOGIN, 0, 0x11223344u) &&
              refused(EM4305_READ, 16, 0) && refused((em4305_op_t)3, 4, 0),
          "what is not in the lock");
    em4305_lock_close();

    /* a 1 has no gap: the carrier runs on into the next bit's */
    em4305_cmd_t c = {EM4305_READ, 1, 0, EM4305_LEAD_US};
    lf_frame_t f;
    CHECK(em4305_frame(&c, &f), "read 1");
    lf_timing_t t = em4305_timing(EM4305_LEAD_US);
    uint32_t n = lf_segments(&f), on = 0, gaps = 0;
    for (uint32_t i = 1; i < n; i++) {
        if (i & 1)
            on += lf_segment_us(&f, &t, i);
        else
            gaps++;
    }
    CHECK(!(n & 1) && lf_segment_us(&f, &t, 0) == 440 && on == 8 * EM4305_ZERO_US + 4 * EM4305_ONE_US && gaps == 8,
          "%u segments, %u us, %u gaps", (unsigned)n, (unsigned)on, (unsigned)gaps);
}

/* ---- the decoder ---- */

/* the half bits of an answer, then zeros; true: a high one. A biphase 0 changes in the middle. */
static uint32_t halves(uint32_t word, bool biphase, uint8_t *h, uint32_t most)
{
    uint8_t bit[80] = {0, 0, 0, 0, 1, 0, 1, 0};
    uint32_t n = 8, columns = 0, at = 0;
    uint8_t level = 0;

    for (uint32_t i = 0; i < 4; i++) {
        uint32_t b = word >> (8 * i) & 0xFF, p = 0;
        for (uint32_t k = 0; k < 8; k++) {
            bit[n++] = b >> k & 1;
            p ^= b >> k & 1;
        }
        bit[n++] = (uint8_t)p;
        columns ^= b;
    }
    for (uint32_t k = 0; k < 8; k++)
        bit[n++] = columns >> k & 1;
    for (uint32_t i = 0; at + 2 <= most; i++) {
        uint8_t b = i < n ? bit[i] : 0;
        if (biphase) {
            level ^= 1;
            h[at++] = level;
            level ^= !b;
            h[at++] = level;
        } else {
            h[at++] = b;
            h[at++] = !b;
        }
    }
    return at;
}

/* edges of the half bits from `from` on; a high lasts longer by lean, which settles */
static bool feed(em4305_rx_t *r, const uint8_t *h, uint32_t n, uint32_t from, uint32_t half, int32_t lean,
                 int32_t settled, uint32_t first_us, uint32_t *word)
{
    uint32_t run = 0;

    for (uint32_t i = from; i < n; i++) {
        run++;
        if (i + 1 < n && h[i + 1] == h[i])
            continue;
        if (i + 1 >= n)
            break;
        int32_t us = (int32_t)(run * half) + (h[i] ? lean : -lean);
        if (first_us) {
            us = (int32_t)first_us;
            first_us = 0;
        }
        lean += (settled - lean) / 6;
        if (em4305_rx_edge(r, (uint16_t)((uint32_t)us | (h[i + 1] ? LF_HIGH : 0)), word))
            return true;
        run = 0;
    }
    return false;
}

static void test_decoder(void)
{
    static const uint32_t words[4] = {0x00040072u, 0x1234ABCDu, 0xFFFFFFFFu, 0x0015805Fu};
    static uint8_t h[200];
    em4305_rx_t r;

    for (uint32_t i = 0; i < 4 * 2 * 2 * 2 * 3; i++) {
        uint32_t w = words[i % 4], half = i / 4 % 2 ? 128 : 256, got = 0;
        bool biphase = i / 8 % 2, inverted = i / 16 % 2;
        uint32_t n = halves(w, biphase, h, sizeof h);
        for (uint32_t k = 0; inverted && k < n; k++)
            h[k] ^= 1;
        /* as PB5 does it: highs long, the more so at the start */
        static const int32_t lean[3] = {0, 22, 110}, rest[3] = {0, 22, 10};
        int32_t much = lean[i / 32] * (int32_t)half / 128, after = rest[i / 32] * (int32_t)half / 128;
        em4305_rx_begin(&r);
        CHECK(feed(&r, h, n, 0, half, much, after, 600, &got) && got == w && r.periods == half / 4 &&
                  r.biphase == biphase,
              "%u: %08X, %08X at %u", (unsigned)i, (unsigned)w, (unsigned)got, r.periods);
    }

    /* measured at PB5 after "read word 0", a new EM4305: biphase at 32 periods, PB5 settling */
    static const int16_t measured[48] = {626, -240, 8,    -241, 21,   -227, 31,   -217, 40,   -344, 46,   -191,
                                         196, -185, 70,   -183, 74,   -310, 80,   -162, 95,   -159, 226,  -289,
                                         227, -150, 104,  -151, 106,  -148, 109,  -146, 112,  -143, 113,  -141,
                                         116, -140, 116,  -139, 117,  -137, 119,  -137, 120,  -135, 122,  -133};
    uint32_t got = 0;
    em4305_rx_begin(&r);
    for (uint32_t i = 0; i < 48; i++) /* a minus: the level after is low */
        CHECK(!em4305_rx_edge(&r, (uint16_t)(measured[i] < 0 ? -measured[i] : (measured[i] | LF_HIGH)), &got),
              "early: %u", (unsigned)i);
    CHECK(r.seen[3].preamble_us && r.seen[3].preamble_us < 3300 && r.seen[3].run >= 20 && em4305_rx_early(&r) & 8,
          "biphase 32: %u bits, preamble at %u", r.seen[3].run, r.seen[3].preamble_us);
    /* the rest of that word as it must have come: half bit 53 on */
    uint32_t n = halves(0x00040072u, true, h, sizeof h);
    CHECK(feed(&r, h, n, 53, 128, 9, 9, 0, &got) && got == 0x00040072u && r.biphase && r.periods == 32 &&
              em4305_type(got) == 9,
          "measured: %08X", (unsigned)got);
}

/* ---- the unit ---- */

static void em_memory(uint32_t periods)
{
    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_EM4100;
    memcpy(memory.em_id, em_new, 5);
    memory.khz = 125;
    memory.periods = (uint16_t)periods;
    memcard_set(&memory);
    fake_may_write = true;
}

#define SERIAL 0x1234ABCDu

/* an EM4305 as it may come from a shop: words 5 and 6 zero */
static void em_tag(uint32_t config, uint32_t password)
{
    fake_tag.present = fake_tag.em4305 = true;
    fake_tag.at125 = fake_tag.at134 = true;
    fake_tag.periods = 64;
    fake_tag.late_us = 22;
    fake_em.word[0] = 0x00040072u; /* type 9 */
    fake_em.word[1] = SERIAL;
    fake_em.word[2] = password;
    fake_em.word[4] = config;
}

static bool holds_new(void)
{
    uint32_t w5, w6;

    em4305_em4100(em4100_frame(em_new), &w5, &w6);
    return fake_em.word[4] == EM4305_CONFIG_EM4100 && fake_em.word[5] == w5 && fake_em.word[6] == w6;
}

static void quiet(const char *what)
{
    em4305_cmd_t c = {EM4305_WRITE, 4, EM4305_CONFIG_EM4100, EM4305_LEAD_US};
    lf_frame_t f;

    CHECK(fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK(!em4305_frame(&c, &f) && !plat_lf_write(1, 0x12345678u, NULL), "%s: a lock is open", what);
}

static void em_go(void)
{
    const char *why = write_go(fake_now, "lf");

    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
}

static void run_until_writes(uint32_t n)
{
    for (uint32_t i = 0; i < 200000 && fake_em.writes < n && write_state() == WRITE_WRITING; i++)
        step();
}

static void test_copy(void)
{
    static const struct {
        uint32_t config, password;
        const char *what;
    } blanks[] = {{0x0001805Fu, 0x11223344u, "open"},
                  {0x0000005Fu, 0x11223344u, "sends nothing"},
                  {0x0015805Fu, 0x84AC15E2u, "locked with 84AC15E2"},
                  {0x0015805Fu, 0x00000000u, "login 0"},
                  {0x0011805Fu, 0x84AC15E2u, "writing needs a login"}};

    for (uint32_t i = 0; i < 5; i++) {
        fresh();
        em_memory(64);
        em_tag(blanks[i].config, blanks[i].password);
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && strstr(lines(), "EM4305 blank, back") &&
                  strstr(lines(), "New EM4100 1234567890") && strstr(lines(), "Written: words 4, 5 and 6.") &&
                  strstr(lines(), "Stays: password") && !fake_em.writes && !fake_lf_writes &&
                  !strstr(lines(), "need for a login") == !(blanks[i].config & EM4305_LOGIN_BITS),
              "%s: look\n%s", blanks[i].what, lines());
        em_go();
        CHECK(write_result() == WRITE_COMPLETE && holds_new() && fake_em.word[2] == blanks[i].password &&
                  !fake_lf_writes && strstr(lines(), "Read back EM4100 1234567890"),
              "%s: %u writes\n%s", blanks[i].what, (unsigned)fake_em.writes, lines());
        /* words 6 and 5 before the setting */
        CHECK(fake_em.order_n >= 2 && fake_em.order[0] == 6 && fake_em.order[1] == 5 &&
                  (blanks[i].config == EM4305_CONFIG_EM4100 ? fake_em.order_n == 2
                                                            : fake_em.order[fake_em.order_n - 1] == 4),
              "%s: order, %u", blanks[i].what, fake_em.order_n);
        quiet(blanks[i].what);

        uint32_t writes = fake_em.writes;
        look();
        CHECK(!write_allowed() && strstr(lines(), "Now EM4100 1234567890") && strstr(lines(), "Nothing to write.") &&
                  write_go(fake_now, "lf") && fake_em.writes == writes,
              "%s: again\n%s", blanks[i].what, lines());
        quiet("again");
    }

    fresh(); /* an EM4205, and the first of the preamble not seen */
    em_memory(64);
    em_tag(0x0001805Fu, 0);
    fake_em.word[0] = 0x00040070u;
    fake_em.blind_us = 2400;
    look();
    CHECK(write_allowed() && strstr(lines(), "EM4205 blank, back"), "4205:\n%s", lines());
    em_go();
    CHECK(write_result() == WRITE_COMPLETE && holds_new(), "4205:\n%s", lines());
    quiet("4205");
}

static void test_not_written(void)
{
    fresh(); /* another chip of the family */
    em_memory(64);
    em_tag(0x0001805Fu, 0);
    fake_em.word[0] = 0x00040068u; /* type 4 */
    look();
    CHECK(!write_allowed() && strstr(lines(), "This EM4x05 chip is not written.") && write_go(fake_now, "lf") &&
              !fake_em.writes,
          "4469:\n%s", lines());

    fresh();
    em_memory(32);
    em_tag(0x0001805Fu, 0);
    look();
    CHECK(!write_allowed() && strstr(lines(), "Only 64 periods") && !fake_em.writes, "32 periods:\n%s", lines());

    fresh();
    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_HID;
    memory.hid = 0x2004060001ull;
    memcard_set(&memory);
    em_tag(0x0001805Fu, 0);
    look();
    CHECK(!write_allowed() && strstr(lines(), "EM4305 blank") && strstr(lines(), "Only EM4100 numbers") &&
              write_go(fake_now, "lf") && !fake_em.writes && !fake_lf_writes,
          "HID:\n%s", lines());
    quiet("HID");

    fresh(); /* its login is not known: words stay as they are */
    em_memory(64);
    em_tag(0x0015805Fu, 0xCAFEF00Du);
    look();
    CHECK(!strstr(lines(), "EM4305") && !fake_em.writes, "locked:\n%s", lines());
    write_abort();
    CHECK(fake_em.word[4] == 0x0015805Fu && !fake_em.word[5], "locked: words");
    quiet("locked");

    fresh(); /* writing needs a login that is not known */
    em_memory(64);
    em_tag(0x0011805Fu, 0xCAFEF00Du);
    look();
    CHECK(write_allowed() && strstr(lines(), "EM4305 blank"), "write locked:\n%s", lines());
    em_go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "the blank refused") && !fake_em.word[5] &&
              fake_em.word[4] == 0x0011805Fu,
          "write locked:\n%s", lines());
    quiet("write locked");
}

/* EM4305 frames go out only where nothing else answered, and change nothing */
static void test_apart(void)
{
    fresh(); /* a T5577 gets none */
    em_memory(64);
    fake_tag.present = fake_tag.at125 = fake_tag.t55 = true;
    fake_tag.periods = 32;
    fake_tag.page0[0] = 0x000880E8u;
    fake_tag.page1[1] = 0xE0158A46u;
    look();
    CHECK(strstr(lines(), "T5577, back") && !fake_em.frames, "T5577: %u\n%s", (unsigned)fake_em.frames, lines());
    quiet("T5577");

    fresh(); /* a T5577 that cannot be asked gets the questions, which it takes for no write */
    em_memory(64);
    fake_tag.present = fake_tag.at125 = fake_tag.t55 = true;
    fake_tag.periods = 64;
    fake_tag.page0[0] = 0x00148040u;
    fake_tag.page0[1] = 0xFF801234u;
    fake_tag.page0[2] = 0x56789ABCu;
    fake_tag.t55_deaf = true;
    look();
    CHECK(fake_em.frames && !strstr(lines(), "EM4305") && !fake_em.writes && !fake_lf_writes &&
              fake_tag.page0[0] == 0x00148040u,
          "deaf T5577:\n%s", lines());
    quiet("deaf T5577");

    for (uint32_t id82 = 0; id82 < 2; id82++) { /* a plain EM4100, an ID8265: as before */
        fresh();
        em_memory(64);
        fake_tag.present = fake_tag.at125 = true;
        fake_tag.periods = 64;
        fake_tag.id82 = id82;
        memcpy(fake_tag.id, (const uint8_t[5]){0x0F, 0x03, 0x68, 0x56, 0x8B}, 5);
        look();
        CHECK(write_allowed() && strstr(lines(), "125 kHz tag, back") && strstr(lines(), "ID8265/ID8210: RIGHT.") &&
                  !strstr(lines(), "EM4305") && fake_em.frames && !fake_em.writes,
              "EM4100 %u:\n%s", (unsigned)id82, lines());
        write_abort();
        quiet("EM4100");
    }
}

static void test_trouble(void)
{
    fresh(); /* taken away after the first write, for good */
    em_memory(64);
    em_tag(0x0015805Fu, 0x84AC15E2u);
    look();
    fake_em.away_from = fake_em.frames + 8;
    fake_em.away_to = ~0u;
    CHECK(!write_go(fake_now, "lf"), "go");
    run_until_writes(1);
    fake_tag.at125 = false;
    settle();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "taken away"), "gone:\n%s", lines());
    quiet("gone");

    fresh(); /* away and back */
    em_memory(64);
    em_tag(0x0000005Fu, 0);
    look();
    CHECK(!write_go(fake_now, "lf"), "go");
    run_until_writes(1);
    fake_em.away_from = fake_em.frames + 1;
    fake_em.away_to = fake_em.frames + 12;
    settle();
    CHECK(write_result() == WRITE_COMPLETE && holds_new(), "back: %u frames\n%s", (unsigned)fake_em.frames, lines());
    quiet("back");

    fresh(); /* another one at go */
    em_memory(64);
    em_tag(0x0001805Fu, 0);
    look();
    fake_em.word[1] = SERIAL + 1;
    em_go();
    CHECK(write_result() == WRITE_NONE && strstr(lines(), "Not the blank looked at") && !fake_em.writes,
          "other:\n%s", lines());
    quiet("other");

    fresh(); /* another one comes while writing */
    em_memory(64);
    em_tag(0x0001805Fu, 0);
    look();
    fake_em.swap_at = fake_em.frames + 4;
    fake_em.refuse = 1u << 5 | 1u << 6;
    em_go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "not the blank looked at"), "swap:\n%s", lines());
    quiet("swap");

    for (uint32_t word = 4; word <= 6; word++) { /* a word it does not take */
        fresh();
        em_memory(64);
        em_tag(0x0000005Fu, 0);
        fake_em.refuse = (uint16_t)(1u << word);
        look();
        em_go();
        CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "the blank refused") && !holds_new(),
              "refuses %u:\n%s", (unsigned)word, lines());
        CHECK(fake_em.writes <= 6, "refuses %u: %u writes", (unsigned)word, (unsigned)fake_em.writes);
        quiet("refuses");
    }

    fresh(); /* the words are right, the number is not heard */
    em_memory(64);
    em_tag(0x0001805Fu, 0);
    look();
    fake_em.silent = true;
    em_go();
    CHECK(write_result() == WRITE_UNFINISHED && holds_new() && strstr(lines(), "number not heard"), "silent:\n%s",
          lines());
    quiet("silent");

    fresh(); /* stopped */
    em_memory(64);
    em_tag(0x0000005Fu, 0);
    look();
    CHECK(!write_go(fake_now, "lf"), "go");
    run_until_writes(1);
    write_stop();
    settle();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "Stopped") && fake_em.writes == 1, "stop: %u\n%s",
          (unsigned)fake_em.writes, lines());
    quiet("stop");

    fresh(); /* cancelled in the middle */
    em_memory(64);
    em_tag(0x0000005Fu, 0);
    look();
    CHECK(!write_go(fake_now, "lf"), "go");
    run_until_writes(1);
    write_abort();
    settle(); /* after the frame */
    quiet("abort");
}

/* a new blank from a shop: biphase at 32 periods, all zero */
#define FACTORY EM4305_CONFIG_FACTORY

static void test_factory(void)
{
    static const struct {
        uint32_t config;
        const char *what;
    } blanks[] = {{FACTORY, "biphase 32"}, {0x0001805Fu, "Manchester 64"}, {0x0001809Fu, "biphase 64"},
                  {0x0001804Fu, "Manchester 32"}};

    for (uint32_t i = 0; i < 4; i++) {
        fresh();
        em_memory(64);
        em_tag(blanks[i].config, 0);
        look();
        CHECK(write_allowed() && strstr(lines(), "EM4305 blank, back") && !fake_em.writes, "%s: look\n%s",
              blanks[i].what, lines());
        em_go();
        CHECK(write_result() == WRITE_COMPLETE && holds_new(), "%s:\n%s", blanks[i].what, lines());
        quiet(blanks[i].what);
    }

    /* an answer that cannot be read: no T5577 frame, no start */
    fresh();
    em_memory(64);
    em_tag(FACTORY, 0);
    fake_em.garble = true;
    look();
    CHECK(write_state() == WRITE_READY && !write_allowed() && strstr(lines(), "answers like an EM4305") &&
              write_go(fake_now, "lf") && !fake_lf_writes && !fake_em.writes,
          "unread:\n%s", lines());
    write_abort();
    quiet("unread");
}

/* ---- erase ---- */

static void erase_text(void *ctx, const char *s, bool red)
{
    char *to = ctx;

    (void)red;
    snprintf(to + strlen(to), 800 - strlen(to), "%s\n", s);
}

static const char *erased(void)
{
    static char s[800];

    s[0] = 0;
    erase_lines(erase_text, s);
    return s;
}

static bool factory(void)
{
    return fake_em.word[4] == EM4305_CONFIG_FACTORY && !fake_em.word[5] && !fake_em.word[6];
}

/* a blank as WRITE left it */
static void em_used(uint32_t config, uint32_t password)
{
    em_tag(config, password);
    em4305_em4100(em4100_frame(em_new), &fake_em.word[5], &fake_em.word[6]);
    fake_em.word[3] = 0x00005F23u;
    fake_em.word[14] = 0x00008002u;
}

static void erase_setup(uint32_t config, uint32_t password)
{
    fresh();
    fake_may_write = true;
    em_used(config, password);
}

static void erase_settle(void) /* write_state() does not tell of an erase */
{
    for (uint32_t i = 0; i < 200000 && (erase_state() == WRITE_LOOKING || erase_state() == WRITE_WRITING); i++)
        step();
    CHECK(erase_state() != WRITE_LOOKING && erase_state() != WRITE_WRITING, "erase: no end");
}

static void erase_looked(void)
{
    CHECK(!erase_look(fake_now), "erase look");
    erase_settle();
}

static void erase_started(void)
{
    const char *why = erase_go(fake_now, "lf");

    CHECK(!why, "erase go: %s\n%s", why, erased());
}

static void erase_until_write(void)
{
    for (uint32_t i = 0; i < 200000 && !fake_em.writes && erase_state() == WRITE_WRITING; i++)
        step();
}

static void test_erase(void)
{
    static const struct {
        uint32_t config, password;
        const char *what;
    } blanks[] = {{0x0001805Fu, 0x11223344u, "written"},
                  {0x0015805Fu, 0x84AC15E2u, "locked with 84AC15E2"},
                  {0x0015805Fu, 0x00000000u, "login 0"}};

    for (uint32_t i = 0; i < 3; i++) {
        erase_setup(blanks[i].config, blanks[i].password);
        erase_looked();
        CHECK(erase_allowed() && strstr(erased(), "EM4305 blank, back") && strstr(erased(), "Erased: the number, to") &&
                  strstr(erased(), "the factory setting.") && strstr(erased(), "Stays: password, other words.") &&
                  strstr(erased(), "Now EM4100 1234567890") && !fake_em.writes,
              "%s: look\n%s", blanks[i].what, erased());
        erase_started();
        erase_settle();
        CHECK(write_result() == WRITE_COMPLETE && factory() && strstr(erased(), "Erased.\n") &&
                  strstr(erased(), "Read back factory setting.") && !fake_lf_writes,
              "%s:\n%s", blanks[i].what, erased());
        CHECK(fake_em.order_n == 3 && !memcmp(fake_em.order, (const uint8_t[3]){6, 5, 4}, 3) &&
                  fake_em.word[2] == blanks[i].password && fake_em.word[1] == SERIAL &&
                  fake_em.word[3] == 0x00005F23u && fake_em.word[14] == 0x00008002u,
              "%s: order %u, or another word", blanks[i].what, fake_em.order_n);
        quiet(blanks[i].what);

        erase_looked(); /* again */
        CHECK(!erase_allowed() && strstr(erased(), "Already empty.") && erase_go(fake_now, "lf") &&
                  fake_em.writes == 3,
              "%s: empty\n%s", blanks[i].what, erased());
        quiet("empty");
    }

    /* and written once more from there */
    em_memory(64);
    look();
    em_go();
    CHECK(write_result() == WRITE_COMPLETE && holds_new(), "written again:\n%s", lines());
    quiet("written again");

    erase_setup(0x0001805Fu, 0); /* only the setting differs */
    fake_em.word[5] = fake_em.word[6] = 0;
    erase_looked();
    erase_started();
    erase_settle();
    CHECK(write_result() == WRITE_COMPLETE && factory() && fake_em.writes == 1, "setting only:\n%s", erased());
    quiet("setting only");

    erase_setup(0x0001805Fu, 0); /* the number a new K8678 gets is not "empty" here */
    em4305_em4100(em4100_frame((const uint8_t[5]){0, 0, 0, 0x21, 0xE6}), &fake_em.word[5], &fake_em.word[6]);
    erase_looked();
    CHECK(erase_allowed() && !strstr(erased(), "Already empty"), "21E6:\n%s", erased());
    write_abort();

    static const uint32_t others[2] = {0x00040070u, 0x00040068u}; /* EM4205, EM4469 */
    for (uint32_t i = 0; i < 2; i++) {
        erase_setup(0x0001805Fu, 0);
        fake_em.word[0] = others[i];
        erase_looked();
        CHECK(!erase_allowed() && strstr(erased(), "This EM4x05 chip is not erased.") && erase_go(fake_now, "lf") &&
                  !fake_em.writes,
              "other chip:\n%s", erased());
        quiet("other chip");
    }

    for (uint32_t word = 4; word <= 6; word++) { /* a word locked */
        erase_setup(0x0001805Fu, 0);
        fake_em.refuse = (uint16_t)(1u << word);
        erase_looked();
        erase_started();
        erase_settle();
        CHECK(write_result() == WRITE_UNFINISHED && strstr(erased(), "the card refused") &&
                  strstr(erased(), "may be half erased") && !strstr(erased(), "Erased.") && !factory() &&
                  fake_em.writes <= 6,
              "locked %u:\n%s", (unsigned)word, erased());
        quiet("locked word");
    }

    erase_setup(0x0001805Fu, 0); /* taken away after the first write, for good */
    erase_looked();
    erase_started();
    erase_until_write();
    fake_em.away_from = fake_em.frames + 1;
    fake_em.away_to = ~0u;
    fake_tag.at125 = false;
    erase_settle();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(erased(), "taken away") && !strstr(erased(), "Erased."),
          "gone:\n%s", erased());
    quiet("erase gone");

    erase_setup(0x0001805Fu, 0); /* away and back */
    erase_looked();
    erase_started();
    erase_until_write();
    fake_em.away_from = fake_em.frames + 1;
    fake_em.away_to = fake_em.frames + 12;
    erase_settle();
    CHECK(write_result() == WRITE_COMPLETE && factory(), "back:\n%s", erased());
    quiet("erase back");

    erase_setup(0x0001805Fu, 0); /* another one at go */
    erase_looked();
    fake_em.word[1] = SERIAL + 1;
    erase_started();
    erase_settle();
    CHECK(write_result() == WRITE_NONE && !fake_em.writes, "other:\n%s", erased());
    quiet("erase other");

    erase_setup(0x0001805Fu, 0); /* stopped */
    erase_looked();
    erase_started();
    erase_until_write();
    write_stop();
    erase_settle();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(erased(), "Stopped") && fake_em.writes == 1, "stop:\n%s",
          erased());
    quiet("erase stop");
    write_abort();
}

void test_em4305(void)
{
    fresh();
    test_frames();
    test_decoder();
    test_factory();
    test_copy();
    test_not_written();
    test_apart();
    test_trouble();
    test_erase();
}

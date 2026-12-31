/* SPDX-License-Identifier: MIT */
/* Collecting for the keys (docs/KEYS.md): Crypto1 against fixed values, and "keys ..." against a card
 * that answers with real Crypto1, static, weak and hard, taken away at every step. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cmd.h"
#include "crypto1.h"
#include "fake.h"
#include "fake_freq_hw.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_test_hw.h"
#include "input.h"
#include "keyfind.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "volume.h"

int keys_suite(void);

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

#define HAS(part) CHECK(strstr(out, part), "no \"%s\" in:\n%s", part, out)

static uint32_t seed = 5;

static uint32_t rnd(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8 ^ seed << 13;
}

/* ---- Crypto1 ---- */

static void test_crypto(void)
{
    /* docs/spec/attacks.md section 2 */
    static const uint32_t steps[] = {64, 96, 160, 320, 480};
    static const uint32_t want[] = {0x63E5BCA7u, 0x993730BDu, 0x7EEF3586u, 0x322BC14Du, 0x214904F0u};
    for (uint32_t i = 0; i < 5; i++)
        CHECK(prng_next(0x01200145u, steps[i]) == want[i], "suc %u", (unsigned)steps[i]);
    CHECK(prng_distance(0x01200145u, 0x322BC14Du, 1000) == 320, "distance");
    CHECK(prng_valid(0x01200145u) && !prng_valid(0x01200146u), "on the register");

    /* a published trace with key FF..: {ar} and {at} */
    uint32_t uid = 0x9C599B32u, nt = 0x82A4166Cu, enr = 0xA1E458CEu, ear = 0x6EEA41E0u, eat = 0x5CADF439u;
    static const uint8_t ff[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    crypto1_t c;
    crypto1_init(&c, ff);
    crypto1_word(&c, uid ^ nt, false);
    crypto1_word(&c, enr, true);
    CHECK((ear ^ crypto1_word(&c, 0, false)) == prng_next(nt, 64), "trace: ar");
    CHECK((eat ^ crypto1_word(&c, 0, false)) == prng_next(nt, 96), "trace: at");

    /* tools/openkey/crypto1.py, nested_answer() */
    static const struct {
        uint8_t key[6];
        uint32_t uid, nt, enc, par;
    } v[] = {
        {{0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5}, 0x04A1B2C3u, 0x01200145u, 0x5B53528Eu, 0x7u},
        {{0x3B, 0x7E, 0x4F, 0x01, 0x02, 0x03}, 0xDEADBEEFu, 0x8F3A1C55u, 0xA40C20CCu, 0x6u},
        {{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, 0x9C599B32u, 0x82A4166Cu, 0x7DD3E936u, 0xAu},
    };
    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        uint32_t enc = 0, par = 0;
        crypto1_init(&c, v[i].key);
        for (uint32_t k = 0; k < 4; k++) {
            uint8_t b = (uint8_t)(v[i].nt >> (24 - 8 * k));
            enc = enc << 8 | (uint8_t)(b ^ crypto1_byte(&c, (uint8_t)(v[i].uid >> (24 - 8 * k)) ^ b, false));
            par |= (odd_parity8(b) ^ crypto1_peek(&c)) << k;
        }
        CHECK(enc == v[i].enc && par == v[i].par, "as crypto1.py, vector %u", (unsigned)i);
    }
}

/* ---- the command ---- */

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

static void step(void)
{
    uint64_t before = ++fake_now;
    app_step(fake_now, true);
    cmd_step();
    if (fake_now - before > longest_step)
        longest_step = (uint32_t)(fake_now - before);
}

static void say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    for (const char *p = line; *p; p++)
        cmd_byte((uint8_t)*p);
    cmd_byte('\n');
    for (uint32_t i = 0; i < 8000 && cmd_busy(); i++)
        step();
}

static uint8_t keys[16][2][6];

/* sectors 0 and 1 with the factory key, the others at random; read into memory */
static void card(uint32_t nonces)
{
    unit();
    fake_classic(16, 0, 4);
    fake_card.nonces = (uint8_t)nonces;
    for (uint32_t s = 0; s < 16; s++) {
        for (uint32_t k = 0; k < 2; k++) {
            for (uint32_t i = 0; i < 6; i++)
                keys[s][k][i] = s < 2 ? 0xFF : (uint8_t)rnd();
        }
        fake_sector(s, keys[s][0], NULL, keys[s][1]);
    }
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 60000 && reading_active(); i++)
        step();
    CHECK(memcard()->kind == CARD_CLASSIC && (memcard()->found[1] & 1) && !memcard()->found[2],
          "the card in memory");
}

/* a job to its end: with the fields off, nothing written, nothing that is not allowed */
static const keys_result_t *job(const char *line)
{
    say(line);
    for (uint32_t i = 0; i < 2 * KEYS_DARK_MS && keys_busy(); i++)
        step();
    CHECK(!keys_busy() && fake_all_off(), "%s: still running or a field on", line);
    CHECK(!fake_violations && !fake_writes, "%s: %u violations, %u writes", line, (unsigned)fake_violations,
          (unsigned)fake_writes);
    say("keys");
    return keys_result();
}

static uint32_t key_stream(const uint8_t key[6], uint32_t nt)
{
    crypto1_t c;
    crypto1_init(&c, key);
    return crypto1_word(&c, 0x04A1B2C3u ^ nt, false);
}

static void test_kind(void)
{
    static const char *const names[] = {"", "kind static", "kind weak", "kind hard"};
    for (uint32_t n = FAKE_NT_STATIC; n <= FAKE_NT_HARD; n++) {
        card(n);
        fake_card.jitter = 30; /* as measured: without it the weak number goes by the timing alone */
        const keys_result_t *r = job("keys kind");
        CHECK(r->state == KEYS_DONE && r->kind == n, "kind %u: %u", (unsigned)n, r->kind);
        HAS(names[n]);
    }
    card(FAKE_NT_STATIC);
    say("keys kind now");
    HAS("error keys [kind");
}

static void test_check_try(void)
{
    char line[48];

    card(FAKE_NT_WEAK);
    const keys_result_t *r = job("keys check 4 a");
    CHECK(r->state == KEYS_DONE && r->good && fake_raw_frames == 1, "check with the factory key: %u frames",
          (unsigned)fake_raw_frames);
    HAS("check good");
    say("edit key 1 a 112233445566");
    r = job("keys check 5 a");
    CHECK(r->state == KEYS_DONE && !r->good, "check with a wrong key");
    HAS("check refused");
    say("keys check 9 a");
    HAS("error no key");
    CHECK(keys_result()->state == KEYS_DONE && keys_result()->known_block == 5, "the last result went");

    snprintf(line, sizeof line, "keys try 11 b %02X%02X%02X%02X%02X%02X", keys[2][1][0], keys[2][1][1],
             keys[2][1][2], keys[2][1][3], keys[2][1][4], keys[2][1][5]);
    r = job(line);
    CHECK(r->state == KEYS_DONE && r->good, "try the right key");
    r = job("keys try 11 b 000000000000");
    CHECK(r->state == KEYS_DONE && !r->good, "try a wrong key");
    say("keys try 11 c 000000000000");
    HAS("error keys [");
}

/* a start that the readers refuse keeps the last result */
static void test_refused_start(void)
{
    card(FAKE_NT_WEAK);
    keys_result_t was = *job("keys check 4 a");
    reading_detect(fake_now, WHERE_ALL);
    CHECK(keys_start(fake_now, KJ_KIND, 0, 0, 0, 0, NULL) != NULL, "started beside a pass");
    CHECK(was.state == KEYS_DONE && !memcmp(&was, keys_result(), sizeof was), "the result went");
    reading_stop();
}

static void test_static(void)
{
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t target = 2 + rnd() % 14, slot = rnd() & 1, block = 4 * target + rnd() % 4;
        char line[48];
        card(FAKE_NT_STATIC);
        snprintf(line, sizeof line, "keys static 4 a %u %c", (unsigned)block, slot ? 'b' : 'a');
        const keys_result_t *r = job(line);
        CHECK(r->state == KEYS_DONE && r->samples == 2, "%s: %u samples, %s", line, r->samples, out);
        for (uint32_t n = 0; n < r->samples; n++) {
            const keys_sample_t *m = &r->sample[n];
            CHECK(m->first == 0x01200145u && m->nt == prng_next(0x01200145u, 160 * (n + 1)), "%s: number %u", line,
                  (unsigned)n);
            CHECK(m->ks == key_stream(keys[target][slot], m->nt) && m->fits, "%s: key stream %u", line, (unsigned)n);
        }
        HAS("sample 1 first 01200145 enc ");
    }
}

/* the card's true number is one of the window's whose parity fits, and m->nt is one of those */
static bool in_window(const keys_result_t *r, const keys_sample_t *m, const uint8_t key[6])
{
    uint32_t nt = prng_next(m->first, r->from), fit = 0;
    bool true_one = false, given = false;

    for (uint32_t d = r->from; d <= r->to; d++, nt = prng_next(nt, 1)) {
        uint32_t ks = m->enc ^ nt;
        bool fits = true;
        for (uint32_t i = 0; i < 3; i++)
            fits &= (odd_parity8((uint8_t)(nt >> (24 - 8 * i))) ^ (ks >> (16 - 8 * i) & 1u)) == (m->par >> i & 1u);
        if (!fits)
            continue;
        fit++;
        true_one |= key_stream(key, nt) == ks;
        given |= nt == m->nt;
    }
    return true_one && given && fit == m->cands;
}

static void test_nested(void)
{
    for (uint32_t i = 0; i < 9; i++) {
        uint32_t target = 2 + rnd() % 14, slot = rnd() & 1, block = 4 * target + 3;
        char line[48];
        card(FAKE_NT_WEAK);
        fake_card.jitter = (uint8_t)(i < 3 ? i : 30); /* as measured on the unit: a spread of about 30 */
        snprintf(line, sizeof line, "keys nested 7 a %u %c", (unsigned)block, slot ? 'b' : 'a');
        const keys_result_t *r = job(line);
        CHECK(r->state == KEYS_DONE && r->samples == KEYS_SAMPLES && r->measured == 17, "%s: %u samples\n%s", line,
              r->samples, out);
        CHECK(r->from + 2 * 8 <= r->to && r->from <= r->low - 8 && r->to == r->high + 8, "%s: window %u %u", line,
              r->from, r->to);
        for (uint32_t n = 0; n < r->samples; n++)
            CHECK(in_window(r, &r->sample[n], keys[target][slot]), "%s: sample %u", line, (unsigned)n);
        HAS("distances ");
        HAS(" cands ");
    }
    card(FAKE_NT_STATIC); /* the distance never changes there: 160 */
    const keys_result_t *r = job("keys nested 4 a 8 a");
    CHECK(r->state == KEYS_DONE && r->low == 160 && r->high == 160 && in_window(r, &r->sample[0], keys[2][0]),
          "static card, nested");
    card(FAKE_NT_HARD);
    r = job("keys nested 4 a 8 a");
    CHECK(r->state == KEYS_FAILED, "hard card, nested");
}

/* after a job, however it ended, the next one sends its frames with the chip's parity */
static void plain_after(const char *what)
{
    uint32_t raw = fake_raw_frames;

    fake_card.present = true;
    fake_remove_after = -1;
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 60000 && reading_active(); i++)
        step();
    CHECK(fake_raw_frames == raw && memcard()->kind == CARD_CLASSIC && !fake_violations,
          "%s: a read after it, %u raw frames", what, (unsigned)(fake_raw_frames - raw));
}

/* taken away at every exchange, early and late */
static void test_torn(void)
{
    static const char *const lines[] = {"keys kind", "keys check 4 a", "keys static 4 a 8 a", "keys nested 4 a 9 b"};
    static const uint8_t kinds[] = {FAKE_NT_WEAK, FAKE_NT_WEAK, FAKE_NT_STATIC, FAKE_NT_WEAK};

    for (uint32_t l = 0; l < 4; l++) {
        card(kinds[l]);
        uint32_t from = fake_exchanges;
        job(lines[l]);
        uint32_t all = fake_exchanges - from, step_by = all > 60 ? all / 60 : 1;
        for (uint32_t late = 0; late < 2; late++) {
            for (uint32_t at = 0; at <= all; at += step_by) {
                card(kinds[l]);
                fake_remove_after = (int)at;
                fake_remove_late = late;
                const keys_result_t *r = job(lines[l]);
                CHECK(r->state == KEYS_DONE || r->state == KEYS_FAILED, "%s torn at %u: state %u", lines[l],
                      (unsigned)at, r->state);
                if (at % (5 * step_by) == 0)
                    plain_after(lines[l]);
            }
        }
    }
}

static void test_stop(void)
{
    card(FAKE_NT_WEAK);
    say("keys kind"); /* 16 rounds */
    for (uint32_t i = 0; i < 100; i++)
        step();
    CHECK(keys_busy(), "still collecting");
    say("keys kind");
    HAS("error busy");
    say("keys stop");
    for (uint32_t i = 0; i < 1000 && !fake_all_off(); i++)
        step();
    CHECK(!keys_busy() && fake_all_off() && keys_result()->state == KEYS_STOPPED, "stopped, fields off");
    say("keys");
    HAS("state stopped");
    plain_after("keys stop");

    unit(); /* nothing in memory */
    say("keys kind");
    HAS("error no Mifare Classic in memory");
}

/* each round as the card sees it with the true key: all parity bits right, the answer its key stream */
static bool dark_fits(const keys_result_t *r, const uint8_t key[6])
{
    bool ok = r->rounds == KEYS_ROUNDS && prng_valid(r->dark_nt);

    for (uint32_t n = 0; n < r->rounds; n++) {
        uint8_t d[8] = {0, 0, 0, (uint8_t)(n << 5)};
        crypto1_t c;
        crypto1_init(&c, key);
        crypto1_word(&c, 0x04A1B2C3u ^ r->dark_nt, false);
        for (uint32_t i = 0; i < 8; i++) {
            uint8_t plain = (uint8_t)(d[i] ^ crypto1_byte(&c, i < 4 ? d[i] : 0, i < 4));
            ok &= (r->dark_par[n] >> i & 1u) == (odd_parity8(plain) ^ crypto1_peek(&c));
        }
        uint8_t ks = 0;
        for (uint32_t i = 0; i < 4; i++)
            ks |= (uint8_t)(crypto1_bit(&c, 0, false) << i);
        ok &= r->dark_ks[n] == ks && (r->dark_par[n] & 7u) == (r->dark_par[0] & 7u);
        if (n == r->rounds - 1u)
            ok &= !memcmp(r->sent, d, 8);
    }
    return ok;
}

static void test_dark(void)
{
    for (uint32_t i = 1; i < 4; i++) {
        card(FAKE_NT_WEAK);
        fake_card.nack = true;
        fake_card.jitter = (uint8_t)i; /* the first number again only now and then; 0 looks static */
        uint32_t from = fake_now;
        const keys_result_t *r = job("keys darkside 11 b");
        CHECK(r->state == KEYS_DONE && r->kind == KIND_WEAK && dark_fits(r, keys[2][1]), "darkside, jitter %u:\n%s",
              (unsigned)i, out);
        HAS("kind weak");
        HAS("rounds 8 of 8");
        HAS("darkside nt ");
        printf("  darkside, jitter %u: %.0f s\n", (unsigned)i, (double)(fake_now - from) / 1000.0);
    }

    static const struct {
        uint8_t nonces, jitter;
        bool nack;
        const char *why;
    } bad[] = {
        {FAKE_NT_STATIC, 0, true, "why static numbers"},
        {FAKE_NT_HARD, 0, true, "why hard numbers"},
        {FAKE_NT_WEAK, 1, false, "why no 4-bit answer"},
        {FAKE_NT_WEAK, 255, true, "why the card's number does not repeat"},
        {FAKE_NT_WEAK, 100, true, "why time is up"},
    };
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        card(bad[i].nonces);
        fake_card.nack = bad[i].nack;
        fake_card.jitter = bad[i].jitter;
        const keys_result_t *r = job("keys darkside 11 b");
        CHECK(r->state == KEYS_FAILED, "darkside refused %u: %s", (unsigned)i, out);
        HAS(bad[i].why);
    }

    card(FAKE_NT_WEAK);
    fake_card.nack = true;
    fake_card.jitter = 1;
    say("keys darkside 11 b");
    for (uint32_t i = 0; i < 3000; i++)
        step();
    CHECK(keys_busy(), "darkside still collecting");
    say("keys stop"); /* BACK: ui_cards_test.c */
    for (uint32_t i = 0; i < 1000 && !fake_all_off(); i++)
        step();
    CHECK(!keys_busy() && fake_all_off() && keys_result()->state == KEYS_STOPPED && !fake_writes, "darkside: stop");
    plain_after("darkside stop");
    say("keys darkside 11");
    HAS("error keys [");
}

int keys_suite(void)
{
    test_crypto();
    test_kind();
    test_check_try();
    test_refused_start();
    test_static();
    test_nested();
    test_torn();
    test_stop();
    test_dark();
    CHECK(longest_step <= 40, "a step of %u ms", (unsigned)longest_step);
    printf("  keys: %ld checks, %ld failures, longest step %u ms\n", checks, failures, (unsigned)longest_step);
    return failures ? 1 : 0;
}

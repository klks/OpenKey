/* SPDX-License-Identifier: MIT */
/* Reading a T5577. */
#include "read_test.h"

/* ---- T5577 ---- */

#define ID1 0xE0158A46u /* E0, Atmel, type 1, revision 2, year 4, quarter 1, lot high 2 */
#define ID2 0x9C32D2A7u

static void t55_tag(uint32_t periods, uint32_t block0)
{
    fake_tag = (fake_tag_t){.present = true, .periods = periods, .at125 = true, .at175 = true, .t55 = true,
                            .late_us = periods == 16 ? 14 : 22, .jitter_us = 3};
    fake_tag.page0[0] = block0;
    fake_tag.page1[1] = ID1;
    fake_tag.page1[2] = ID2;
}

/* the settings of a factory blank at a rate: its block 0 */
uint32_t config(uint32_t periods)
{
    uint32_t rate = periods == 64 ? 5 : periods == 50 ? 4 : periods == 40 ? 3 : periods == 32 ? 2 : 1;

    return 0x000800E0u | rate << 18 | 8u << 12;
}

static uint32_t word_of(uint32_t i)
{
    return i < 2 ? fake_tag.page1[i + 1] : fake_tag.page0[i - 2];
}

/* every word that is claimed is the tag's */
static void words_right(const char *what)
{
    const card_t *c = memcard();

    for (uint32_t i = 0; i < T55_WORDS; i++)
        CHECK(!(c->t55_known >> i & 1) || c->t55[i] == word_of(i), "%s: word %u is %08X, the tag has %08X", what, i,
              c->t55[i], word_of(i));
}

void test_t55_frames(void)
{
    static const uint16_t want[13] = {280, 400, 144, 400, 144, 160, 144, 160, 144, 160, 144, 400, 144};
    t55_frame_t f;
    uint32_t passed = 0;

    CHECK(t55_read_frame(1, 1, &f) && t55_segments(&f) == 13, "11 0 001");
    for (uint32_t i = 0; i < 13; i++)
        CHECK(t55_segment_us(&f, i) == want[i], "segment %u: %u", i, t55_segment_us(&f, i));
    for (uint32_t page = 0; page < 8; page++) {
        for (uint32_t block = 0; block < 64; block++) {
            bool ok = (page == 0 && block <= 7) || (page == 1 && (block == 1 || block == 2));
            CHECK(t55_read_frame(page, block, &f) == ok, "page %u block %u", page, block);
            fresh();
            t55_tag(32, config(32));
            plat_lf_on(125);
            fake_now += 10;
            CHECK(plat_lf_read(page, block) == ok && fake_lf_commands == ok, "read %u %u", page, block);
            plat_lf_off();
            CHECK(!fake_violations, "frame %u %u", page, block);
            passed += ok;
        }
    }
    CHECK(passed == 10, "%u frames", passed);
}

#define CAPTURE_MAX 1200u

/* the edges measured on a unit, as plat_lf_edges() would give them */
static uint32_t capture(uint16_t *e)
{
    char path[1024], *name;
    uint32_t n = 0;

    snprintf(path, sizeof path, "%s", __FILE__);
    name = strstr(path, "read_t55_test.c");
    snprintf(name, sizeof path - (size_t)(name - path), "../data/t5577_page1_block1.txt");
    FILE *f = fopen(path, "r");
    CHECK(f, "%s", path);
    if (!f)
        return 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#')
            continue;
        for (char *p = strtok(line, " \r\n"); p && n < CAPTURE_MAX; p = strtok(NULL, " \r\n"))
            e[n++] = (uint16_t)(strtoul(p + 1, NULL, 10) | (*p == 'H' ? LF_HIGH : 0));
    }
    fclose(f);
    return n;
}

/* the edges from `from` on, the first timed from the end of the command; true when a word came */
static bool decode_edges(t55_rx_t *r, const uint16_t *e, uint32_t n, uint32_t from, bool invert, uint32_t jitter,
                         uint32_t *seed, uint32_t *word)
{
    int32_t before = 0, carried = 0; /* how far the last edge was moved */

    for (uint32_t i = 0; i < n; i++) {
        int32_t us = e[i] & ~LF_HIGH, moved = 0;
        if (jitter) {
            *seed = *seed * 1664525u + 1013904223u;
            moved = (int32_t)((*seed >> 16) % (2 * jitter + 1)) - (int32_t)jitter;
        }
        carried += us;
        if (i < from) {
            before = moved;
            continue;
        }
        us = (i == from ? carried : us) + moved - before;
        before = moved;
        if (t55_rx_edge(r, (uint16_t)((us > 1 ? us : 1) | ((e[i] ^ (invert ? LF_HIGH : 0)) & LF_HIGH)), word))
            return true;
    }
    return false;
}

void test_t55_capture(void)
{
    static uint16_t e[CAPTURE_MAX];
    uint32_t n = capture(e), word = 0, seed = 5, got = 0, tried = 0;
    t55_rx_t r;

    CHECK(n > 300, "%u edges", n);
    for (uint32_t invert = 0; invert < 2; invert++) {
        for (uint32_t from = 0; from + 220 < n; from++) {
            t55_rx_id(&r);
            word = 0;
            bool ok = decode_edges(&r, e, n, from, invert, 0, &seed, &word);
            CHECK(ok && word == 0xE0150A20u && r.ref.terminator && r.ref.half == 128 && r.ref.inverted == invert,
                  "from edge %u, %u: %d %08X", from, invert, ok, word);
            if (failures > 10)
                return;
        }
    }
    for (uint32_t round = 0; round < 2000; round++) {
        t55_rx_id(&r);
        word = 0;
        tried++;
        if (decode_edges(&r, e, n, round % 40, round & 1, 25, &seed, &word)) {
            got++;
            CHECK(word == 0xE0150A20u && r.ref.terminator && r.ref.half == 128, "moved, round %u: %08X", round, word);
        }
    }
    CHECK(got == tried, "%u of %u with the edges moved", got, tried);

    /* the same answer placed as a block */
    t55_rx_id(&r);
    CHECK(decode_edges(&r, e, n, 0, false, 0, &seed, &word), "no word");
    t55_ref_t ref = r.ref;
    t55_rx_block(&r, &ref);
    word = 0;
    CHECK(decode_edges(&r, e, n, 7, false, 0, &seed, &word) && word == 0xE0150A20u, "as a block: %08X", word);
}

/* words that start and end with 0 and with 1, behind marks and without */
void test_t55_words(void)
{
    static const uint32_t words[] = {0x00000000u, 0xFFFFFFFFu, 0x12345678u, 0x80000001u, 0x00000001u,
                                     0x80000000u, 0x7FFFFFFEu, 0x55555555u, 0xAAAAAAAAu, 0x40000002u};
    static const uint32_t periods[3] = {64, 32, 16};

    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t k = 0; k < 8; k++) {
            for (uint32_t set = 0; set < 2; set++) {
                char what[50];
                snprintf(what, sizeof what, "words %u, %u periods, %u", set, periods[i], k);
                fresh();
                t55_tag(periods[i], config(periods[i]) | 8);
                fake_tag.inverted = k & 1;
                fake_tag.answer_us = k & 2 ? 250 : 0;
                fake_tag.start_half = k / 2;
                for (uint32_t b = 1; b < 8; b++)
                    fake_tag.page0[b] = words[set * 3 + b - 1];
                if (k & 4) /* it sends one block by itself */
                    fake_tag.page0[0] = (fake_tag.page0[0] & ~0xE0u) | 1u << 5;
                CHECK(run(5000) && memcard()->kind == CARD_T5577, "%s: %d", what, reading_end());
                CHECK(memcard()->t55_known == (0x3FF | T55_TERMINATOR), "%s: known %04X", what,
                      memcard()->t55_known);
                words_right(what);
                ended_well(what);
                if (failures > 10)
                    return;
            }
        }
    }

    /* a factory blank: nothing in use, and its settings */
    fresh();
    t55_tag(32, 0x000880E8u);
    CHECK(run(5000) && memcard()->kind == CARD_T5577, "blank: %d", reading_end());
    const card_t *c = memcard();
    uint32_t unread, used = card_t55_used(c, &unread);
    CHECK(!used && !unread && t55_settings(c->t55[2], true, c->periods, true) == 1, "blank: %u, %u", used, unread);
    CHECK(t55_settings(c->t55[2], true, c->periods, false) == -1, "bit 3 counts");

    /* not asked in vain: seven zero blocks and one mark are still the blank's rhythm */
    fresh();
    t55_tag(32, 0x000880E8u);
    fake_tag.t55_deaf = true;
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_BLANK &&
              fake_lf_commands == 3,
          "rhythm: %u", reading_found_count() ? reading_found(0)->kind : 99);

    /* a command it does not hear, with marks */
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t last = 1; last <= 7; last += 6) {
            for (uint32_t at = 1; at <= 10; at++) {
                char what[50];
                snprintf(what, sizeof what, "marks, %u periods, last %u, missed %u", periods[i], last, at);
                fresh();
                t55_tag(periods[i], ((config(periods[i]) | 8) & ~0xE0u) | last << 5);
                for (uint32_t b = 1; b < 8; b++)
                    fake_tag.page0[b] = 0x01020304u * b + 0x80000000u;
                fake_tag.miss = at;
                CHECK(run(5000) && memcard()->kind == CARD_T5577, "%s: %d", what, reading_end());
                words_right(what);
                if (failures > 10)
                    return;
            }
        }
    }

    /* lf read says terminator, and what repeats if it is not the production data */
    unit();
    t55_tag(32, 0x000880E8u);
    SAYS("lf read 1 1", "word E0158A46 periods 32");
    CHECK(strstr(out, ", terminator\r\nok"), "%s", out);
    SAYS("lf read 0 5", "word 00000000 periods 32");
    fake_tag.page1[1] = 0x12345678u;
    SAYS("lf read 1 1", "heard 12345678 periods 32 upright, terminator\r\nok");
    fake_tag.page0[0] = config(32);
    SAYS("lf read 1 1", "heard "); /* from any start: nothing shows where it is */
    CHECK(!strstr(out, "terminator"), "%s", out);
    CHECK(fake_all_off() && !fake_violations, "after lf read");
}

void test_t55(void)
{
    static const uint32_t periods[5] = {64, 32, 16, 40, 50};
    static const uint32_t delays[5] = {0, 250, 1096, 3000, 7000};
    uint32_t seed = 77, longest = 0;

    /* blank tags at the five rates, either polarity, any delay, random data blocks */
    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t k = 0; k < 40; k++) {
            char what[40];
            snprintf(what, sizeof what, "%u periods, round %u", periods[i], k);
            fresh();
            t55_tag(periods[i], config(periods[i]));
            fake_tag.inverted = k & 1;
            fake_tag.answer_us = delays[k % 5];
            fake_tag.start_half = k % 7;
            if (k & 2)
                fake_tag.page0[0] |= 8;
            if (k >= 20) /* data in the blocks */
                for (uint32_t b = 1; b < 8; b++) {
                    random_uid(&seed, (uint8_t *)&fake_tag.page0[b], 4);
                }
            if (k >= 30) { /* it sends one block only */
                fake_tag.page0[0] = (fake_tag.page0[0] & ~0xE0u) | 1u << 5;
                fake_tag.page0[1] = 0;
            }
            CHECK(detect(WHERE_ALL) && reading_end() == END_FOUND && reading_found_count() == 1 &&
                      reading_found(0)->kind == FOUND_T5577,
                  "%s: detect %d, kind %d", what, reading_end(), reading_found_count() ? reading_found(0)->kind : -1);
            CHECK(fake_lf_commands == 1, "%s: %u commands", what, fake_lf_commands);
            CHECK(reading_read_found(fake_now, 0) && finish_within(4000), "%s: no end", what);
            const card_t *c = memcard();
            CHECK(reading_end() == END_CARD && c->kind == CARD_T5577 && c->periods == periods[i] &&
                      c->t55_known == (0x3FF | (fake_tag.page0[0] & 8 ? T55_TERMINATOR : 0)),
                  "%s: end %d, known %03X", what, reading_end(), c->t55_known);
            words_right(what);
            ended_well(what);
            if (failures > 10)
                return;
        }
    }

    /* a whole read of each rate */
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t t;
        fresh();
        t55_tag(periods[i], config(periods[i]));
        t = fake_now;
        CHECK(run(4000) && memcard()->kind == CARD_T5577, "read");
        longest = fake_now - t > longest ? fake_now - t : longest;
        bool played;
        CHECK(!strcmp(sound_last(&t, &played), "good"), "sound");
    }
    /* the asking alone: against a tag that has said it itself, which is not asked */
    uint32_t most = 0;
    for (uint32_t mark = 0; mark <= 8; mark += 8) {
        uint32_t took[2];
        for (uint32_t k = 0; k < 2; k++) {
            fresh();
            t55_tag(64, ((config(64) | mark) & ~0xE0u) | 1u << 5);
            fake_tag.page0[1] = k ? ID1 : 0x12345678u;
            fake_tag.t55_deaf = true;
            uint32_t start = fake_now;
            reading_detect(fake_now, WHERE_LF);
            CHECK(finish_within(3000) && fake_lf_commands == (k ? 0u : 3u), "asked %u times", fake_lf_commands);
            took[k] = fake_now - start;
        }
        CHECK(took[0] - took[1] <= 300, "DETECT grows by %u ms, mark %u", took[0] - took[1], mark);
        most = took[0] - took[1] > most ? took[0] - took[1] : most;
    }
    printf("  read: T5577: DETECT grows by at most %u ms, a whole read takes %u ms\n", most, longest);

    /* asked, and no T5577 comes of it */
    static const char *const names[] = {"password", "deaf", "no production data", "another maker", "no T5577"};
    for (uint32_t k = 0; k < 5; k++) {
        fresh();
        t55_tag(32, config(32));
        fake_tag.t55_password = k == 0;
        fake_tag.t55_deaf = k == 1;
        if (k == 2)
            fake_tag.page1[1] = fake_tag.page1[2] = 0;
        if (k == 3)
            fake_tag.page1[1] = 0xE0AA8A46u;
        if (k == 4)
            blank_tag(1);
        CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_BLANK &&
                  fake_lf_commands == 3,
              "%s: %u, %u commands", names[k], reading_found_count(), fake_lf_commands);
        CHECK(run(4000) && reading_end() == END_BLANK && memcard()->kind == CARD_NONE, "%s: read %d", names[k],
              reading_end());
        ended_well(names[k]);
    }

    /* never a gap: a number, one that holds E0 15, noise, nothing, the front only */
    for (uint32_t k = 0; k < 6; k++) {
        fresh();
        fake_tag = (fake_tag_t){.present = k < 3, .periods = k == 2 ? 32 : 64, .at125 = true, .late_us = 22};
        memcpy(fake_tag.id, id1, 5);
        if (k == 1)
            memcpy(fake_tag.id, "\xE0\x15\xE0\x15\xE0", 5);
        if (k == 2)
            memcpy(fake_tag.id, "\x0E\x01\x5E\x01\x5A", 5);
        fake_tag.noise_only = k == 4;
        if (k == 5) {
            t55_tag(32, config(32));
        }
        CHECK(detect(k == 5 ? WHERE_FRONT : WHERE_ALL), "no end");
        CHECK(run(4000) || k == 5, "no end");
        if (k < 3)
            CHECK(memcard()->kind == CARD_EM4100 && !memcmp(memcard()->em_id, fake_tag.id, 5),
                  "number %u", k);
        CHECK(!fake_lf_commands || k == 5, "case %u: %u commands", k, fake_lf_commands);
    }

    /* it says E0 15 .. by itself, over and over: not an answer, and it is not asked */
    fresh();
    t55_tag(32, (config(32) & ~0xE0u) | 1u << 5);
    fake_tag.page0[1] = ID1;
    fake_tag.t55_deaf = true;
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_GID &&
              !fake_lf_commands,
          "says it by itself: %u, %u commands", reading_found_count() ? reading_found(0)->kind : 99,
          fake_lf_commands);
    /* goes on sending other data when asked */
    fresh();
    t55_tag(32, (config(32) & ~0xE0u) | 2u << 5);
    fake_tag.page0[1] = 0x12345678;
    fake_tag.page0[2] = 0x9ABCDEF0;
    fake_tag.t55_deaf = true;
    CHECK(detect(WHERE_ALL) && reading_found_count() == 1 && reading_found(0)->kind == FOUND_GID &&
              fake_lf_commands == 3,
          "goes on: %u", fake_lf_commands);

    /* settings changed; settings that do not fit what was received */
    for (uint32_t k = 0; k < 2; k++) {
        fresh();
        t55_tag(32, k ? config(64) : config(32) | 0x200);
        fake_tag.page0[1] = 0x12345678;
        CHECK(run(4000) && memcard()->kind == CARD_T5577, "changed %u: %d", k, reading_end());
        const card_t *c = memcard();
        uint32_t unread;
        CHECK(t55_settings(c->t55[2], c->t55_known >> 2 & 1, c->periods, false) == (k ? -1 : 0), "settings %u", k);
        CHECK(card_t55_used(c, &unread) == 1 && !unread, "used");
        words_right("changed");
    }

    /* a command it did not hear, and taken away at every step: nothing is made up */
    for (uint32_t filled = 0; filled < 2; filled++) {
        for (uint32_t at = 1; at <= 12; at++) {
            for (uint32_t gone = 0; gone < 2; gone++) {
                char what[40];
                snprintf(what, sizeof what, "%s at command %u, data %u", gone ? "gone" : "missed", at, filled);
                fresh();
                t55_tag(32, config(32));
                if (filled)
                    for (uint32_t b = 1; b < 8; b++)
                        fake_tag.page0[b] = 0x01020304u * b + 0x80000000u;
                if (gone)
                    fake_tag.gone_after = at;
                else
                    fake_tag.miss = at;
                CHECK(run(4000), "%s: no end", what);
                if (memcard()->kind == CARD_T5577)
                    words_right(what);
                else if (filled) /* what was heard before the question is told as GID or SID */
                    CHECK(gone && at == 1 && card_is_id(memcard()), "%s: %d", what, reading_end());
                else
                    CHECK(gone && at == 1 && reading_end() == END_BLANK, "%s: %d", what, reading_end());
                ended_well(what);
            }
        }
    }

    /* it sends one block by itself, and misses a command: that block is not another one */
    static const uint32_t after[4] = {0, 250, 1096, 3000};
    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t d = 0; d < 4; d++) {
            for (uint32_t at = 2; at <= 10; at++) {
                char what[60];
                snprintf(what, sizeof what, "one block, %u periods, delay %u, missed %u", periods[i], after[d], at);
                fresh();
                t55_tag(periods[i], (config(periods[i]) & ~0xE0u) | 1u << 5);
                for (uint32_t b = 1; b < 8; b++)
                    fake_tag.page0[b] = 0x01020304u * b + 0x80000000u;
                fake_tag.answer_us = after[d];
                fake_tag.miss = at;
                CHECK(run(4000) && memcard()->kind == CARD_T5577, "%s: %d", what, reading_end());
                words_right(what);
                if (failures > 10)
                    return;
            }
        }
    }

    /* cancelled at every moment of the asking */
    for (uint32_t t = 300; t < 1200; t += 3) {
        fresh();
        t55_tag(64, config(64));
        reading_read(fake_now, WHERE_LF);
        for (uint32_t end = fake_now + t; fake_now < end && reading_active();)
            step();
        reading_cancel();
        CHECK(fake_all_off() && !reading_active(), "cancel after %u ms", t);
        for (int i = 0; i < 20; i++)
            step();
        ended_well("cancel");
    }

    /* the chosen one, another one in its place, gone */
    fresh();
    t55_tag(32, config(32));
    CHECK(detect(WHERE_LF) && reading_found_count() == 1, "listed");
    fake_tag.page1[1] = ID1 + 0x100;
    CHECK(reading_read_found(fake_now, 0) && finish_within(4000) && reading_end() == END_NOT_FOUND, "another: %d",
          reading_end());
    fake_tag.page1[1] = ID1;
    fake_tag.t55_deaf = true;
    CHECK(reading_read_found(fake_now, 0) && finish_within(4000) && reading_end() == END_NOT_FOUND, "silent: %d",
          reading_end());
    fake_tag.present = false;
    CHECK(reading_read_found(fake_now, 0) && finish_within(4000) && reading_end() == END_NOT_FOUND, "gone: %d",
          reading_end());

    /* commands */
    unit();
    SAYS("lf read 1 3", "error lf read");
    SAYS("lf read 0 8", "error lf read");
    SAYS("lf read 2 1", "error lf read");
    SAYS("lf read 0", "error lf read");
    SAYS("lf write 0 0", "error lf read");
    CHECK(!fake_lf_commands, "nothing was sent");
    SAYS("lf read 1 1", "no answer\r\nok");
    t55_tag(32, config(32));
    SAYS("lf read 1 1", "word E0158A46 periods 32");
    CHECK(strstr(out, "bit at ") && strstr(out, "first edge ") && strstr(out, "\r\nok\r\n"), "%s", out);
    fake_tag.page0[3] = 0xCAFE0001;
    SAYS("lf read 0 3", "word CAFE0001 periods 32");
    CHECK(fake_all_off() && !fake_violations, "after lf read");
    SAYS("detect", "ok");
    app_ms(2000);
    SAYS("found", "pass found\r\n1 T5577 back\r\nok");
    SAYS("read 1", "ok");
    app_ms(3000);
    SAYS("card", "state done\r\ntype T5577\r\nperiods 32\r\nsettings factory 000880E0\r\n"
                 "blocks in use 1 of 7\r\nmaker 15 Atmel\r\ntype 17 revision 2\r\nyear 4 quarter 1\r\n");
    CHECK(strstr(out, "\r\nlot 10691 wafer ") &&
              strstr(out, "page0 000880E0 00000000 00000000 CAFE0001 00000000 00000000 00000000 00000000\r\n") &&
              strstr(out, "changed no"),
          "%s", out);
    SAYS("save", "error no drive"); /* files: cards/ */
    SAYS("edit uid 01020304", "error a T5577 cannot be edited yet");
    SAYS("card keys", "error no Mifare Classic card");
    SAYS("card data", "error no Mifare Classic card");
    SAYS("edit new 1k", "ok");
}

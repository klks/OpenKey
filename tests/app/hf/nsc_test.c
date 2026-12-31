/* SPDX-License-Identifier: MIT */
/* NSC and NSCK against the values of docs/spec/nsck.md and the model of fake_nsc.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cardfile.h"
#include "cmd.h"
#include "edit.h"
#include "fake.h"
#include "fake_nsc.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_text.h"
#include "iso14443a.h"
#include "memcard.h"
#include "nsc.h"
#include "reading.h"
#include "write.h"

int nsc_suite(void);

static long checks, failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            if (failures++ < 30) {                          \
                printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                printf(__VA_ARGS__);                        \
                printf("\n");                               \
            }                                               \
        }                                                   \
    } while (0)

static const struct {
    uint8_t uid[7], id[5], frame[8], first[4], second[4];
    uint32_t longs;
} values[] = {
    {{0x1D, 0x94, 0xCE, 0x25, 0x84, 0, 0}, {0x58, 0, 0, 0, 0}, {0x5A, 0x69, 0x58, 0, 0, 0, 0, 0xB9},
     {0x8A, 0xBC, 0xDF, 0xC1}, {0x57, 0xAA, 0x84, 0xDD}, 22},
    {{0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, {0x12, 0x34, 0x56, 0x78, 0x90},
     {0x5A, 0x69, 0x12, 0x34, 0x56, 0x78, 0x90, 0xCD}, {0x8D, 0xB0, 0xC0, 0xE3}, {0xFC, 0xB4, 0x1C, 0x2C}, 38},
    {{0x04, 0x99, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5}, {0x00, 0xA5, 0xF0, 0x0F, 0xC3},
     {0x5A, 0x69, 0x00, 0xA5, 0xF0, 0x0F, 0xC3, 0x60}, {0x3D, 0xC8, 0x53, 0xF3}, {0xAE, 0x40, 0x29, 0x09}, 26},
    {{0x04, 0x7F, 0x00, 0xFF, 0x10, 0xEF, 0x80}, {0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
     {0x5A, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x2B}, {0x49, 0xF5, 0x97, 0xE4}, {0x44, 0xD5, 0xEA, 0xA4}, 18},
    {{0x04, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {0x5A, 0x69, 0, 0, 0, 0, 0, 0x3A},
     {0xBE, 0xF4, 0x87, 0xE4}, {0xBB, 0xAA, 0x15, 0xCA}, 16},
};

/* the row of case 1: L long, s short, from the middle of bit 63 of the frame before */
static const char *const row = "LLLLssLLL" "ssLssLLLssL" "LLLLssLssss" "ssssssssssssssss" "ssssssssssssssss"
                               "ssssssssssssssss" "ssssssssssssssss" "LLLssssLssL";

static void test_values(void)
{
    CHECK(nsc_crc((const uint8_t *)"123456789", 9) == 0x7C, "CRC check value");
    for (uint32_t i = 0; i < sizeof values / sizeof values[0]; i++) {
        uint8_t f[8], s[8];
        nsc_frame(values[i].id, f);
        CHECK(!memcmp(f, values[i].frame, 8), "%u: frame", i);
        nsc_scramble(f, values[i].uid, s);
        CHECK(!memcmp(s, values[i].first, 4) && !memcmp(s + 4, values[i].second, 4), "%u: scramble", i);
        uint32_t longs = 0;
        for (uint32_t k = 0; k < 64; k++)
            longs += ((f[k / 8] >> (7 - k % 8)) ^ (f[(k + 1) % 64 / 8] >> (7 - (k + 1) % 8))) & 1;
        CHECK(longs == values[i].longs, "%u: %u long", i, (unsigned)longs);
    }
}

static void test_decode(void)
{
    uint32_t n = (uint32_t)strlen(row);
    static uint16_t at[1000];
    uint8_t got[8];

    CHECK(n == 22 + 84, "row of %u", (unsigned)n);
    /* from any start, with and without the other edge first; the counter wraps */
    for (uint32_t start = 0; start < n; start++) {
        uint32_t t = 65000u + start;
        for (uint32_t i = 0; i < 3 * n; i++) {
            at[i] = (uint16_t)t;
            t += (row[(start + i) % n] == 'L' ? 396u : 198u) + (i % 5) * 4u - 8u;
        }
        CHECK(nsc_decode(at, 3 * n, got) && !memcmp(got, values[0].frame, 8), "from %u", (unsigned)start);
    }
    CHECK(!nsc_decode(at, n / 2, got), "half a frame");
    for (uint32_t i = 0; i < 400; i++)
        at[i] = (uint16_t)(i * 198u);
    CHECK(!nsc_decode(at, 400, got), "only short distances");
    for (uint32_t i = 0; i < 400; i++)
        at[i] = (uint16_t)(i * 900u);
    CHECK(!nsc_decode(at, 400, got), "no signal");
    CHECK(!nsc_decode(at, 0, got) && !nsc_decode(at, 1, got), "no edges");
}

static void fresh(void)
{
    write_kill();
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
}

static bool finish(void)
{
    for (uint32_t i = 0; i < 30000 && reading_active(); i++)
        reading_step(++fake_now);
    return !reading_active();
}

static void quiet(const char *what)
{
    CHECK(fake_all_off(), "%s: something is left on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static const uint8_t the_id[5] = {0x12, 0x34, 0x56, 0x78, 0x90};

static void test_read(void)
{
    fresh();
    fake_nsc_card(the_id);
    reading_detect(fake_now, WHERE_ALL);
    CHECK(finish() && reading_found_count() == 1, "detect: %u", (unsigned)reading_found_count());
    const read_found_t *f = reading_found(0);
    char type[24], id[2 * ISO_UID_MAX + 1];
    reading_describe(f, type, sizeof type, id);
    CHECK(f->kind == FOUND_NSC && !f->side && !strcmp(type, "NSC") && !strcmp(id, "1234567890"), "%s %s", type, id);
    quiet("detect");
    CHECK(reading_read_found(fake_now, 0) && finish(), "read found");
    const card_t *c = memcard();
    CHECK(c->kind == CARD_NSC && !memcmp(c->em_id, the_id, 5), "read found: kind %d", c->kind);
    quiet("read found");

    for (uint32_t where = 0; where < 2; where++) {
        fresh();
        fake_nsc_card(the_id);
        reading_read(fake_now, where ? WHERE_BACK : WHERE_ALL);
        CHECK(finish() && memcard()->kind == CARD_NSC && reading_end() == END_CARD, "read %u", where);
        CHECK(!fake_writes, "read writes");
        quiet("read");
    }
    fresh();
    fake_nsc_card(the_id);
    reading_read(fake_now, WHERE_FRONT);
    CHECK(finish() && !fake_nsc.captures && memcard()->kind == CARD_NONE, "front: listened");

    fresh();
    fake_nsc.noise = true;
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->kind == CARD_NONE && reading_end() == END_NOTHING, "noise");
    quiet("noise");

    fresh();
    fake_nsc_card(the_id);
    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 100 && !fake_nsc.captures; i++)
        reading_step(++fake_now);
    while (reading_active() && !fake_nsc.captures)
        reading_step(++fake_now);
    reading_cancel();
    quiet("cancel while listening");
}

/* Mifare and NTAG reads do not listen */
static void test_others(void)
{
    for (uint32_t side = 0; side < 2; side++) {
        fresh();
        fake_classic(16, side, 4);
        reading_read(fake_now, WHERE_ALL);
        CHECK(finish() && memcard()->kind == CARD_CLASSIC && !fake_nsc.captures, "Mifare read on %u", side);
        quiet("Mifare read");
    }
    fresh();
    fake_classic(16, 0, 4);
    reading_detect(fake_now, WHERE_ALL);
    CHECK(finish() && reading_found_count() == 1 && !fake_nsc.captures, "Mifare detect");
    /* a card on the front, an NSC card on the back: both */
    fresh();
    fake_classic(16, 1, 4);
    fake_nsc_card(the_id);
    reading_detect(fake_now, WHERE_ALL);
    CHECK(finish() && reading_found_count() == 2 && reading_found(1)->kind == FOUND_NSC, "both: %u",
          (unsigned)reading_found_count());
    quiet("both");
}

/* a DETECT whose main loop takes `slow` ms a round once it listens; returns the ms */
static uint32_t detect_slow(read_where_t where, uint32_t slow)
{
    uint32_t from = fake_now;

    reading_detect(fake_now, where);
    for (uint32_t i = 0; i < 30000 && reading_active(); i++)
        reading_step(fake_now += fake_nsc.captures ? slow : 1u);
    CHECK(!reading_active(), "no end");
    return fake_now - from;
}

static bool is_nsc(void)
{
    return reading_found_count() == 1 && reading_found(0)->kind == FOUND_NSC && !memcmp(reading_found(0)->em_id, the_id, 5);
}

/* an NSC card whose signal makes REQA collide */
static void test_jams(void)
{
    /* rounds longer than the window */
    for (uint32_t slow = 1; slow <= 130; slow += 3) {
        fresh();
        fake_nsc_card(the_id);
        fake_nsc.jams = true;
        detect_slow(WHERE_BACK, slow);
        CHECK(is_nsc(), "%u ms a round: %u found", (unsigned)slow, (unsigned)reading_found_count());
        quiet("slow");
    }
    /* the frame missed for a while, also for more than one whole window */
    for (uint32_t faint = 0; faint <= 60; faint++) {
        fresh();
        fake_nsc_card(the_id);
        fake_nsc.jams = true;
        fake_nsc.faint = faint;
        detect_slow(WHERE_ALL, 1);
        CHECK(is_nsc(), "%u captures missed: %u found", (unsigned)faint, (unsigned)reading_found_count());
        quiet("faint");
    }
    fresh();
    fake_nsc_card(the_id);
    fake_nsc.jams = true;
    fake_nsc.faint = 50;
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->kind == CARD_NSC, "read: kind %d", memcard()->kind);
    quiet("faint read");

    /* cards that cannot be told apart and send no frame: still several, after two listenings */
    fresh();
    fake_nsc.jams = true;
    uint32_t took = detect_slow(WHERE_BACK, 1);
    CHECK(reading_found_count() == 1 && reading_found(0)->kind == FOUND_SEVERAL, "jam: %u", (unsigned)reading_found_count());
    printf("  nsc: cards that collide, no signal: DETECT of the back %u ms\n", (unsigned)took);
    CHECK(took >= 2 * NSC_BLANK_MS && took < 400, "jam: %u ms, %u captures", (unsigned)took, (unsigned)fake_nsc.captures);
    quiet("jam");

    /* two Mifare cards are told apart: no listening */
    fresh();
    fake_classic(16, 0, 4);
    fake_others[0] = (fake_other_t){.present = true, .side = 0, .uid = {9, 8, 7, 6}, .uid_len = 4, .atqa = {4, 0}, .sak = 8};
    detect_slow(WHERE_BACK, 1);
    CHECK(reading_found_count() == 2 && reading_found(0)->kind == FOUND_CARD && reading_found(1)->kind == FOUND_CARD &&
              !fake_nsc.captures,
          "two Mifare: %u", (unsigned)reading_found_count());
    quiet("two Mifare");
}

static void test_files_and_edit(void)
{
    static card_t c, back;
    static cardfile_t p;
    char line[CARDFILE_LINE];
    static char file[400];
    size_t n = 0;

    memset(&c, 0, sizeof c);
    edit_new(&c, NEW_NSC);
    CHECK(c.kind == CARD_NSC, "new");
    CHECK(!edit_id(&c, the_id) && !memcmp(c.em_id, the_id, 5), "edit");
    CHECK(!strcmp(TX(cardfile_ext(&c)), ".nfc"), "extension %s", cardfile_ext(&c));
    for (uint32_t i = 0, len; (len = cardfile_line(&c, i, line)) != 0; i++) {
        memcpy(file + n, line, len);
        n += len;
    }
    file[n] = 0;
    CHECK(strstr(file, "Filetype: OpenKey NSC") && strstr(file, "ID: 12 34 56 78 90"), "%s", file);
    cardfile_begin(&p, &back, FILE_NFC);
    CHECK(cardfile_feed(&p, (const uint8_t *)file, (uint32_t)n), "feed");
    const char *why = cardfile_end(&p);
    CHECK(!why && back.kind == CARD_NSC && !memcmp(back.em_id, the_id, 5), "load: %s", why ? why : "");
    CHECK(cardfile_peek((const uint8_t *)file, (uint32_t)n, FILE_NFC) == CARDFILE_NSC, "peek");
    static const char *const bad[] = {"Filetype: OpenKey NSC\nVersion: 1\n", "Filetype: OpenKey NSC\nVersion: 1\nID: 12 34\n",
                                      "Filetype: OpenKey NSC\nVersion: 2\nID: 12 34 56 78 90\n"};
    for (uint32_t i = 0; i < 3; i++) {
        cardfile_begin(&p, &back, FILE_NFC);
        cardfile_feed(&p, (const uint8_t *)bad[i], (uint32_t)strlen(bad[i]));
        CHECK(cardfile_end(&p) != NULL, "bad file %u", i);
    }
}

/* ---- writing ---- */

static char said[1000];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s\n", red ? "!" : "", s);
}

static const char *lines(void)
{
    said[0] = 0;
    write_lines(collect, NULL);
    return said;
}

static void memory(const uint8_t id[5])
{
    static card_t c;

    memset(&c, 0, sizeof c);
    c.kind = CARD_NSC;
    memcpy(c.em_id, id, 5);
    memcard_set(&c);
}

static bool settle(void)
{
    for (uint32_t i = 0; i < 100000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++)
        write_step(++fake_now);
    return write_state() != WRITE_LOOKING && write_state() != WRITE_WRITING;
}

static void look(void)
{
    const char *why = write_look(fake_now);

    CHECK(!why && settle(), "look: %s", why ? why : "no end");
}

static void blank_with(const uint8_t uid[7], const uint8_t id[5], uint32_t side)
{
    fresh();
    fake_nsck(side, uid);
    memory(id);
    fake_may_write = true;
}

static void test_write(void)
{
    for (uint32_t i = 0; i < sizeof values / sizeof values[0]; i++) {
        blank_with(values[i].uid, values[i].id, 0);
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%u: look\n%s", i, lines());
        CHECK(strstr(lines(), "NSCK blank, back") && strstr(lines(), "written once"), "%s", lines());
        quiet("look");
        CHECK(!write_go(fake_now, NULL) && settle(), "%u: go", i);
        CHECK(write_result() == WRITE_COMPLETE && strstr(lines(), "Copy complete."), "%u: %d\n%s", i,
              write_result(), lines());
        CHECK(!memcmp(fake_nsc.data, values[i].first, 4) && !memcmp(fake_nsc.data + 4, values[i].second, 4) &&
                  !memcmp(fake_nsc.frame, values[i].frame, 8) && fake_writes == 2,
              "%u: what was sent, %u writes", i, (unsigned)fake_writes);
        quiet("write");
        /* and the lock is closed again */
        static const uint8_t d[4];
        CHECK(iso_write_nsck(0, 0, d, &(iso_answer_t){0}) == ISO_LOCKED && fake_writes == 2, "the lock is open");
        /* the written blank is no blank */
        look();
        CHECK(write_state() == WRITE_READY && !write_allowed() && strstr(lines(), "cannot be written") &&
                  strstr(lines(), "has the ID in memory"),
              "written: %s", lines());
        CHECK(write_go(fake_now, NULL) != NULL && fake_writes == 2, "written again");
        quiet("written");
    }
}

static const char *say(const char *line);

static void refused(const char *what, const char *line)
{
    look();
    CHECK(!write_allowed() && strstr(lines(), line), "%s: %s", what, lines());
    CHECK(write_go(fake_now, NULL) != NULL, "%s: started", what);
    settle();
    CHECK(!fake_writes, "%s: written", what);
    quiet(what);
}

static void test_refusals(void)
{
    const uint8_t *uid = values[1].uid;

    blank_with(uid, the_id, 1);
    refused("front", "!Put the blank on the back.");

    fresh();
    memory(the_id);
    fake_classic(16, 0, 4);
    refused("Mifare", "Not an NSCK");

    blank_with(uid, the_id, 0);
    fake_nsc.ats[4] = 3;
    refused("other ATS", "ATS 05 72 F7 60 03");

    /* longer than the public one: all of it is shown */
    blank_with(uid, the_id, 0);
    static const uint8_t longer[20] = {0x14, 0x78, 0x80, 0x90, 0x02, 0x20, 0x90, 0, 0, 0,
                                       0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    memcpy(fake_nsc.ats, longer, sizeof longer);
    fake_nsc.ats_len = sizeof longer;
    refused("long ATS", "ATS 14 78 80 90 02 20 90 00\n    00 00 00 00 01 02 03 04\n    05 06 07 08\n");
    say("nsc raw");
    CHECK(strstr(out, "ATS 14 78 80 90 02 20 90 00\r\n") && strstr(out, "05 06 07 08\r\n"), "raw: %s", out);

    /* up to 62 with the check bytes make the 64 of E0 50; 64 still fits the FIFO, more does not */
    static const uint8_t lens[] = {34, 35, 50, 62, 64, 65, 80};
    for (uint32_t i = 0; i < sizeof lens; i++) {
        uint32_t len = lens[i], shown = len < 64 ? len : 64;
        char all[600] = "ATS";
        size_t at = 3;

        blank_with(uid, the_id, 0);
        fake_nsc.ats[0] = (uint8_t)len;
        for (uint32_t k = 1; k < len; k++)
            fake_nsc.ats[k] = (uint8_t)(0x40 + k);
        fake_nsc.ats_len = (uint8_t)len;
        for (uint32_t k = 0; k < shown; k++)
            at += (size_t)snprintf(all + at, sizeof all - at, "%s %02X", k && !(k % 8) ? "\r\n   " : "", fake_nsc.ats[k]);
        snprintf(all + at, sizeof all - at, "\r\n");
        say("nsc raw");
        CHECK(strstr(out, all) && !strstr(out, "RATS failed: error 10") == (len <= 64), "ATS of %u: %s", (unsigned)len, out);
        CHECK(len > 64 || !strstr(out, "RATS failed"), "ATS of %u failed: %s", (unsigned)len, out);
    }

    /* the NSCK's five bytes at the head of a long one are not its ATS */
    blank_with(uid, the_id, 0);
    fake_nsc.ats_len = 40;
    refused("NSCK head", "Only an NSCK blank");

    blank_with(uid, the_id, 0);
    fake_nsc.ats_len = 0;
    refused("silent", "no ATS");
    say("nsc raw");
    CHECK(strstr(out, "no ATS\r\n") && strstr(out, "ok\r\n"), "raw silent: %s", out);

    blank_with(uid, the_id, 0);
    fake_card.sak = 0x28;
    refused("other SAK", "Not an NSCK");

    blank_with(uid, the_id, 0);
    fake_card.atqa[0] = 0x04;
    refused("other ATQA", "Not an NSCK");

    fresh();
    memory(the_id);
    fake_nsc_card(values[0].id);
    refused("NSC card", "An NSC card or a written blank.");

    fresh();
    memory(the_id);
    refused("nothing", "No blank found.");

    blank_with(uid, the_id, 0);
    static const uint8_t other[4] = {0x11, 0x22, 0x33, 0x44};
    fake_add(0, 0, other, 4);
    refused("two cards", "Only the blank, please.");

    /* another blank between look and go */
    blank_with(uid, the_id, 0);
    look();
    fake_card.uid[6] ^= 1;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_NONE && !fake_writes, "swapped: %s", lines());
    quiet("swapped");

    blank_with(uid, the_id, 0);
    look();
    CHECK(write_go(fake_now, "00000000000000") != NULL, "wrong UID");
}

static void written(const char *what, write_result_t want, const char *line)
{
    look();
    CHECK(!write_go(fake_now, NULL) && settle(), "%s: go", what);
    CHECK(write_result() == want && strstr(lines(), line), "%s: %d\n%s", what, write_result(), lines());
    quiet(what);
}

static void test_faults(void)
{
    const uint8_t *uid = values[1].uid;

    /* one answer not heard: both again, the field on */
    blank_with(uid, the_id, 0);
    fake_nsc.mute = 1;
    written("one mute", WRITE_COMPLETE, "Copy complete.");
    CHECK(fake_writes == 4, "one mute: %u writes", (unsigned)fake_writes);

    /* never an answer, nothing taken: still a blank after the check, sent again, at last given up */
    blank_with(uid, the_id, 0);
    fake_nsc.mute = 1000;
    written("mute", WRITE_UNFINISHED, "the blank holds other data");
    CHECK(fake_writes == 18, "mute: %u writes", (unsigned)fake_writes);

    /* a wrong answer byte: taken all the same, and it reads back */
    blank_with(uid, the_id, 0);
    fake_nsc.answer = 0x04;
    written("answer", WRITE_COMPLETE, "Copy complete.");

    /* taken, the answer lost: read back, not sent again */
    blank_with(uid, the_id, 0);
    fake_nsc.lose = 2;
    written("lost answers", WRITE_COMPLETE, "Copy complete.");
    CHECK(fake_writes == 2, "lost answers: %u writes", (unsigned)fake_writes);

    /* taken away at every exchange of the write: never "complete" unless it reads back */
    for (int after = 0; after < 40; after++) {
        for (int late = 0; late < 2; late++) {
            blank_with(uid, the_id, 0);
            look();
            fake_remove_after = after;
            fake_remove_late = late;
            CHECK(!write_go(fake_now, NULL) && settle(), "removed at %d: no end", after);
            bool holds = fake_nsc.written && !memcmp(fake_nsc.frame + 2, the_id, 5);
            CHECK(write_result() != WRITE_COMPLETE || (holds && fake_card.present), "removed at %d/%d: complete", after, late);
            if (!fake_card.present) /* gone after the read-back: stored, never "Copy complete" */
                CHECK(write_result() != WRITE_COMPLETE || strstr(lines(), "Frame stored."), "removed at %d/%d", after, late);
            CHECK(fake_all_off() && !fake_violations, "removed at %d/%d: %u violations", after, late,
                  (unsigned)fake_violations);
        }
    }

    /* and put back */
    for (int after = 0; after < 8; after++) {
        blank_with(uid, the_id, 0);
        look();
        fake_remove_after = after;
        fake_return_ms = 500;
        CHECK(!write_go(fake_now, NULL) && settle(), "back at %d: no end", after);
        CHECK(!fake_violations && fake_all_off(), "back at %d", after);
    }

    /* stop before anything is sent */
    blank_with(uid, the_id, 0);
    look();
    CHECK(!write_go(fake_now, NULL), "go");
    write_stop();
    CHECK(settle() && write_result() == WRITE_NONE && !fake_writes, "stop: %s", lines());
    quiet("stop");

    /* left in the middle */
    for (uint32_t steps = 1; steps < 400; steps += 7) {
        blank_with(uid, the_id, 0);
        look();
        write_go(fake_now, NULL);
        for (uint32_t i = 0; i < steps; i++)
            write_step(++fake_now);
        write_abort();
        settle(); /* a pair under way is finished */
        CHECK(fake_all_off() && !fake_violations, "left after %u", (unsigned)steps);
    }

    /* the card in memory changes */
    blank_with(uid, the_id, 0);
    look();
    memory(values[0].id);
    CHECK(write_go(fake_now, NULL) != NULL && !fake_writes, "changed card");
}

/* ---- commands ---- */

static const char *say(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; i < 30000 && cmd_busy(); i++) {
        reading_step(++fake_now);
        write_step(fake_now);
        cmd_step();
    }
    return out;
}

#define SAYS(line, part) CHECK(strstr(say(line), part) != NULL, "%s -> %s", line, out)

static bool ends(const char *with)
{
    size_t n = strlen(with);

    return out_len >= n && !strcmp(out + out_len - n, with);
}

/* the answer is complete and the next command is taken */
static void raw_to_its_end(const char *what, const char *part, const char *end)
{
    say("nsc raw");
    CHECK(!cmd_busy() && strstr(out, part) && ends(end), "%s: %s", what, out);
    SAYS("page", "ok\r\n");
    quiet(what);
}

static void test_raw(void)
{
    fresh();
    raw_to_its_end("nothing", "iso none\r\n", "ok\r\n");

    fresh();
    fake_nsc_card(the_id);
    for (uint32_t i = 0; i < 3; i++)
        raw_to_its_end("card", "id 1234567890\r\n", "ok\r\n");

    fresh();
    fake_nsc.noise = true;
    raw_to_its_end("noise", "id none\r\n", "ok\r\n");

    fresh();
    fake_classic(16, 0, 4);
    raw_to_its_end("Mifare", "sak 08", "ok\r\n");

    fresh();
    fake_nsck(0, values[0].uid);
    raw_to_its_end("blank", "ATS 05 72 F7 60 02\r\n", "ok\r\n");

    fresh();
    fake_chip_missing[0] = true;
    raw_to_its_end("no chip", "error", "error the reader does not answer\r\n");

    /* a check that does not get on is ended */
    fresh();
    out_len = 0;
    out[0] = 0;
    for (const char *p = "nsc raw\n"; *p; p++)
        cmd_byte((uint8_t)*p);
    fake_now += 5000;
    reading_step(fake_now);
    cmd_step();
    CHECK(!cmd_busy() && ends("error stopped\r\n"), "limit: %s", out);
    quiet("limit");
}

static void test_commands(void)
{
    fresh();
    SAYS("edit new nsc", "ok");
    SAYS("edit id 1234567890", "ok");
    SAYS("card", "type NSC");
    SAYS("card", "id 1234567890");
    SAYS("card", "decimal3 05666960\r\n");
    SAYS("card", "decimal4 0878082192\r\n");
    SAYS("help", "nsc raw");
    SAYS("nsc", "error nsc raw");

    fresh();
    fake_nsc_card(the_id);
    SAYS("nsc raw", "id 1234567890");
    SAYS("nsc raw", "iso none");
    CHECK(strstr(out, "bits ") && strstr(out, "396"), "raw: %s", out);
    quiet("raw");

    fresh();
    fake_nsck(0, values[0].uid);
    SAYS("nsc raw", "atqa 4400 sak 20");
    CHECK(strstr(out, "ATS 05 72 F7 60 02") && strstr(out, "id none") && !fake_writes, "raw blank: %s", out);
    quiet("raw blank");

    fresh();
    fake_chip_missing[0] = true;
    SAYS("nsc raw", "reader does not answer");
    quiet("raw, no chip");
}

/* ---- a file on the drive ---- */

static void tick(void)
{
    fake_now += 5;
    app_step(fake_now, true);
}

static const char *said_after(const char *line)
{
    out_len = 0;
    out[0] = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    for (uint32_t i = 0; i < 100000 && cmd_busy(); i++) {
        tick();
        cmd_step();
    }
    for (uint32_t i = 0; i < 1000; i++)
        tick();
    return out;
}

static void test_drive(void)
{
    write_abort();
    memset(spi, 0xFF, sizeof spi);
    fake_rf_reset();
    fake_plat_reset();
    fake_usb = false;
    fake_now = 1000;
    app_init();
    app_setup();
    for (uint32_t i = 0; i < 12000; i++)
        tick();
    cmd_init();

    fake_nsc_card(the_id);
    said_after("read");
    CHECK(strstr(said_after("card"), "id 1234567890"), "card: %s", out);
    CHECK(strstr(said_after("save"), "NSC 1234567890.nfc"), "save: %s", out);
    CHECK(strstr(said_after("cards"), "NSC 1234567890.nfc NSC"), "cards: %s", out);
    said_after("edit new nsc ok");
    CHECK(!strncmp(said_after("load NSC 1234567890.nfc ok"), "ok", 2), "load: %s", out);
    CHECK(strstr(said_after("card"), "type NSC") && strstr(out, "id 1234567890"), "loaded: %s", out);
    CHECK(!strncmp(said_after("simulate start"), "ok", 2), "simulate: %s", out);
    for (uint32_t i = 0; i < 100; i++)
        tick();
    CHECK(!strncmp(said_after("simulate stop"), "ok", 2), "stop: %s", out);
    /* as on the unit: a loaded file, a blank that ignores HALT, edges that are no frame */
    fake_nsc_reset();
    fake_nsc.noise = true;
    for (uint8_t how = 1; how <= 2; how++) {
        fake_nsck(0, values[0].uid);
        fake_nsc.no_halt = how;
        CHECK(!strncmp(said_after("load NSC 1234567890.nfc ok"), "ok", 2), "load: %s", out);
        CHECK(!strncmp(said_after("write look"), "ok", 2), "write look: %s", out);
        said_after("write");
        CHECK(strstr(out, "state ready") && strstr(out, "start possible") && strstr(out, "ATS 05 72 F7 60 02"),
              "%u: write: %s", how, out);
    }
    CHECK(!fake_violations, "drive: %u violations", (unsigned)fake_violations);
}

/* a blank that ignores HALT is one card, not several */
static void test_no_halt(void)
{
    const uint8_t *uid = values[1].uid;
    static const uint8_t other[4] = {0x11, 0x22, 0x33, 0x44};

    for (uint8_t how = 1; how <= 3; how++) {
        blank_with(uid, the_id, 0);
        fake_nsc.no_halt = how;
        look();
        CHECK(write_allowed() && strstr(lines(), "ATS 05 72 F7 60 02"), "%u: look: %s", how, lines());
        CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE, "%u: write: %s", how, lines());
        quiet("no halt, write");

        blank_with(uid, the_id, 0);
        fake_nsc.no_halt = how;
        say("nsc raw");
        CHECK((how == 3 || strstr(out, "iso ignores HALT\r\n")) && strstr(out, "iso uid 04112233445566 atqa 4400 sak 20") &&
                  strstr(out, "ATS 05 72 F7 60 02\r\n") && !strstr(out, "several"),
              "%u: raw: %s", how, out);
        quiet("no halt, raw");

        if (how == 3) /* DETECT takes a garbled answer after HALT for more cards */
            goto two;
        blank_with(uid, the_id, 0);
        fake_nsc.no_halt = how;
        reading_detect(fake_now, WHERE_ALL);
        CHECK(finish() && reading_found_count() == 1 && reading_found(0)->kind == FOUND_CARD,
              "%u: detect: %u", how, (unsigned)reading_found_count());
        reading_read(fake_now, WHERE_ALL);
        CHECK(finish() && memcard()->id.uid_len == 7, "%u: read", how);
        quiet("no halt, read");

        /* a second card is still one too many */
    two:
        blank_with(uid, the_id, 0);
        fake_nsc.no_halt = how;
        fake_add(0, 0, other, 4);
        refused("no halt, two cards", "Only the blank, please.");
        CHECK(strstr(lines(), "UID ") && (strstr(lines(), "Also ") || strstr(lines(), "A collision")), "%u: why: %s",
              how, lines());
        say("nsc raw");
        CHECK(strstr(out, "iso several") && strstr(out, "iso uid ") && strstr(out, "ok\r\n"),
              "%u: raw, two: %s", how, out);
        quiet("no halt, two raw");
    }
}

/* a blank that is not heard every time is still found, and written */
static void test_marginal(void)
{
    const uint8_t *uid = values[1].uid;
    static const struct {
        const char *what;
        uint32_t deaf, garbled, rats_lost;
        uint8_t no_halt;
    } how[] = {
        {"misses", 2, 0, 0, 0},          {"misses, long", 4, 0, 0, 0},   {"collides", 0, 1, 0, 0},
        {"collides thrice", 0, 3, 0, 0}, {"no ATS twice", 0, 0, 2, 0},   {"all, no HALT", 1, 1, 1, 1},
        {"all, selected", 1, 1, 1, 2},   {"all, garbled", 1, 1, 1, 3},
    };

    for (uint32_t i = 0; i < sizeof how / sizeof how[0]; i++) {
        for (uint32_t run = 0; run < 3; run++) {
            blank_with(uid, the_id, 0);
            if (run == 1) /* marginal at the writing only */
                look();
            fake_nsc.no_halt = how[i].no_halt;
            fake_nsc.deaf = how[i].deaf;
            fake_nsc.garbled = how[i].garbled;
            fake_nsc.rats_lost = how[i].rats_lost;
            if (run == 0) {
                look();
                CHECK(write_allowed() && strstr(lines(), "ATS 05 72 F7 60 02"), "%s: look: %s", how[i].what, lines());
            } else if (run == 1) {
                CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE, "%s: write: %s",
                      how[i].what, lines());
            } else {
                say("nsc raw");
                CHECK(strstr(out, "ATS 05 72 F7 60 02\r\n") && !strstr(out, "several") && strstr(out, "iso looks "),
                      "%s: raw: %s", how[i].what, out);
            }
            quiet(how[i].what);
        }
    }

    /* a second card that only shows after HALT */
    static const uint8_t other[4] = {0x11, 0x22, 0x33, 0x44};
    blank_with(uid, the_id, 0);
    fake_add(0, 0, other, 4);
    fake_nsc.deaf = 1;
    refused("second card later", "Also 04 11 22 33 44 55 66");

    /* never received well */
    blank_with(uid, the_id, 0);
    fake_nsc.garbled = 1000;
    refused("always garbled", "A collision.");
    blank_with(uid, the_id, 0);
    fake_nsc.deaf = 1000;
    refused("never heard", "No blank found.");
    blank_with(uid, the_id, 0);
    fake_nsc.rats_lost = 1000;
    refused("never an ATS", "no ATS");

    /* gone quiet between the look and the writing: nothing is sent */
    blank_with(uid, the_id, 0);
    look();
    fake_nsc.rats_lost = 1000;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_NONE && !fake_nsc.writes, "no ATS at write: %s",
          lines());
    quiet("no ATS at write");
}

/* the answers are shown, and a check that is received badly goes on */
static void test_answers(void)
{
    const uint8_t *uid = values[1].uid;

    blank_with(uid, the_id, 0);
    look();
    CHECK(!write_go(fake_now, NULL) && settle() && strstr(lines(), "Tries 1\n1: 03 A2, 04 A2\n"), "acked: %s", lines());

    blank_with(uid, the_id, 0);
    fake_nsc.mute = 1;
    look();
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE &&
              strstr(lines(), "Tries 2\n1: 03 no answer, 04 A2\n2: 03 A2, 04 A2\n"),
          "one lost: %s", lines());

    /* refused, and the blank stays one: three sessions of three */
    blank_with(uid, the_id, 0);
    fake_nsc.refuses = true;
    look();
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_UNFINISHED && fake_nsc.writes == 18 &&
              strstr(lines(), "the blank holds other data") && strstr(lines(), "Tries 9\n1: 03 B2, 04 B2\n") &&
              strstr(lines(), "9: 03 B2, 04 B2"),
          "refused: %u %s", (unsigned)fake_nsc.writes, lines());
    quiet("refused");

    /* the check misses and collides: it looks on */
    static const struct {
        uint32_t deaf, garbled;
    } after[] = {{2, 0}, {0, 3}, {0, 7}, {8, 0}};
    for (uint32_t i = 0; i < sizeof after / sizeof after[0]; i++) {
        blank_with(uid, the_id, 0);
        fake_nsc.refuses = true;
        fake_nsc.deaf_after = after[i].deaf;
        fake_nsc.garbled_after = after[i].garbled;
        look();
        CHECK(!write_go(fake_now, NULL) && settle() && strstr(lines(), "the blank holds other data") &&
                  !strstr(lines(), "several"),
              "%u: check: %s", (unsigned)i, lines());
        quiet("marginal check");
    }

    /* never received well after the writes */
    blank_with(uid, the_id, 0);
    fake_nsc.refuses = true;
    fake_nsc.garbled_after = 100000;
    look();
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_UNFINISHED && fake_nsc.writes == 6 &&
              strstr(lines(), "the blank holds other data") && !strstr(lines(), "several"),
          "always badly: %s", lines());
    quiet("always badly");

    /* the written card's signal passes for cards */
    blank_with(uid, the_id, 0);
    fake_nsc.chatter = true;
    look();
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE, "chatter: %s", lines());
    quiet("chatter");
}

/* written, the blank still answers as a card: the signal is heard before anything is said to it */
static void test_keeps(void)
{
    const uint8_t *uid = values[1].uid;

    blank_with(uid, the_id, 0);
    fake_nsc.keeps = true;
    look();
    CHECK(write_allowed(), "look: %s", lines());
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && fake_nsc.writes == 2 &&
              strstr(lines(), "Copy complete."),
          "write: %s", lines());
    quiet("keeps");

    /* and is not written again */
    fake_writes = 0;
    refused("written", "An NSC card or a written blank.");

    for (uint32_t detect = 0; detect < 2; detect++) {
        fake_nsc.addressed = false;
        if (detect)
            reading_detect(fake_now, WHERE_ALL);
        else
            reading_read(fake_now, WHERE_ALL);
        CHECK(finish(), "%u: pass", detect);
        if (detect)
            CHECK(reading_found_count() == 1 && reading_found(0)->kind == FOUND_NSC, "detect: %u",
                  (unsigned)reading_found_count());
        else
            CHECK(memcard()->kind == CARD_NSC && !memcmp(memcard()->em_id, the_id, 5), "read: kind %d",
                  memcard()->kind);
        quiet("keeps, read");
    }

    say("nsc raw");
    CHECK(strstr(out, "id 1234567890\r\n") && strstr(out, "iso uid 04112233445566") && strstr(out, "ok\r\n"), "raw: %s",
          out);
    quiet("keeps, raw");

    /* an NSC card beside the blank would pass for a written one */
    blank_with(uid, the_id, 0);
    fake_nsc_card(the_id);
    refused("card beside", "An NSC card or a written blank.");

    /* a blank not yet written is still read as the card it is, and listened to once */
    blank_with(uid, the_id, 0);
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->id.uid_len == 7 && memcard()->kind != CARD_NSC && fake_nsc.captures, "blank read");
    quiet("blank read");
}

/* measured on the written blank: clean Manchester, 64 bits over and over, no frame of the spec */
static void test_measured(void)
{
    static const uint16_t d[128] = {
        210, 186, 390, 422, 390, 198, 222, 194, 216, 428, 166, 212, 364, 200, 216, 198,
        222, 200, 216, 422, 204, 192, 204, 192, 204, 192, 204, 194, 204, 192, 384, 426,
        198, 200, 198, 198, 198, 198, 198, 198, 384, 198, 218, 204, 218, 420, 204, 192,
        390, 422, 204, 192, 384, 206, 216, 198, 222, 422, 384, 206, 216, 420, 392, 420,
        204, 198, 384, 422, 210, 186, 206, 192, 390, 204, 210, 198, 224, 420, 206, 192,
        384, 204, 216, 198, 224, 422, 204, 192, 384, 428, 204, 192, 384, 204, 216, 200,
        216, 198, 222, 422, 204, 192, 384, 428, 390, 198, 218, 198, 216, 422, 168, 210,
        364, 200, 222, 198, 218, 198, 216, 422, 210, 192, 204, 186, 204, 192, 206, 192,
    };
    uint16_t at[129] = {65000};
    uint8_t frame[NSC_FRAME], bits[16];

    for (uint32_t i = 0; i < 128; i++)
        at[i + 1] = (uint16_t)(at[i] + d[i]);
    CHECK(!nsc_decode(at, 129, frame), "measured: a frame");
    uint32_t n = nsc_bits(at, 129, bits, sizeof bits);
    CHECK(n >= 72 && bits[0] == 0x5C && bits[1] == 0xF0 && bits[2] == 0x20 && bits[7] == 0x9E && bits[8] == 0x5C,
          "measured: %u bits, %02X%02X", (unsigned)n, bits[0], bits[1]);

    static const uint8_t word[8] = {0x5C, 0xF0, 0x20, 0xE4, 0xED, 0x23, 0x9C, 0x9E};
    blank_with(values[1].uid, the_id, 0);
    fake_nsc.written = fake_nsc.keeps = true;
    memcpy(fake_nsc.frame, word, 8);
    say("nsc listen");
    CHECK(strstr(out, "with a frame 0") && strstr(out, "repeats ") && strstr(out, "id none") && !strstr(out, "iso ") &&
              strstr(out, "ok\r\n") && !fake_nsc.addressed,
          "listen: %s", out);
    quiet("listen");
    say("nsc raw 3500");
    CHECK(strstr(out, "repeats ") && strstr(out, "iso uid") && strstr(out, "ok\r\n"), "raw, long: %s", out);
    quiet("raw, long");
    SAYS("nsc listen 0", "tries ");
    SAYS("nsc raw 3501", "at most 3500");
    SAYS("nsc raw x", "at most 3500");

    /* never longer than 2 s without output */
    static const char *const longest[] = {"nsc raw 3500", "nsc listen 3500"};
    for (uint32_t i = 0; i < 2; i++) {
        fresh(); /* no card: it listens to the end */
        out_len = 0;
        out[0] = 0;
        for (const char *p = longest[i]; *p; p++)
            cmd_byte((uint8_t)*p);
        cmd_byte('\n');
        uint32_t said = out_len, at = fake_now, gap = 0;
        while (cmd_busy() && fake_now - at < 10000) {
            reading_step(++fake_now);
            cmd_step();
            if (out_len != said || !cmd_busy()) {
                gap = fake_now - at > gap ? fake_now - at : gap;
                said = out_len;
                at = fake_now;
            }
        }
        CHECK(!cmd_busy() && ends("ok\r\n") && gap <= 2000, "%s: silent for %u ms\n%s", longest[i], (unsigned)gap, out);
    }

    /* nothing is heard before the time without field is over */
    fake_nsc.captures = 0;
    uint32_t from = fake_now;
    CHECK(reading_measure_nsc(fake_now, 3500, true), "start");
    while (reading_checking() && !fake_nsc.captures)
        reading_step(++fake_now);
    CHECK(fake_nsc.captures && fake_now - from >= 3500, "off: %u ms", (unsigned)(fake_now - from));
    while (reading_checking())
        reading_step(++fake_now);
    quiet("off");
}

/* the trace without its times */
static const char *traced(void)
{
    static char s[sizeof fake_trace];
    size_t n = 0;

    for (const char *p = fake_trace; *p;) {
        p = strchr(p, ' ') + 1;
        const char *end = strchr(p, '\n') + 1;
        memcpy(s + n, p, (size_t)(end - p));
        n += (size_t)(end - p);
        p = end;
    }
    s[n] = 0;
    return s;
}

static void traced_from_now(void)
{
    fake_trace[0] = 0;
    fake_tracing = true;
    fake_nsc.captures = 0;
}

#define SELECTION "tx 26 (7 bits)\ntx 9320\ntx 937088041122BF +crc\ntx 9520\ntx 95703344556644 +crc\n"
#define SESSION   "chip on\nsoft reset\nfield on\n" SELECTION
#define SENT      "tx E050 +crc\ntx 54038DB0C0E3 +crc\ntx 5404FCB41C2C +crc\n"
#define CHECKED   SENT "tx 5103 +crc\nchip power-down\n" /* `write go` reads back */

static void tried_blank(void)
{
    blank_with(values[1].uid, the_id, 0);
    fake_nsc.no_halt = 1;
    fake_nsc.stays = true;
}

#define READ_TRIES 2u /* reads of pages 3 and 4 before giving up */

/* every 54 of the trace goes to page 3 or 4 */
static void only_frame_pages(const char *what)
{
    for (const char *p = fake_trace; (p = strstr(p, "tx 54")) != NULL; p++)
        CHECK(!strncmp(p, "tx 5403", 7) || !strncmp(p, "tx 5404", 7), "%s: %.12s", what, p);
}

/* what WRITE does with a blank by what pages 3 and 4 give back */
static void test_read_back(void)
{
    const uint8_t *uid = values[1].uid;
    static const char stored[] = "Frame stored. NSCK-III: not confirmed on a reader.\n";

    /* as an NSCK-III: the pages are stored, no frame is sent, REQA is still answered */
    blank_with(uid, the_id, 0);
    fake_nsc.stays = true;
    look();
    CHECK(write_allowed() && !strstr(lines(), "Holds"), "III, look: %s", lines());
    traced_from_now();
    CHECK(!write_go(fake_now, NULL) && settle(), "III: go");
    fake_tracing = false;
    CHECK(write_result() == WRITE_COMPLETE && strstr(lines(), stored) && !strstr(lines(), "Copy complete") &&
              strstr(lines(), "1: 03 A2, 04 A2") && fake_nsc.writes == 2,
          "III: %d %s", write_result(), lines());
    only_frame_pages("III");
    SAYS("write", "result complete");
    quiet("III");

    /* and the next look: it holds them already */
    fake_nsc.writes = 0;
    look();
    CHECK(!write_allowed() && strstr(lines(), "Holds frame bytes 8D B0 C0 E3 FC B4 1C 2C") &&
              strstr(lines(), "!Already holds this frame.") && !strstr(lines(), "written once"),
          "already: %s", lines());
    CHECK(write_go(fake_now, NULL) != NULL && !fake_nsc.writes, "already: written");
    quiet("already");

    /* other bytes are named and may be written over */
    blank_with(uid, the_id, 0);
    memset(fake_nsc.mem[3], 0x11, 8);
    look();
    CHECK(write_allowed() && strstr(lines(), "Holds frame bytes 11 11 11 11 11 11 11 11"), "other: %s", lines());

    /* it does not store */
    blank_with(uid, the_id, 0);
    fake_nsc.refuses = true;
    memset(fake_nsc.mem[3], 0x11, 8);
    traced_from_now();
    written("refuses", WRITE_UNFINISHED, "!Not finished: the blank holds other data.\nRead 11 11 11 11 11 11 11 11\n");
    fake_tracing = false;
    CHECK(fake_nsc.writes == 18, "refuses: %u writes", (unsigned)fake_nsc.writes);
    only_frame_pages("refuses");

    /* one read lost: asked again; both lost: the next session reads before it sends */
    for (uint32_t lost = 1; lost <= READ_TRIES; lost++) {
        blank_with(uid, the_id, 0);
        fake_nsc.stays = true;
        look();
        fake_nsc.reads = 0;
        fake_nsc.reads_lost = lost;
        CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && strstr(lines(), stored) &&
                  fake_nsc.writes == 2 && fake_nsc.reads == lost + 1,
              "%u lost: %u writes, %u reads, %s", (unsigned)lost, (unsigned)fake_nsc.writes, (unsigned)fake_nsc.reads,
              lines());
        quiet("read lost");
    }

    /* never read: not finished, as before */
    blank_with(uid, the_id, 0);
    fake_nsc.stays = true;
    fake_nsc.reads_lost = 1000;
    written("never read", WRITE_UNFINISHED, "it still answers as a blank");
    CHECK(!strstr(lines(), "Read "), "never read: %s", lines());

    /* the look got no read and it holds the frame: nothing is sent */
    blank_with(uid, the_id, 0);
    memcpy(fake_nsc.mem[3], values[1].first, 4);
    memcpy(fake_nsc.mem[4], values[1].second, 4);
    fake_nsc.reads_lost = READ_TRIES;
    written("late look", WRITE_NONE, "Already holds this frame.");
    CHECK(!fake_nsc.writes, "late look: written");
}

/* `write go` sends the frames of docs/spec/nsck.md section 4 and no others */
static void test_sequence(void)
{
    tried_blank();
    look();
    traced_from_now();
    write_go(fake_now, NULL);
    settle();
    fake_tracing = false;
    CHECK(!strncmp(traced(), SESSION CHECKED, strlen(SESSION CHECKED)), "write go:\n%s", fake_trace);
    only_frame_pages("write go");
}

/* a blank is listened for, then the reader goes on: a stop or a dead chip in between leaves nothing behind */
static void test_resume(void)
{
    static const uint8_t uid[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, front[4] = {0x91, 0x22, 0x33, 0x44};
    uint32_t stops = 0, deaths = 0;

    for (uint32_t t = 1; t < 400; t++) {
        fresh();
        fake_nsck(0, uid);
        reading_read(fake_now, WHERE_BACK);
        for (uint32_t i = 0; i < t && reading_active(); i++)
            reading_step(++fake_now);
        if (!reading_active())
            break;
        reading_stop();
        reading_read(fake_now, WHERE_BACK);
        CHECK(finish() && reading_end() == END_CARD, "stopped at %u: %d", (unsigned)t, reading_end());
        stops++;
    }
    for (uint32_t t = 1; t < 400; t++) {
        fresh();
        fake_nsck(0, uid);
        fake_add(0, 1, front, 4);
        reading_read(fake_now, WHERE_ALL);
        for (uint32_t i = 0; i < t && reading_active(); i++)
            reading_step(++fake_now);
        if (!reading_active())
            break;
        fake_chip_missing[0] = true;
        CHECK(finish() && reading_end() != END_NOTHING, "reader 1 gone at %u: %d", (unsigned)t, reading_end());
        deaths++;
    }
    CHECK(stops > 100 && deaths > 100, "%u stops, %u deaths", (unsigned)stops, (unsigned)deaths);
    write_kill();
}

int nsc_suite(void)
{
    test_values();
    test_decode();
    test_read();
    test_resume();
    test_others();
    test_jams();
    test_files_and_edit();
    test_write();
    test_refusals();
    test_faults();
    test_commands();
    test_raw();
    test_no_halt();
    test_marginal();
    test_answers();
    test_keeps();
    test_measured();
    test_read_back();
    test_sequence();
    test_drive();
    printf("nsc: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}

/* SPDX-License-Identifier: MIT */
/* FeliCa on the back reader against docs/spec/felica.md and the model of fake_felica.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cards.h"
#include "cardfile.h"
#include "cmd.h"
#include "fake.h"
#include "fake_felica.h"
#include "fake_plat.h"
#include "fake_text.h"
#include "fake_rf.h"
#include "fake_rf_int.h"
#include "felica.h"
#include "fm17580.h"
#include "volume.h"
#include "memcard.h"
#include "reading.h"
#include "write.h"

int felica_suite(void);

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

static const uint8_t std_idm[8] = {0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
static const uint8_t lite_idm[8] = {0x01, 0x2E, 0x3D, 0x4C, 0x5B, 0x6A, 0x79, 0x88};

static void fresh(uint8_t version)
{
    write_kill();
    fake_rf_reset();
    fake_plat_reset();
    fake_version = version;
    fake_now = 1000;
    reading_init();
}

static bool finish(void)
{
    for (uint32_t i = 0; i < 300000 && reading_active(); i++)
        reading_step(++fake_now);
    return !reading_active();
}

static void quiet(const char *what)
{
    CHECK(fake_all_off(), "%s: something is left on", what);
    CHECK(!fake_violations && !fake_fel.violations, "%s: %u violations", what, (unsigned)fake_violations);
}

static uint32_t detect(read_where_t where)
{
    uint32_t t = fake_now;

    reading_detect(fake_now, where);
    CHECK(finish(), "detect ends");
    return fake_now - t;
}

/* ---- DETECT and READ ---- */

static void test_detect(void)
{
    char type[24], id[2 * ISO_UID_MAX + 1];

    for (uint32_t speed_crc = 0; speed_crc < 2; speed_crc++) {
        fresh(0x88);
        fake_felica_standard();
        fake_fel.crc_in_fifo = speed_crc;
        detect(WHERE_ALL);
        CHECK(reading_found_count() == 1, "%u: found %u", speed_crc, (unsigned)reading_found_count());
        const read_found_t *f = reading_found(0);
        reading_describe(f, type, sizeof type, id);
        CHECK(f->kind == FOUND_FELICA && !f->side && !strcmp(type, "FeliCa") && !strcmp(id, "0114223344556677"),
              "%s %s", type, id);
        CHECK(!memcmp(reading_found_fel()->pmm, fake_fel.pmm, 8), "PMm");
        quiet("detect");
    }
    /* nothing there: the time it adds */
    fresh(0x88);
    uint32_t with = detect(WHERE_ALL);
    CHECK(!reading_found_count() && fake_fel.polls == 1, "empty: %u polls", (unsigned)fake_fel.polls);
    fresh(0xA1);
    uint32_t without = detect(WHERE_ALL);
    printf("felica: an empty DETECT takes %u ms with FM17550, %u ms with FM17580\n", (unsigned)with,
           (unsigned)without);
    CHECK(with > without && with - without < 60, "added %u ms", (unsigned)(with - without));
    quiet("empty");

    /* an FM17580 sends no FeliCa */
    fresh(0xA1);
    fake_felica_standard();
    detect(WHERE_ALL);
    CHECK(!reading_found_count() && !fake_fel.frames, "FM17580: %u frames", (unsigned)fake_fel.frames);
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->kind != CARD_FELICA && !fake_fel.frames, "FM17580 read");
    /* the front reader never */
    fresh(0x88);
    fake_felica_standard();
    fake_fel.side = 1;
    detect(WHERE_ALL);
    CHECK(!reading_found_count(), "front: %u", (unsigned)reading_found_count());
    /* the front only: not tried */
    fresh(0x88);
    fake_felica_standard();
    detect(WHERE_FRONT);
    CHECK(!reading_found_count() && !fake_fel.frames, "WHERE_FRONT");
    /* a Mifare card on the back: FeliCa is not tried */
    fresh(0x88);
    fake_classic(16, 0, 4);
    detect(WHERE_ALL);
    CHECK(reading_found_count() == 1 && reading_found(0)->kind != FOUND_FELICA && !fake_fel.frames, "Mifare");
    fresh(0x88);
    fake_classic(16, 0, 4);
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->kind == CARD_CLASSIC && !fake_fel.frames, "Mifare read");
    /* a Mifare card on the front: FeliCa looked for on the back as well */
    fresh(0x88);
    fake_classic(16, 1, 4);
    fake_felica_standard();
    detect(WHERE_ALL);
    CHECK(reading_found_count() == 2 && reading_found(1)->kind == FOUND_FELICA, "both: %u",
          (unsigned)reading_found_count());
    quiet("both");
    /* at 424 only: not found by the pass, which polls at 212 */
    fresh(0x88);
    fake_felica_standard();
    fake_fel.mod_low = 0x20, fake_fel.mod_high = 0x30;
    detect(WHERE_ALL);
    CHECK(!reading_found_count(), "outside the modulation window");
}

static void check_standard(const card_t *c, const char *what)
{
    const card_fel_t *f = &c->fel;

    CHECK(c->kind == CARD_FELICA && f->ic == FEL_IC_OTHER && !memcmp(f->idm, std_idm, 8) &&
              !memcmp(f->pmm, fake_fel.pmm, 8),
          "%s: kind %d ic %u", what, c->kind, f->ic);
    CHECK(f->systems == 2 && f->sys[0] == 0x0003 && f->sys[1] == 0xFE00 && f->sys_idm[1][0] == 0x11 &&
              f->sys_idm[0][0] == 0x01,
          "%s: systems %u", what, f->systems);
    CHECK(f->services == 3, "%s: %u services", what, f->services);
    if (f->services != 3)
        return;
    const card_fel_service_t s[3] = {card_fel_service(c, 0), card_fel_service(c, 1), card_fel_service(c, 2)};
    CHECK(s[0].code == 0x090F && s[0].system == 0 && s[0].flags == FEL_SV_OPEN && s[0].blocks == 5, "%s: 090F",
          what);
    CHECK(s[1].code == 0x1008 && !(s[1].flags & FEL_SV_OPEN) && !s[1].blocks, "%s: 1008", what);
    CHECK(s[2].code == 0x1A8B && s[2].system == 1 && s[2].flags == FEL_SV_OPEN && s[2].blocks == 2, "%s: 1A8B",
          what);
    bool same = true;
    for (uint32_t b = 0; b < 5; b++)
        for (uint32_t i = 0; i < 16; i++)
            same &= c->data[16 * (s[0].first + b) + i] == fake_fel_byte(0, b, i);
    for (uint32_t b = 0; b < 2; b++)
        for (uint32_t i = 0; i < 16; i++)
            same &= c->data[16 * (s[2].first + b) + i] == fake_fel_byte(2, b, i);
    CHECK(same, "%s: block data", what);
    CHECK(fel_blocks_read(c) == 7 && fel_locked(c) == 1, "%s: %u blocks %u locked", what,
          (unsigned)fel_blocks_read(c), (unsigned)fel_locked(c));
}

static void test_read_standard(void)
{
    for (uint32_t crc = 0; crc < 2; crc++) {
        fresh(0x88);
        fake_felica_standard();
        fake_fel.crc_in_fifo = crc;
        fake_fel.locked_status = crc ? 0xA6 : 0; /* status 2 is not relied upon */
        uint32_t t = fake_now;
        reading_read(fake_now, WHERE_ALL);
        CHECK(finish(), "read ends");
        if (!crc)
            printf("felica: READ of the Standard card takes %u ms\n", (unsigned)(fake_now - t));
        check_standard(memcard(), crc ? "read, CRC in FIFO" : "read");
        CHECK(!reading_partial() && fake_fel.scans >= 16384 / FEL_SCAN && !fake_fel.writes, "%u scans",
              (unsigned)fake_fel.scans);
        quiet("read");
    }
    /* by DETECT, then READ of what was found */
    fresh(0x88);
    fake_felica_standard();
    detect(WHERE_ALL);
    CHECK(reading_read_found(fake_now, 0) && finish(), "read found");
    check_standard(memcard(), "read found");
    quiet("read found");
    /* taken away in the middle, and back */
    fresh(0x88);
    fake_felica_standard();
    fake_fel.away_after = 200;
    fake_fel.back_ms = 300;
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish(), "away and back: ends");
    check_standard(memcard(), "away and back");
    quiet("away and back");
    /* taken away for good */
    fresh(0x88);
    fake_felica_standard();
    fake_fel.away_after = 200;
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish() && memcard()->kind == CARD_FELICA && reading_state() == READ_REMOVED, "away: removed");
    quiet("away");
}

static void test_read_lite(void)
{
    fresh(0x88);
    fake_felica_lite();
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish(), "Lite-S: ends");
    const card_t *c = memcard();
    const card_fel_t *f = &c->fel;
    CHECK(c->kind == CARD_FELICA && f->ic == FEL_IC_LITE_S && !memcmp(f->idm, lite_idm, 8) && f->systems == 1 &&
              f->sys[0] == 0x88B4,
          "Lite-S: kind %d ic %u systems %u", c->kind, f->ic, f->systems);
    bool same = true;
    for (uint32_t i = 0; i < fel_lite_count; i++) {
        uint32_t b = fel_lite_list[i];
        same &= card_byte_known(c, 16 * b) && !memcmp(c->data + 16 * b, b == 0x80 ? (uint8_t[16]){0} : fake_fel.lite[b], 16);
    }
    CHECK(same, "Lite-S: blocks");
    CHECK(f->services == 2 && card_fel_service(c, 0).code == FEL_LITE_RW && card_fel_service(c, 1).code == FEL_LITE_RO &&
              fel_blocks_read(c) == fel_lite_count,
          "Lite-S: %u services, %u blocks", f->services, (unsigned)fel_blocks_read(c));
    CHECK(!strcmp(fel_ic_name(c), "FeliCa Lite-S") && !fake_fel.writes, "Lite-S: %s", fel_ic_name(c));
    quiet("Lite-S");
}

/* against the model: every service kept, the blocks of the open ones as far as they fit; more: beyond the table */
static void check_many(const card_t *c, uint32_t services, bool more, bool cut, const char *what)
{
    const card_fel_t *f = &c->fel;
    uint32_t used = 0, wrong = 0, cuts = 0, locked = 0, room = (CARD_BYTES - 8 * services) / 16;

    CHECK(c->kind == CARD_FELICA && f->systems == 3 && f->sys[2] == 0x86A7 && f->sys_idm[2][0] == 0x21,
          "%s: kind %d, %u systems", what, c->kind, f->systems);
    CHECK(f->services == services && f->more == more, "%s: %u services, more %d", what, f->services, f->more);
    for (uint32_t i = 0; i < f->services; i++) {
        card_fel_service_t s = card_fel_service(c, i);
        const fake_fel_service_t *w = &fake_fel.service[i];
        bool open = w->code & 1;
        uint32_t blocks = !open ? 0 : w->blocks < room - used ? w->blocks : room - used;
        wrong += s.code != w->code || s.system != w->system || s.blocks != blocks || !(s.flags & FEL_SV_OPEN) != !open ||
                 (s.flags & FEL_SV_FAIL) || (blocks && s.first != used);
        /* cut: from the one that filled the room on, every open one */
        wrong += !(s.flags & FEL_SV_CUT) != !(open && used + blocks == room);
        cuts += !!(s.flags & FEL_SV_CUT);
        locked += !open;
        for (uint32_t b = 0; b < blocks; b++) {
            for (uint32_t k = 0; k < 16; k++)
                wrong += c->data[16 * (used + b) + k] != fake_fel_byte(i, b, k);
        }
        used += blocks;
    }
    CHECK(!wrong && !cuts == !cut, "%s: %u wrong, %u cut", what, (unsigned)wrong, (unsigned)cuts);
    CHECK(used <= room && fel_blocks_read(c) == used && fel_locked(c) == locked, "%s: %u blocks, room %u", what,
          (unsigned)used, (unsigned)room);
    for (uint32_t at = 0; at < CARD_BYTES; at++)
        wrong += card_byte_known(c, at) != (at < 16 * used);
    CHECK(!wrong, "%s: known is not just the blocks", what);
}

/* services, blocks of each open one: a full table, more than fit, more blocks than fit, all of the room */
static const struct {
    uint32_t services, blocks, kept;
    bool more, cut;
} many[] = {{160, 4, 160, false, false}, {170, 4, 160, true, false}, {200, 1, 160, true, false},
            {160, 5, 160, false, true},  {24, 50, 24, false, true},  {24, 40, 24, false, false}};
#define MANY (sizeof many / sizeof many[0])

static void test_read_many(void)
{
    char what[32];

    for (uint32_t i = 0; i < MANY; i++) {
        fresh(0x88);
        fake_felica_many(many[i].services, many[i].blocks);
        snprintf(what, sizeof what, "%u services, %u blocks", (unsigned)many[i].services, (unsigned)many[i].blocks);
        uint32_t t = fake_now;
        reading_read(fake_now, WHERE_ALL);
        CHECK(finish() && reading_state() == READ_DONE && !reading_partial(), "%s: ends", what);
        if (!i)
            printf("felica: READ of %s takes %u ms\n", what, (unsigned)(fake_now - t));
        check_many(memcard(), many[i].kept, many[i].more, many[i].cut, what);
        CHECK(!memcard_changed() && fake_fel.scans == 3 * ((16384 + FEL_SCAN - 1) / FEL_SCAN), "%s: %u scans", what,
              (unsigned)fake_fel.scans);
        quiet(what);
    }
    /* away in the middle of the second system, and back: nothing twice */
    fresh(0x88);
    fake_felica_many(160, 4);
    fake_fel.away_after = 900;
    fake_fel.back_ms = 300;
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish(), "many, away and back: ends");
    check_many(memcard(), 160, false, false, "many, away and back");
}

/* ---- the file ---- */

static uint32_t to_file(const card_t *c, char *out, uint32_t size)
{
    char line[CARDFILE_LINE];
    uint32_t n = 0, k;

    for (uint32_t i = 0; (k = cardfile_line(c, i, line)) != 0; i++) {
        if (n + k < size) {
            memcpy(out + n, line, k);
            n += k;
        }
    }
    out[n] = 0;
    return n;
}

static const char *from_file(const char *text, card_t *into)
{
    static cardfile_t p;

    cardfile_begin(&p, into, FILE_NFC);
    cardfile_feed(&p, (const uint8_t *)text, (uint32_t)strlen(text));
    return cardfile_end(&p);
}

static bool same_card(const card_t *a, const card_t *b)
{
    if (a->kind != b->kind || memcmp(&a->fel, &b->fel, sizeof a->fel))
        return false;
    for (uint32_t k = 0, s, bl; ; k++) {
        const uint8_t *da, *db;
        uint32_t s2, b2;
        bool ha = fel_block_at(a, k, &s, &bl, &da), hb = fel_block_at(b, k, &s2, &b2, &db);
        if (ha != hb || (ha && (s != s2 || bl != b2 || memcmp(da, db, 16))))
            return false;
        if (!ha)
            break;
    }
    for (uint32_t i = 0; i < a->fel.services; i++) {
        card_fel_service_t sa = card_fel_service(a, i), sb = card_fel_service(b, i);
        if (memcmp(&sa, &sb, sizeof sa))
            return false;
    }
    return !memcmp(a->known, b->known, sizeof a->known);
}

/* a file made here: n services of one system, the first open with so many blocks and so many block lines */
static const char *made(uint32_t services, uint32_t blocks, uint32_t lines)
{
    static char s[32768];
    size_t n = (size_t)snprintf(s, sizeof s, "Filetype: OpenKey FeliCa\nVersion: 1\nIDm: 01 14 22 33 44 55 66 77\n"
                                             "PMm: 01 20 08 0A 00 43 43 00\nIC: Standard\n"
                                             "System 0: 0003 IDm 01 14 22 33 44 55 66 77\n");

    for (uint32_t i = 0; i < services; i++)
        n += (size_t)snprintf(s + n, sizeof s - n, "Service %u: %04X system 0 %s %u\n", (unsigned)i,
                              (unsigned)((i + 1) << 6 | (i ? 8 : 11)), i ? "locked" : "open", (unsigned)(i ? 0 : blocks));
    for (uint32_t b = 0; b < lines; b++)
        n += (size_t)snprintf(s + n, sizeof s - n, "Block 0 %X: %02X 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F\n",
                              (unsigned)b, (unsigned)b & 0xFF);
    return s;
}

static void test_file_many(void)
{
    static char text[32768], again[32768];
    static card_t card, back;

    for (uint32_t i = 0; i < MANY; i++) {
        fresh(0x88);
        fake_felica_many(many[i].services, many[i].blocks);
        reading_read(fake_now, WHERE_ALL);
        finish();
        card = *memcard();
        CHECK(to_file(&card, text, sizeof text) < sizeof text - CARDFILE_LINE, "many %u: size", (unsigned)i);
        const char *why = from_file(text, &back);
        check_many(&back, many[i].kept, false, many[i].cut, "loaded");
        card.fel.more = false; /* the file does not say it */
        CHECK(!why && same_card(&card, &back), "many %u back: %s", (unsigned)i, why ? why : "differs");
        to_file(&back, again, sizeof again);
        CHECK(!strcmp(text, again), "many %u: saved again", (unsigned)i);
    }

    /* as the 24 services of an older file */
    const char *why = from_file(made(24, 244, 244), &back);
    CHECK(!why && back.fel.services == 24 && fel_blocks_read(&back) == 244 && card_fel_service(&back, 23).code == 0x0608,
          "24 services: %s", why ? why : "differs");
    to_file(&back, again, sizeof again);
    CHECK(!strcmp(again, made(24, 244, 244)), "24 services: saved again");

    /* the most that fits, and past it */
    CHECK(!from_file(made(160, 176, 176), &back) && fel_blocks_read(&back) == 176 &&
              card_fel_service(&back, 159).code == 0x2808 && card_fel_service(&back, 0).blocks == 176,
          "160 services, 176 blocks");
    static const struct {
        uint32_t services, blocks, lines;
    } wrong[] = {{160, 177, 177}, {160, 256, 256}, {24, 245, 245}, {1, 256, 256}, {161, 0, 0}, {200, 1, 1},
                 {160, 177, 176}, {160, 176, 175}, {160, 3, 4}, {160, 0, 1}, {1, 257, 0}};
    for (uint32_t i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
        CHECK(from_file(made(wrong[i].services, wrong[i].blocks, wrong[i].lines), &back) != NULL && !back.kind,
              "taken: %u services, %u blocks, %u lines", (unsigned)wrong[i].services, (unsigned)wrong[i].blocks,
              (unsigned)wrong[i].lines);
    }
    /* a block behind the right ones: of a locked service, of one that is not there, of one before */
    static const char *const tails[] = {"Block 1 0: ", "Block 159 0: ", "Block 160 0: ", "Block 416 0: ", "Block 0 0: "};
    for (uint32_t i = 0; i < sizeof tails / sizeof tails[0]; i++) {
        snprintf(text, sizeof text, "%s%s00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F\n", made(160, 2, 2), tails[i]);
        CHECK(from_file(text, &back) != NULL, "taken: %s", tails[i]);
    }
    /* a service after the blocks: the table would grow into them */
    snprintf(text, sizeof text, "%sService 24: 0648 system 0 locked 0\n", made(24, 244, 244));
    CHECK(from_file(text, &back) != NULL, "taken: a service after the blocks");
}

static void test_file(void)
{
    static char text[16384], bad[16384];
    static card_t back;

    fresh(0x88);
    fake_felica_standard();
    reading_read(fake_now, WHERE_ALL);
    finish();
    card_t std = *memcard();
    CHECK(!strcmp(cardfile_ext(&std), ".nfc"), "ext");
    to_file(&std, text, sizeof text);
    CHECK(strstr(text, "Filetype: OpenKey FeliCa\nVersion: 1\nIDm: 01 14 22 33 44 55 66 77\n") == text &&
              strstr(text, "IC: Standard\n") && strstr(text, "System 1: FE00 IDm 11 14 22 33 44 55 66 77\n") &&
              strstr(text, "Service 1: 1008 system 0 locked 0\n") && strstr(text, "Service 2: 1A8B system 1 open 2\n") &&
              strstr(text, "Block 2 1: "),
          "Standard file:\n%s", text);
    const char *why = from_file(text, &back);
    CHECK(!why && same_card(&std, &back), "Standard back: %s", why ? why : "differs");
    CHECK(cardfile_peek((const uint8_t *)text, (uint32_t)strlen(text), FILE_NFC) == CARDFILE_FELICA &&
              !strcmp(cardfile_kind_name(CARDFILE_FELICA), "FeliCa"),
          "peek");

    /* refused */
    static const struct {
        const char *from, *to;
    } breaks[] = {
        {"IDm: 01 14", "IDm: 0x 14"},
        {"IC: Standard", "IC: Ultra"},
        {"Service 1: 1008 system 0 locked 0", "Service 1: 1008 system 7 locked 0"},
        {"Service 1: 1008 system 0 locked 0", "Service 1: 1008 system 0 locked 3"},
        {"Service 0: 090F system 0 open 5", "Service 0: 090F system 0 open 6"},
        {"Block 2 1: ", "Block 2 3: "},
        {"Block 0 0: ", "Block 2 0: "},
        {"System 0: 0003", "System 1: 0003"},
    };
    for (uint32_t i = 0; i < sizeof breaks / sizeof breaks[0]; i++) {
        char *at = strstr(text, breaks[i].from);
        CHECK(at != NULL, "%u: no %s", i, breaks[i].from);
        if (!at)
            continue;
        size_t n = (size_t)(at - text);
        snprintf(bad, sizeof bad, "%.*s%s%s", (int)n, text, breaks[i].to, at + strlen(breaks[i].from));
        CHECK(from_file(bad, &back) != NULL, "%u: taken: %s", i, breaks[i].to);
    }
    snprintf(bad, sizeof bad, "%.*s", (int)(strstr(text, "Block 2 1") - text), text);
    CHECK(from_file(bad, &back) != NULL, "a block missing");

    /* Lite-S */
    fresh(0x88);
    fake_felica_lite();
    reading_read(fake_now, WHERE_ALL);
    finish();
    card_t lite = *memcard();
    to_file(&lite, text, sizeof text);
    CHECK(strstr(text, "IC: Lite-S\n") && strstr(text, "Block 1 88: FF FF FF 00 FF"), "Lite-S file:\n%s", text);
    why = from_file(text, &back);
    CHECK(!why && same_card(&lite, &back), "Lite-S back: %s", why ? why : "differs");
    char *b0 = strstr(text, "Block 1 0: ");
    if (b0)
        b0[6] = '0'; /* "Block 0 0": the read service only */
    CHECK(from_file(text, &back) != NULL, "Lite-S: block of 0009");
}

/* ---- the lock and the registers ---- */

static void boot_back(void)
{
    fm_power(0, true);
    uint32_t on = fake_now;
    uint8_t v;
    for (uint32_t i = 0; i < 100 && fm_boot_step(0, fake_now, on, &v) != FM_UP; i++)
        fake_now++;
    fm_config(0);
}

static void test_lock(void)
{
    static const uint8_t regs[] = {0x12, 0x13, 0x15, 0x27, 0x28, 0x29, 0x26, 0x19, 0x2A, 0x2B, 0x2C, 0x2D};
    uint8_t before[sizeof regs], data[16] = {1}, st[2];

    fresh(0x88);
    fake_felica_lite();
    boot_back();
    for (uint32_t i = 0; i < sizeof regs; i++)
        before[i] = chip[0].reg[regs[i]];
    fel_enter(0, FEL_424);
    CHECK(chip[0].reg[0x12] == 0xA2 && chip[0].reg[0x13] == 0xA2 && !chip[0].reg[0x15], "424 set-up");
    fel_enter(0, FEL_212);
    CHECK(chip[0].reg[0x12] == 0x92 && chip[0].reg[0x13] == 0x92, "212 set-up");
    fake_now += FEL_FIELD_MS;
    fel_card_t c = {.reader = 0};
    memcpy(c.idm, lite_idm, 8);
    fake_may_write = true;
    CHECK(fel_write(&c, 0, data, st) == FEL_LOCKED, "closed");
    fel_lock_open(lite_idm, 1u << 3);
    CHECK(fel_write(&c, 0, data, st) == FEL_LOCKED, "not in the plan");
    CHECK(fel_write(&c, 0x88, data, st) == FEL_LOCKED && fel_write(&c, 0x0F, data, st) == FEL_LOCKED, "MC, 0F");
    fel_card_t other = c;
    other.idm[7] ^= 1;
    CHECK(fel_write(&other, 3, data, st) == FEL_LOCKED, "another IDm");
    CHECK(!fake_fel.writes, "nothing sent: %u", (unsigned)fake_fel.writes);
    CHECK(fel_write(&c, 3, data, st) == FEL_OK && !st[0] && fake_fel.written == 1u << 3, "in the plan");
    fel_lock_close();
    CHECK(fel_write(&c, 3, data, st) == FEL_LOCKED && !fel_lock_is_open(), "closed again");
    /* Authentication and other commands are not sent */
    fel_rx_t rx;
    uint8_t auth[10] = {0x10};
    CHECK(fel_exchange(0, auth, 10, 10000, &rx) == FEL_LOCKED, "Authentication1 refused");
    uint8_t wr[22] = {0x08};
    CHECK(fel_exchange(0, wr, 22, 10000, &rx) == FEL_LOCKED, "a write by exchange refused");
    fel_leave(0);
    bool same = true;
    for (uint32_t i = 0; i < sizeof regs; i++)
        same &= chip[0].reg[regs[i]] == before[i];
    CHECK(same, "registers back for ISO 14443-A");
    fm_power(0, false);
    fake_may_write = false;
    quiet("lock");
}

/* ---- WRITE ---- */

static char said[4096];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s\n", red ? "!" : "", s);
}

static const char *lines(void)
{
    said[0] = 0;
    write_page_lines(collect, NULL);
    return said;
}

static bool settle(void)
{
    for (uint32_t i = 0; i < 200000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++)
        write_step(++fake_now);
    return write_state() != WRITE_LOOKING && write_state() != WRITE_WRITING;
}

static card_t source;

/* a Lite-S read into memory, its S_PAD changed; then a blank Lite-S with another IDm on the back */
static void lite_memory(void)
{
    fresh(0x88);
    fake_felica_lite();
    for (uint32_t b = 0; b < 14; b++)
        for (uint32_t i = 0; i < 16; i++)
            fake_fel.lite[b][i] = (uint8_t)(0xA0 + b + i);
    memset(fake_fel.lite[0x0E], 0, 16);
    fake_fel.lite[0x0E][0] = 0x10; /* RegA 10: lower than the blank's */
    reading_read(fake_now, WHERE_ALL);
    finish();
    source = *memcard();
}

static void blank(void)
{
    fresh(0x88);
    memcard_set(&source);
    fake_felica_lite();
    fake_fel.idm[7] = 0x99;
    fake_may_write = true;
}

static bool look(void)
{
    const char *why = write_look(fake_now);

    CHECK(!why && settle(), "look: %s", why ? TX(why) : "no end");
    return !why;
}

static bool blank_holds_source(uint32_t last)
{
    for (uint32_t b = 0; b <= last; b++) {
        if (memcmp(fake_fel.lite[b], source.data + 16 * b, 16))
            return false;
    }
    return true;
}

static void test_write(void)
{
    lite_memory();
    blank();
    look();
    CHECK(write_state() == WRITE_READY && write_allowed() && !fake_fel.writes, "look:\n%s", lines());
    CHECK(strstr(lines(), "The IDm cannot be copied") && strstr(said, "Blocks to write: 15.") &&
              strstr(said, "REG goes down") && !strchr(said, '!'),
          "look lines:\n%s", said);
    CHECK(!strcmp(write_blank_uid(), "012E3D4C5B6A7999"), "blank %s", write_blank_uid());
    quiet("look");
    uint8_t mc[16];
    memcpy(mc, fake_fel.lite[0x88], 16);
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE, "write: %s", lines());
    CHECK(blank_holds_source(0x0E) && fake_fel.written == 0x7FFF && fake_fel.writes == 15, "blank: %04X, %u writes",
          fake_fel.written, (unsigned)fake_fel.writes);
    CHECK(!memcmp(mc, fake_fel.lite[0x88], 16) && fake_fel.idm[7] == 0x99, "MC and IDm untouched");
    CHECK(strstr(lines(), "Copy complete. 15 blocks equal.") && strstr(said, "The IDm differs"), "%s", said);
    CHECK(!fel_lock_is_open(), "lock closed");
    quiet("write");

    /* again: nothing left to write */
    write_look(fake_now);
    settle();
    uint32_t sent = fake_fel.writes;
    CHECK(strstr(lines(), "Already holds this data.") && write_allowed(), "again:\n%s", said);
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && fake_fel.writes == sent,
          "again: %s", lines());

    /* REG would grow: left out */
    blank();
    memset(fake_fel.lite[0x0E], 0, 16);
    fake_fel.lite[0x0E][0] = 0x05;
    look();
    CHECK(write_allowed() && strstr(lines(), "REG is not copied") && strstr(said, "Blocks to write: 14."), "%s", said);
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && blank_holds_source(13) &&
              !(fake_fel.written & 1u << 0x0E),
          "REG grows: %s", lines());

    /* a read-only block that differs forbids; one that is equal does not */
    blank();
    fake_fel.lite[0x88][0] = 0xF7; /* S_PAD3 read-only */
    look();
    CHECK(!write_allowed() && strstr(lines(), "!Read-only on the blank: S_PAD 3"), "RO:\n%s", said);
    CHECK(write_go(fake_now, NULL) != NULL && !fake_fel.writes, "RO: no write");
    blank();
    fake_fel.lite[0x88][0] = 0xF7;
    memcpy(fake_fel.lite[3], source.data + 48, 16);
    look();
    CHECK(write_allowed(), "RO but equal:\n%s", lines());
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && !(fake_fel.written & 8) &&
              blank_holds_source(0x0E),
          "RO but equal: %s", lines());
    quiet("RO");

    /* the same IDm: asked twice */
    blank();
    memcpy(fake_fel.idm, lite_idm, 8);
    look();
    CHECK(strstr(lines(), "is this the original?"), "same IDm:\n%s", said);
    CHECK(write_go(fake_now, NULL) != NULL && write_confirming() && !fake_fel.writes, "asked");
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE, "second OK: %s", lines());

    /* a Standard card as the blank */
    blank();
    fake_felica_standard();
    fake_may_write = true;
    look();
    CHECK(!write_allowed() && strstr(lines(), "!Only a FeliCa Lite-S can be written.") && !fake_fel.writes &&
              !fake_fel.responses,
          "Standard blank:\n%s", said);
    CHECK(write_go(fake_now, NULL) != NULL && !fake_fel.writes, "Standard blank: no write");
    quiet("Standard blank");

    /* a Standard card in memory */
    fresh(0x88);
    fake_felica_standard();
    reading_read(fake_now, WHERE_ALL);
    finish();
    fake_felica_lite();
    const char *why = write_look(fake_now);
    CHECK(why && strstr(TX(why), "Lite-S") && !fake_fel.frames, "Standard in memory: %s", why ? TX(why) : "taken");

    /* no blank; an FM17580 */
    blank();
    fake_fel.present = false;
    look();
    CHECK(write_state() == WRITE_DONE && write_result() == WRITE_NONE, "no blank: %s", lines());
    blank();
    fake_version = 0xA1;
    look();
    CHECK(write_result() == WRITE_NONE && strstr(lines(), "no FeliCa") && !fake_fel.frames, "FM17580: %s", said);

    /* refused by the blank */
    blank();
    look();
    fake_fel.refuse = 1;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_UNFINISHED, "refused: %s", lines());
    CHECK(strstr(lines(), "status 01 A9"), "refused:\n%s", said);
    CHECK(!fel_lock_is_open(), "refused: lock closed");
    /* an answer lost: read back, goes on */
    blank();
    look();
    fake_fel.lose = 2;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && blank_holds_source(0x0E),
          "lost answers: %s", lines());
    /* taken away and put back */
    blank();
    look();
    fake_fel.away_after = 10;
    fake_fel.back_ms = 1000;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_COMPLETE && blank_holds_source(0x0E),
          "away and back: %s", lines());
    quiet("away and back");
    /* taken away for good */
    blank();
    look();
    fake_fel.away_after = 10;
    uint32_t t = fake_now;
    CHECK(!write_go(fake_now, NULL) && settle() && write_result() == WRITE_UNFINISHED, "away: %s", lines());
    CHECK(fake_now - t >= WRITE_REMOVED_MS && fake_now - t < WRITE_REMOVED_MS + 2000, "away: %u ms",
          (unsigned)(fake_now - t));
    quiet("away");
    /* stopped */
    blank();
    look();
    CHECK(!write_go(fake_now, NULL), "stop: go");
    for (uint32_t i = 0; i < 100000 && !fake_fel.writes; i++)
        write_step(++fake_now);
    write_stop();
    settle();
    CHECK(write_result() == WRITE_UNFINISHED && fake_fel.writes < 3, "stopped after %u", (unsigned)fake_fel.writes);
    quiet("stop");
    fake_may_write = false;
}

/* ---- commands ---- */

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

/* a set-up unit, as in cardmode_test.c */
static void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    memset(iflash, 0xFF, sizeof iflash);
    fake_plat_reset();
    fake_rf_reset();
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

#define HAS(line, part) CHECK(strstr(say(line), part) != NULL, "%s: %s", line, out)

/* `card` in rounds of the main loop: nothing lost, and no round with more than the port takes at once */
static void test_many_said(void)
{
    uint32_t lines = 0, most = 0, had;

    unit();
    fake_version = 0x88;
    fake_felica_many(170, 4);
    HAS("read", "ok");
    for (uint32_t i = 0; reading_active() && i < 300000; i++)
        app_step(++fake_now, true);
    say("");
    out_len = 0;
    for (const char *s = "card\n"; *s; s++)
        cmd_byte((uint8_t)*s);
    for (uint32_t i = 0; cmd_busy() && i < 1000; i++) {
        had = out_len;
        cmd_step();
        most = out_len - had > most ? out_len - had : most;
    }
    for (const char *s = out; (s = strstr(s, "\r\nservice ")) != NULL; s++)
        lines++;
    CHECK(lines == 160 && most <= 512, "%u service lines, %u bytes in a round", (unsigned)lines, (unsigned)most);
    CHECK(strstr(out, "state done\r\ntype FeliCa\r\n") && strstr(out, "systems 0003 FE00 86A7\r\nservice 004B system 0 open 4 blocks\r\n") &&
              strstr(out, "\r\nmore services than 160\r\nread 160 blocks, 120 services locked\r\nside back\r\nchanged no\r\nfile none\r\nok\r\n"),
          "card: %s", out);
    lines = 0;
    say("card data");
    for (const char *s = out; (s = strstr(s, "\r\n")) != NULL; s++)
        lines++;
    CHECK(lines == 161, "card data: %u lines", (unsigned)lines);

    /* saved and loaded on the drive */
    static card_t read;
    read = *memcard();
    HAS("save many", "ok");
    for (uint32_t i = 0; cards_busy() && i < 100000; i++)
        app_step(fake_now += 10, true);
    HAS("card", "file many.nfc");
    memcard_clear();
    HAS("load many.nfc", "ok");
    for (uint32_t i = 0; cards_busy() && i < 100000; i++)
        app_step(fake_now += 10, true);
    read.fel.more = false;
    CHECK(!cards_error() && same_card(&read, memcard()), "loaded: %s", cards_error() ? cards_error() : "differs");
    HAS("card", "read 160 blocks, 120 services locked\r\nchanged no\r\nfile many.nfc\r\nok\r\n");

    /* another card before all is said */
    static const card_t em = {.kind = CARD_EM4100, .khz = 125, .periods = 64};
    out_len = 0;
    for (const char *s = "card\n"; *s; s++)
        cmd_byte((uint8_t)*s);
    cmd_step();
    memcard_set(&em);
    cmd_step();
    CHECK(!cmd_busy() && strstr(out, "error stopped\r\n"), "another card: %s", out);
}

static void test_commands(void)
{
    unit();
    fake_version = 0x88;
    fake_felica_standard();
    HAS("felica poll", "chip 88\r\nspeed 212\r\ntune 27=F3 29=10 26=48 19=4D\r\nidm 0114223344556677\r\n");
    CHECK(strstr(out, "pmm 012008") && strstr(out, "system 0003\r\n") && strstr(out, "ok\r\n"), "%s", out);
    HAS("felica poll 424", "speed 424\r\n");
    HAS("felica read 090F 0 1 4", "read 090F status 00 00\r\nblock 0 ");
    CHECK(strstr(out, "block 4 ") && strstr(out, "ok\r\n"), "read: %s", out);
    HAS("felica read 1008 0", "read 1008 status 01 A5");
    HAS("felica read 090F 5", "status 01 A8");
    HAS("felica read 1A8B 0", "status 01 A6"); /* of system FE00, with the IDm of 0003 */
    HAS("felica read 090F 0 1 2 3", "error felica"); /* too many */
    CHECK(!strstr(out, "block 0 "), "4 blocks: %s", out);
    fake_fel.mod_low = 0x20, fake_fel.mod_high = 0x30;
    HAS("felica poll", "poll none");
    HAS("felica tune F3 28 48 4D", "tune 27=F3 29=28 26=48 19=4D\r\nidm 0114223344556677");
    HAS("felica tune first", "tune 27=F3 29=10");
    CHECK(strstr(out, "poll none"), "first again: %s", out);
    HAS("felica bogus", "felica");
    fake_fel.present = false;
    HAS("felica poll", "poll none");
    CHECK(fake_all_off(), "commands: left on");
    fake_version = 0xA1;
    HAS("felica poll", "reader 1 is no FM17550: no FeliCa");
    CHECK(!fake_fel.writes && !fake_violations, "commands: %u violations", (unsigned)fake_violations);
}

int felica_suite(void)
{
    test_detect();
    test_read_standard();
    test_read_many();
    test_read_lite();
    test_file();
    test_file_many();
    test_lock();
    test_write();
    test_commands();
    test_many_said();
    printf("felica: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

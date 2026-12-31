/* SPDX-License-Identifier: MIT */
/* ERASE (docs/ERASE.md) on the models of fake_rf.c. */
#include <stdio.h>
#include <string.h>

#include "card.h"
#include "cmd_erase.h"
#include "em4100.h"
#include "erase.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_text.h"
#include "iso14443a.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "memcard.h"
#include "mfc.h"
#include "plat.h"
#include "reading.h"
#include "settings.h"
#include "t5577.h"
#include "write.h"

int erase_suite(void);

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

static char said[1500];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s\n", red ? "!" : "", s);
}

static const char *lines(void)
{
    said[0] = 0;
    erase_lines(collect, NULL);
    return said;
}

#define HAS(s) CHECK(strstr(lines(), s), "not said: %s\n%s", s, said)

/* ---- the card in memory and the card on the reader ---- */

static card_t memory, kept;
static const uint8_t own_a[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6}, own_b[6] = {0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6};
static const uint8_t strange[6] = {1, 2, 3, 4, 5, 7};
static const uint8_t factory_bytes[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x80, 0x69,
                                          0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static uint8_t before[4096];

static void fresh(void)
{
    write_kill();
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
    memset(&kept, 0, sizeof kept);
}

/* a card in memory: its trailers have own_a and own_b */
static void in_memory(uint32_t type)
{
    uint32_t sectors = mfc_types[type].sectors;

    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_CLASSIC;
    memory.type = (uint8_t)type;
    memory.id.uid_len = 4;
    memcpy(memory.id.uid, "\x11\x22\x33\x44", 4);
    for (uint32_t s = 0; s < sectors; s++) {
        uint32_t at = 16 * (mfc_first_block(s) + mfc_blocks(s) - 1);
        memcpy(memory.data + at, own_a, 6);
        memcpy(memory.data + at + 6, factory_bytes + 6, 4);
        memcpy(memory.data + at + 10, own_b, 6);
    }
    memset(memory.known, 0xFF, sizeof memory.known);
    memcard_set(&memory);
    kept = *memcard();
}

static uint32_t blocks_of(uint32_t sectors)
{
    return mfc_first_block(sectors - 1) + mfc_blocks(sectors - 1);
}

/* every block but 0 may be written, nothing else */
static void may_write(void)
{
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] &= (uint8_t)~1u;
}

/* a card of factory keys with data everywhere */
static void used_card(uint32_t sectors, uint32_t side)
{
    fake_classic(sectors, side, 4);
    for (uint32_t i = 16; i < blocks_of(sectors) * 16; i++)
        fake_card.data[i] = (uint8_t)(i * 5 + 1);
    for (uint32_t s = 0; s < sectors; s++)
        fake_sector(s, factory_bytes, factory_bytes + 6, factory_bytes);
    memcpy(fake_card.data, fake_card.uid, 4);
    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] ^= fake_card.uid[i];
    may_write();
}

/* a factory blank whose block 0 fits its UID */
static void blank(uint32_t sectors, uint32_t side, uint8_t block0)
{
    fake_classic(sectors, side, 4);
    memset(fake_card.data, 0, 16);
    memcpy(fake_card.data, fake_card.uid, 4);
    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] ^= fake_card.uid[i];
    fake_card.block0 = block0;
    fake_may_write = true;
}

/* block 255 of an M+, as blank_cases.h */
static const uint8_t block255_4[16] = {0x00, 0x5C, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0x60, 0xA5, 0x69};

static const uint8_t fuid_uid[4] = {0xAA, 0x55, 0xC3, 0x96};
static const uint8_t locked_access[4] = {0xEF, 0x0F, 0x01, 0x69}; /* ql88_huid.md 4.1 */
static const uint8_t factory_key[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void set_uid(const uint8_t uid[4])
{
    memcpy(fake_card.uid, uid, 4);
    memcpy(fake_card.data, uid, 4);
    fake_card.data[4] = (uint8_t)(uid[0] ^ uid[1] ^ uid[2] ^ uid[3]);
}

static void public_17(void)
{
    static const uint8_t a17[6] = {0x26, 0x12, 0xC6, 0xDE, 0x84, 0xCA}, b17[6] = {0x70, 0x7B, 0x11, 0xFC, 0x14, 0x81},
                         acc[3] = {0x70, 0xF0, 0xF8};

    fake_sector(17, a17, acc, b17);
}

typedef enum { B_PLAIN, B_GEN1A, B_GEN1B, B_QL88, B_HUID, B_MPLUS, B_FUID, B_QL88_USED, B_HUID_USED, B_COUNT } made_t;

/* an unused blank of a kind, or a used up one, with sectors at least */
static void make_blank(made_t kind, uint32_t sectors)
{
    uint8_t key[6];
    bool ql = kind == B_QL88 || kind == B_QL88_USED, huid = kind == B_HUID || kind == B_HUID_USED;

    blank(ql ? 18 : sectors, 0, kind == B_PLAIN ? FAKE_NEVER : kind == B_MPLUS ? FAKE_ALWAYS : FAKE_ONCE);
    fake_card.gen1a = kind == B_GEN1A;
    fake_card.gen1b = kind == B_GEN1B;
    if (kind == B_MPLUS) {
        fake_card.mplus = true;
        memcpy(fake_card.block255, block255_4, 16);
    }
    if (kind == B_FUID)
        set_uid(fuid_uid);
    if (ql)
        public_17();
    if (kind == B_QL88_USED || huid) {
        mfc_uid_key(fake_card.uid, mfc_keys[ql ? MFC_QL88_LINE : MFC_HUID_LINE].key, key);
        for (uint32_t s = 0; s < (ql ? 17u : sectors); s++)
            fake_sector(s, key, NULL, factory_key);
    }
    if (kind == B_QL88_USED || kind == B_HUID_USED) {
        memcpy(fake_trailer(0) + 6, locked_access, 4);
    }
}

static bool sector_empty(uint32_t s)
{
    for (uint32_t b = mfc_first_block(s) + (s ? 0 : 1); b < mfc_first_block(s) + mfc_blocks(s); b++) {
        const uint8_t *d = fake_card.data + 16 * b;
        if (b == mfc_first_block(s) + mfc_blocks(s) - 1) {
            if (memcmp(d, factory_bytes, 16))
                return false;
        } else {
            for (uint32_t i = 0; i < 16; i++) {
                if (d[i])
                    return false;
            }
        }
    }
    return true;
}

static bool sector_as_before(uint32_t s)
{
    return !memcmp(fake_card.data + 16 * mfc_first_block(s), before + 16 * mfc_first_block(s), 16 * mfc_blocks(s));
}

static void keep(void)
{
    memcpy(before, fake_card.data, sizeof before);
}

static void step(void)
{
    ++fake_now;
    write_step(fake_now);
}

static bool running(void)
{
    return erase_state() == WRITE_LOOKING || erase_state() == WRITE_WRITING;
}

static void settle(void)
{
    for (uint32_t i = 0; i < 400000 && running(); i++)
        step();
    CHECK(!running(), "no end\n%s", lines());
}

static void look(void)
{
    const char *why = erase_look(fake_now);

    CHECK(!why, "look: %s", why);
    settle();
}

static void go(void)
{
    const char *why = erase_go(fake_now, NULL);

    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
}

static void quiet(const char *what)
{
    CHECK(fake_all_off(), "%s: a field is left on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK(!fake_block0_writes, "%s: block 0 written", what);
    CHECK(iso_write(0, 4, factory_bytes) == ISO_LOCKED, "%s: the lock is open", what);
    CHECK(!memcmp(&kept, memcard(), sizeof kept) || kept.kind == CARD_NONE, "%s: memory changed", what);
}

static void done(write_result_t r, const char *what)
{
    CHECK(erase_state() == WRITE_DONE && write_result() == r, "%s: state %d result %d\n%s", what, erase_state(),
          write_result(), lines());
    quiet(what);
}

/* lines that are red */
static uint32_t red_lines(void)
{
    uint32_t n = 0;

    for (const char *p = lines(); *p; p = strchr(p, '\n') + 1)
        n += *p == '!';
    return n;
}

/* looked at, and refused with this line; nothing written */
static void not_erased(const char *what, const char *line)
{
    look();
    CHECK(strstr(lines(), line), "%s: not said: %s\n%s", what, line, said);
    CHECK(!erase_allowed() && erase_go(fake_now, NULL), "%s: may start", what);
    /* one reason, and nothing of WRITE's */
    /* a look that ends without a card says it in one plain line */
    CHECK(red_lines() == (erase_state() == WRITE_READY) && !strstr(said, "written") && !strstr(said, "Made for"), "%s: reasons\n%s", what, said);
    settle();
    CHECK(!fake_writes && !fake_lf_writes && !fake_hts.programmed, "%s: written", what);
    quiet(what);
}

/* ---- Mifare ---- */

static void test_plain(void)
{
    static const uint32_t types[] = {3, 0, 4};

    for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t side = 0; side < 2; side++) {
            uint32_t sectors = mfc_types[types[i]].sectors;
            fresh();
            used_card(sectors, side);
            keep();
            look();
            CHECK(erase_state() == WRITE_READY && erase_allowed() && !fake_writes, "%s: look\n%s",
                  mfc_types[types[i]].name, lines());
            HAS(mfc_types[types[i]].name);
            HAS("Stays: block 0 with the UID.");
            CHECK(!strcmp(TX(erase_uid()), "04A1B2C3"), "uid %s", erase_uid());
            CHECK(write_state() == WRITE_IDLE && !write_allowed() && write_go(fake_now, NULL), "WRITE sees it");
            CHECK(erase_go(fake_now, "04A1B2C4") && !fake_writes, "another UID");
            go();
            done(WRITE_COMPLETE, "plain");
            HAS("Erased.");
            for (uint32_t s = 0; s < sectors; s++)
                CHECK(sector_empty(s), "%s: sector %u", mfc_types[types[i]].name, (unsigned)s);
            CHECK(!memcmp(fake_card.data, before, 16), "block 0");

            /* once more: nothing differs */
            uint32_t writes = fake_writes;
            look();
            HAS("Already empty.");
            CHECK(!erase_allowed() && erase_go(fake_now, NULL) && fake_writes == writes, "again\n%s", said);
            quiet("again");
        }
    }
}

static void test_keys(void)
{
    /* the card in memory's keys open it */
    fresh();
    in_memory(3);
    used_card(16, 0);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, own_a, NULL, own_b);
    look();
    CHECK(erase_allowed() && !strstr(lines(), "stay"), "memory keys\n%s", said);
    go();
    done(WRITE_COMPLETE, "memory keys");
    for (uint32_t s = 0; s < 16; s++)
        CHECK(sector_empty(s), "sector %u", (unsigned)s);

    /* the same without the card in memory */
    fresh();
    used_card(16, 0);
    for (uint32_t s = 0; s < 16; s++)
        fake_sector(s, own_a, NULL, own_b);
    not_erased("unknown keys", "!No sector can be erased.");
    HAS("Sectors 0 to 15 stay: no known key.");

    /* partly known: those stay, sector 0 among them */
    for (uint32_t first = 0; first < 2; first++) {
        uint32_t a = first ? 0 : 3, b = 9;
        fresh();
        used_card(16, 0);
        fake_sector(a, strange, NULL, strange);
        fake_sector(b, strange, NULL, strange);
        keep();
        look();
        HAS(first ? "Sectors 0, 9 stay: no known key." : "Sectors 3, 9 stay: no known key.");
        CHECK(erase_allowed(), "partly\n%s", said);
        go();
        done(WRITE_COMPLETE, "partly");
        HAS("stay: no known key.");
        for (uint32_t s = 0; s < 16; s++)
            CHECK(s == a || s == b ? sector_as_before(s) : sector_empty(s), "partly: sector %u", (unsigned)s);
    }

    /* access bits that forbid */
    static const uint8_t read_only[3] = {0x07, 0x87, 0x8F};
    fresh();
    used_card(16, 0);
    fake_sector(5, NULL, read_only, NULL);
    keep();
    look();
    HAS("Sector 5 stays: access bits forbid it.");
    go();
    done(WRITE_COMPLETE, "read only");
    for (uint32_t s = 0; s < 16; s++)
        CHECK(s == 5 ? sector_as_before(s) : sector_empty(s), "read only: sector %u", (unsigned)s);

    /* the same UID as in memory */
    fresh();
    in_memory(3);
    used_card(16, 0);
    memcpy(fake_card.uid, memory.id.uid, 4);
    look();
    HAS("It is also in memory.");
    go();
    done(WRITE_COMPLETE, "memory UID");
}

static void test_gen1a(void)
{
    for (uint32_t b = 0; b < 2; b++) {
        fresh();
        used_card(16, 0);
        fake_card.gen1a = !b;
        fake_card.gen1b = b;
        for (uint32_t s = 0; s < 16; s++)
            fake_sector(s, strange, NULL, strange);
        keep();
        look();
        HAS(b ? "Gen1b blank" : "Gen1a blank");
        CHECK(erase_allowed() && !fake_writes, "gen1a\n%s", said);
        go();
        done(WRITE_COMPLETE, b ? "Gen1b" : "Gen1a");
        for (uint32_t s = 0; s < 16; s++)
            CHECK(sector_empty(s), "gen1: sector %u", (unsigned)s);
        CHECK(!memcmp(fake_card.data, before, 16), "block 0");
    }
}

static void test_refused_kinds(void)
{
    static const struct {
        made_t kind;
        uint32_t sectors;
        const char *line;
    } v[] = {
        {B_QL88, 16, "!QL88 blank: not erased."},      {B_QL88_USED, 16, "!QL88 blank: not erased."},
        {B_HUID, 16, "!HUID blank: not erased."},      {B_HUID_USED, 16, "!HUID blank: not erased."},
        {B_MPLUS, 16, "!M+ blank: not erased."},       {B_FUID, 16, "!Unused FUID blank: not erased."},
        {B_PLAIN, 18, "!18-sector cards are not erased."}, {B_PLAIN, 32, "!2K cards are not erased."},
        {B_HUID_USED, 18, "!HUID blank: not erased."},     {B_GEN1A, 18, "!18-sector cards are not erased."},
    };

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        fresh();
        make_blank(v[i].kind, v[i].sectors);
        for (uint32_t b = 1; b < 3; b++)
            memset(fake_card.data + 16 * b, 0x5A, 16);
        may_write();
        keep();
        not_erased(v[i].line, v[i].line);
        CHECK(!memcmp(before, fake_card.data, sizeof before), "%s: changed", v[i].line);
    }

    fresh(); /* an Ultralight or NTAG */
    fake_classic(16, 0, 7);
    fake_card.sectors = 0;
    fake_card.sak = 0x00;
    may_write();
    not_erased("NTAG", "Not erased by this unit.");
    CHECK(!fake_wakes && !fake_logins, "NTAG: woken or asked for a key");

    fresh();
    used_card(16, 0);
    fake_add(0, 0, strange, 4);
    not_erased("two", "Only the card");

    fresh();
    may_write();
    not_erased("nothing", "No card found");
}

/* a write refused in the middle, and the card in memory changed */
static void test_broken(void)
{
    fresh();
    used_card(16, 0);
    look();
    CHECK(!erase_go(fake_now, NULL), "go");
    for (uint32_t i = 0; i < 300; i++)
        step();
    fake_sector(12, strange, NULL, strange);
    settle();
    done(WRITE_UNFINISHED, "keys changed");
    HAS("!Not finished: sector 12 refused.");

    fresh();
    in_memory(3);
    used_card(16, 0);
    look();
    memcard_edited();
    kept = *memcard();
    CHECK(erase_go(fake_now, NULL) && !fake_writes, "changed memory");

    fresh(); /* another card at go */
    used_card(16, 0);
    look();
    fake_card.uid[0] ^= 1;
    CHECK(!erase_go(fake_now, NULL), "go");
    settle();
    HAS("Another card. Nothing written.");
    CHECK(!fake_writes, "written");
}

/* every sector opens with the factory key: nothing is locked out */
static bool not_locked_out(void)
{
    for (uint32_t s = 0; s < 5; s++) {
        if (memcmp(fake_trailer(s), factory_bytes, 6))
            return false;
    }
    return true;
}

static void again(const char *how, uint32_t at)
{
    fake_remove_after = -1;
    fake_card.present = true;
    CHECK(not_locked_out(), "%s %u: a sector no key opens", how, (unsigned)at);
    CHECK(!memcmp(fake_card.data, before, 16), "%s %u: block 0", how, (unsigned)at);
    look();
    if (erase_allowed()) {
        go();
        CHECK(erase_state() == WRITE_DONE && write_result() == WRITE_COMPLETE, "%s %u: again\n%s", how, (unsigned)at,
              lines());
    } else {
        HAS("Already empty.");
    }
    for (uint32_t s = 0; s < 5; s++)
        CHECK(sector_empty(s), "%s %u: sector %u", how, (unsigned)at, (unsigned)s);
    quiet(how);
}

static void setup_mini(bool gen1a)
{
    fresh();
    used_card(5, 0);
    fake_card.gen1a = gen1a;
    keep();
}

static void test_moments(void)
{
    static fake_card_t twin;

    for (uint32_t gen1a = 0; gen1a < 2; gen1a++) {
        setup_mini(gen1a);
        look();
        uint32_t looked = fake_exchanges;
        go();
        uint32_t all = fake_exchanges - looked;
        CHECK(all > 30 && all < 1500, "%u exchanges", (unsigned)all);
        for (uint32_t late = 0; late < 2; late++) {
            for (uint32_t at = 0; at < all; at++) {
                /* for good, then ERASE again */
                setup_mini(gen1a);
                look();
                fake_remove_after = (int)at;
                fake_remove_late = late;
                go();
                CHECK(erase_state() == WRITE_DONE, "gone %u", (unsigned)at);
                quiet("gone");
                again(late ? "gone after" : "gone before", at);

                /* back after two seconds: the job goes on */
                setup_mini(gen1a);
                look();
                fake_remove_after = (int)at;
                fake_remove_late = late;
                fake_return_ms = 2000;
                go();
                CHECK(erase_state() == WRITE_DONE && write_result() == WRITE_COMPLETE, "back %u: %d\n%s", (unsigned)at,
                      write_result(), lines());
                quiet("back");

                /* another card in its place: it gets nothing */
                if (at % 3)
                    continue;
                setup_mini(gen1a);
                look();
                twin = fake_card;
                twin.uid[1] ^= 0x40;
                fake_remove_after = (int)at;
                fake_remove_late = late;
                fake_return_ms = 100;
                fake_twin = &twin;
                go();
                CHECK(erase_state() == WRITE_DONE, "swap %u", (unsigned)at);
                if (fake_swaps)
                    CHECK(!memcmp(fake_card.data, twin.data, sizeof twin.data), "swap %u: the other was written",
                          (unsigned)at);
                quiet("swap");
                fake_twin = NULL;
            }
        }
        /* BACK at a step; every third one the hard way: another job starts */
        for (uint32_t at = 0;; at += at > 100 ? 7 : 1) {
            setup_mini(gen1a);
            look();
            CHECK(!erase_go(fake_now, NULL), "go");
            for (uint32_t n = 0; n < at && erase_state() == WRITE_WRITING; n++)
                step();
            if (erase_state() == WRITE_DONE)
                break;
            if (at % 3 == 2) {
                write_abort();
                settle();
            } else {
                write_stop();
                settle();
                CHECK(erase_state() == WRITE_DONE && write_result() != WRITE_NONE, "stop %u", (unsigned)at);
            }
            quiet("stopped");
            again("stopped", at);
        }
    }
}

/* ---- M+ ---- */

/* an M+ or M+7B with data in sectors 0, 1, 16 and 17 */
static void mplus_card(bool seven, uint32_t side)
{
    static const uint8_t mark7[16] = {0x11, 0x88, 0x22, 0x33, 0, 0, 0, 0, 0, 0, 0, 0, 0x20, 0x40, 0xA5, 0x69};
    static const uint32_t used[] = {1, 2, 4, 5, 6, 64, 65, 66, 68, 69, 70};

    fake_classic(18, side, seven ? 7 : 4);
    memset(fake_card.data, 0, 18 * 4 * 16);
    for (uint32_t s = 0; s < 18; s++)
        fake_sector(s, factory_bytes, factory_bytes + 6, factory_bytes);
    memcpy(fake_card.data, fake_card.uid, fake_card.uid_len);
    if (!seven)
        set_uid(fake_card.uid);
    for (uint32_t i = 0; i < sizeof used / sizeof used[0]; i++)
        memset(fake_card.data + 16 * used[i], (int)(0x30 + i), 16);
    fake_card.block0 = FAKE_ALWAYS;
    fake_card.mplus = true;
    memcpy(fake_card.block255, seven ? mark7 : block255_4, 16);
    fake_may_write = true; /* blocks 1 to 71, nothing else */
    memset(fake_plan, 0, sizeof fake_plan);
    memset(fake_plan, 0xFF, 72 / 8);
    fake_plan[0] &= (uint8_t)~1u;
}

static void test_mplus(void)
{
    uint8_t mark[16];

    for (uint32_t i = 0; i < 4; i++) {
        bool seven = i & 1u;
        fresh();
        mplus_card(seven, i / 2);
        memcpy(mark, fake_card.block255, 16);
        keep();
        look();
        CHECK(erase_state() == WRITE_READY && erase_allowed() && !fake_writes, "M+ %u: look\n%s", i, lines());
        HAS("Mifare 1K, 18 sectors");
        CHECK(!red_lines() && !strstr(said, "stay:"), "M+ %u\n%s", i, said);
        go();
        done(WRITE_COMPLETE, "M+");
        HAS("71 of 71 blocks read back empty.");
        for (uint32_t s = 0; s < 18; s++)
            CHECK(sector_empty(s), "M+ %u: sector %u", i, (unsigned)s);
        CHECK(!memcmp(fake_card.data, before, 16), "M+ %u: block 0", i);
        CHECK(!memcmp(fake_card.data + 72 * 16, before + 72 * 16, sizeof before - 72 * 16) &&
                  !memcmp(fake_card.block255, mark, 16),
              "M+ %u: past block 71", i);

        uint32_t writes = fake_writes;
        look();
        HAS("Already empty.");
        CHECK(!erase_allowed() && erase_go(fake_now, NULL) && fake_writes == writes, "M+ again\n%s", said);
    }

    /* a sector with an unknown key stays */
    static const uint32_t odd[] = {0, 16};
    for (uint32_t i = 0; i < 2; i++) {
        fresh();
        mplus_card(i, 0);
        fake_sector(odd[i], strange, NULL, strange);
        keep();
        look();
        HAS(i ? "Sector 16 stays: no known key." : "Sector 0 stays: no known key.");
        CHECK(erase_allowed(), "M+ partly\n%s", said);
        go();
        done(WRITE_COMPLETE, "M+ partly");
        HAS("stays: no known key.");
        for (uint32_t s = 0; s < 18; s++)
            CHECK(s == odd[i] ? sector_as_before(s) : sector_empty(s), "M+ partly: sector %u", (unsigned)s);
    }
}

/* ---- 125 kHz ---- */

static const uint8_t em_old[5] = {0x0F, 0x03, 0x68, 0x56, 0x8B}, em_new[5] = {0, 0, 0, 0x21, 0xE6};

static void t55_tag(uint32_t config, uint32_t fill)
{
    memset(&fake_tag, 0, sizeof fake_tag);
    fake_tag.present = true;
    fake_tag.at125 = fake_tag.at134 = true;
    fake_tag.t55 = true;
    fake_tag.periods = t55_periods(config);
    fake_tag.late_us = 22;
    fake_tag.page0[0] = config;
    for (uint32_t i = 1; i < 8; i++)
        fake_tag.page0[i] = fill * i;
    fake_tag.page1[1] = 0xE0158A46u;
    fake_tag.page1[2] = 0x9C32D2A7u;
    fake_tag.last_block = 7;
    fake_may_write = true;
}

static void em_tag(uint32_t password)
{
    uint64_t f = em4100_frame(em_old);

    t55_tag(0x00148040u, 0x01010101u);
    fake_tag.page0[1] = (uint32_t)(f >> 32);
    fake_tag.page0[2] = (uint32_t)f;
    if (password) {
        fake_tag.page0[0] |= 0x10u;
        fake_tag.page0[7] = fake_tag.password = password;
    }
}

static bool t55_empty(void)
{
    for (uint32_t i = 1; i < 8; i++) {
        if (fake_tag.page0[i])
            return false;
    }
    return fake_tag.page0[0] == 0x000880E8u && fake_tag.page1[1] == 0xE0158A46u;
}

static void test_t55(void)
{
    for (uint32_t i = 0; i < 4; i++) {
        fresh();
        if (i == 0)
            em_tag(0);
        else if (i == 1)
            t55_tag(0x000880E0u, 0); /* as delivered, without the terminator */
        else
            t55_tag(i == 2 ? 0x00088040u : 0x000880E8u, 0x11111111u);
        look();
        CHECK(erase_state() == WRITE_READY && erase_allowed() && !fake_lf_writes, "T5577 %u\n%s", i, lines());
        HAS("T5577, back");
        HAS("block 0 to 00 08 80 E8.");
        CHECK(!strcmp(TX(erase_uid()), "lf") && erase_go(fake_now, "04A1B2C3"), "uid %s", erase_uid());
        go();
        done(WRITE_COMPLETE, "T5577");
        HAS("Blocks 0 to 7 read back equal.");
        CHECK(t55_empty() && fake_lf_writes == 8, "T5577 %u: %u writes", i, fake_lf_writes);

        uint32_t writes = fake_lf_writes;
        look();
        HAS("Already empty.");
        CHECK(!erase_allowed() && erase_go(fake_now, NULL) && fake_lf_writes == writes, "again\n%s", said);
    }

    fresh(); /* the EM4100 number in memory */
    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_EM4100;
    memcpy(memory.em_id, em_old, 5);
    memcard_set(&memory);
    kept = *memcard();
    em_tag(0);
    look();
    HAS("It is also in memory.");
    go();
    done(WRITE_COMPLETE, "in memory");

    /* locked: opened with a known or the own password, and left without one */
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t password = i < 3 ? t55_passwords[i] : 0xC0FFEE42u;
        char said_[48];
        fresh();
        if (i == 3)
            settings_set_own(password, fake_now);
        em_tag(password);
        look();
        CHECK(erase_allowed() && !fake_lf_writes, "locked %u\n%s", i, lines());
        HAS("It may have a password.");
        go();
        done(WRITE_COMPLETE, "locked");
        snprintf(said_, sizeof said_, "Opened with password %08lX", (unsigned long)password);
        HAS(said_);
        CHECK(!fake_t55_log[0].password && fake_t55_log[1].password, "locked %u: plain try first", i);
        CHECK(t55_empty(), "locked %u: not empty", i);
        for (uint32_t k = 0; k < fake_t55_logged; k++)
            CHECK(!(fake_t55_log[k].block == 0 && fake_t55_log[k].data & 0x10u), "locked %u: password bit", i);
        settings_set(SET_PASSWORD, PASSWORD_OFF, fake_now);
    }

    /* no password, content that cannot be asked: opened by the plain write */
    for (uint32_t i = 0; i < 2; i++) {
        fresh();
        t55_tag(i ? T55_FDXB_CONFIG : T55_HID_CONFIG, 0x11111111u);
        fake_tag.periods = 64;
        if (i)
            fdxb_frame(0x8000F9DCBE991A14ull, 0, fake_tag.page0 + 1);
        else
            hid_frame(0x12345678ABCull, fake_tag.page0 + 1);
        look();
        CHECK(erase_allowed() && !fake_lf_writes, "plain %u\n%s", i, lines());
        HAS("It may have a password.");
        go();
        done(WRITE_COMPLETE, "plain");
        CHECK(!strstr(lines(), "Opened with"), "plain %u:\n%s", i, said);
        CHECK(t55_empty() && fake_lf_writes == 9, "plain %u: %u writes", i, fake_lf_writes);
        for (uint32_t k = 0; k < fake_t55_logged; k++)
            CHECK(!fake_t55_log[k].password, "plain %u: frame %u with password", i, k);
    }

    /* not opened: nothing but block 0, without and with a password */
    for (uint32_t i = 0; i < 3; i++) {
        fresh();
        em_tag(i ? 0 : 0xCAFEF00Du);
        if (i == 1)
            fake_tag.t55 = false; /* an ordinary EM4100 tag */
        else if (i == 2)
            fake_tag.t55_deaf = true;
        fake_tag_t before = fake_tag;
        look();
        CHECK(erase_allowed(), "not opened %u\n%s", i, lines());
        go();
        done(WRITE_NONE, "not opened");
        HAS("Not erased: password not known, or no T5577.");
        CHECK(fake_lf_writes == T55_PASSWORDS + 1 && !memcmp(before.page0, fake_tag.page0, sizeof before.page0),
              "not opened %u: %u writes", i, fake_lf_writes);
        for (uint32_t k = 0; k < fake_t55_logged; k++)
            CHECK(fake_t55_log[k].password == (k > 0) && !fake_t55_log[k].block && fake_t55_log[k].data == 0x000880E8u,
                  "not opened %u: frame %u", i, k);
    }

    /* heard at 175 and 250 kHz too, alone and beside a 13.56 MHz chip */
    for (uint32_t i = 0; i < 6; i++) {
        uint32_t two = i & 1u, what = i >> 1; /* locked, not known, read-only */
        fresh();
        if (two)
            used_card(16, 0);
        em_tag(what == 0 ? 0x19920427u : what == 1 ? 0xCAFEF00Du : 0);
        fake_tag.at175 = fake_tag.at250 = true;
        if (what == 2)
            fake_tag.t55 = false;
        fake_tag_t before = fake_tag;
        if (two)
            keep();
        look();
        if (two)
            CHECK(erase_show(true), "far %u: show", i);
        CHECK(erase_allowed() && !fake_lf_writes, "far %u\n%s", i, lines());
        HAS("It may have a password.");
        go();
        if (what == 0) {
            done(WRITE_COMPLETE, "far");
            HAS("Opened with password 19920427");
            CHECK(t55_empty(), "far %u: not empty", i);
        } else {
            done(WRITE_NONE, "far not opened");
            HAS("Not erased: password not known, or no T5577.");
            CHECK(fake_lf_writes == T55_PASSWORDS + 1 && !memcmp(before.page0, fake_tag.page0, sizeof before.page0),
                  "far %u: %u writes", i, fake_lf_writes);
            for (uint32_t k = 0; k < fake_t55_logged; k++)
                CHECK(fake_t55_log[k].password == (k > 0) && !fake_t55_log[k].block, "far %u: frame %u", i, k);
        }
    }

    /* missed at 125 once: listened to again */
    fresh();
    em_tag(0x19920427u);
    fake_tag.at175 = fake_tag.at250 = true;
    fake_tag.miss125 = 1;
    look();
    CHECK(erase_allowed() && !fake_tag.miss125 && !fake_lf_writes, "missed\n%s", lines());
    go();
    done(WRITE_COMPLETE, "missed");
    CHECK(t55_empty(), "missed: not empty");

    /* a chip that takes nothing: no frame with a password follows */
    fresh();
    t55_tag(0x000880E8u, 0x11111111u);
    fake_tag_t stuck = fake_tag;
    look();
    CHECK(!erase_go(fake_now, NULL), "go");
    for (uint32_t i = 0; i < 100000 && running(); i++) {
        step();
        memcpy(fake_tag.page0, stuck.page0, sizeof stuck.page0);
    }
    done(WRITE_UNFINISHED, "stuck");
    CHECK(fake_lf_writes == 8, "%u frames", fake_lf_writes);

    /* taken away and BACK, at many moments */
    for (uint32_t at = 0;; at += 25) {
        fresh();
        em_tag(0);
        look();
        CHECK(!erase_go(fake_now, NULL), "go");
        for (uint32_t n = 0; n < at && erase_state() == WRITE_WRITING; n++)
            step();
        if (erase_state() == WRITE_DONE)
            break;
        if (at % 2)
            fake_tag.present = false;
        else
            write_stop();
        settle();
        /* NONE: stopped before the first frame */
        CHECK(write_result() != WRITE_NONE || !fake_lf_writes, "none %u", (unsigned)at);
        done(write_result(), "T5577 broken off");
        CHECK(write_result() != WRITE_COMPLETE || t55_empty(), "complete %u", (unsigned)at);
    }
}

static void k8678(uint32_t proof)
{
    uint64_t f = em4100_frame(em_old);

    memset(&fake_tag, 0, sizeof fake_tag);
    hts_tag_new(&fake_hts);
    fake_hts.may_write = true;
    fake_hts.page[4] = (uint32_t)(f >> 32);
    fake_hts.page[5] = (uint32_t)f;
    fake_hts.page[43] = proof;
    fake_hts_card = true;
    fake_may_write = true;
}

static void test_hitag(void)
{
    uint64_t f = em4100_frame(em_new);
    hts_tag_t was;

    for (uint32_t i = 0; i < 2; i++) {
        fresh();
        k8678(i ? 0x680639E0u : 0x680439E0u);
        was = fake_hts;
        look();
        CHECK(erase_allowed() && !fake_hts.programmed, "K8678\n%s", lines());
        HAS("K8678 or ID8211, back");
        go();
        done(WRITE_COMPLETE, "K8678");
        CHECK(fake_hts.programmed == 2 && fake_hts.page[4] == (uint32_t)(f >> 32) && fake_hts.page[5] == (uint32_t)f &&
                  !fake_hts.wrong && !fake_lf_writes && !fake_id82_frames,
              "%u pages, %u wrong", (unsigned)fake_hts.programmed, (unsigned)fake_hts.wrong);
        for (uint32_t p = 0; p < 64; p++)
            CHECK(p == 4 || p == 5 || fake_hts.page[p] == was.page[p], "page %u", (unsigned)p);
        look();
        HAS("Already empty.");
        CHECK(!erase_allowed() && fake_hts.programmed == 2, "again");
    }

    static const char *const why[] = {"!This Hitag tag is not a K8678: not erased.",
                                      "!Its pages 4 and 5 cannot be changed: not erased.",
                                      "!K8678 password not known: not erased.",
                                      "!No clear answer. Move it a little and look again."};
    for (uint32_t i = 0; i < 4; i++) {
        fresh();
        k8678(i == 0 ? 0x12345678u : 0x680439E0u);
        if (i == 1)
            fake_hts.page[1] |= 0x8000u; /* pages 4 and 5 locked */
        if (i == 2)
            fake_hts.page[2] = 0x01020304u;
        if (i == 3)
            fake_hts_garble = ~0u;
        not_erased("hitag refused", why[i]);
    }

    /* made for another carrier, which WRITE would write: not ERASE */
    static const uint32_t far[] = {175, 250, 300, 375, 500};
    for (uint32_t i = 0; i < 5; i++) {
        fresh();
        k8678(0x680439E0u);
        fake_hts_khz = far[i];
        not_erased("far K8678", "!K8678 made for another carrier: erase works at 125 kHz only.");
    }
    fresh(); /* selected at 500 kHz, its login not answered: a K8678 all the same */
    k8678(0x680439E0u);
    fake_hts_khz = 500;
    fake_hts_nologin = true;
    not_erased("far K8678, unchecked", "!K8678 made for another carrier: erase works at 125 kHz only.");
    fresh(); /* heard there, and no answer to a frame */
    k8678(0x680439E0u);
    fake_hts_khz = 375;
    fake_hts_garble = ~0u;
    not_erased("far, unproven", "!No T5577 or K8678 answered at 125 kHz: not erased.");
}

/* ---- two chips on one card ---- */

static void two_chips(bool gen1a)
{
    fresh();
    used_card(16, 0);
    fake_card.gen1a = gen1a;
    em_tag(0);
    keep();
}

static void test_two_chips(void)
{
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t pick = i & 1u;
        two_chips(i >= 2); /* and a Gen1a */
        fake_tag_t tag = fake_tag;
        look();
        CHECK(erase_two() && !erase_shows_lf() && erase_allowed() && !fake_writes && !fake_lf_writes, "two\n%s",
              lines());
        HAS("Two chips: 13.56 MHz");
        HAS("Mifare 1K, back");
        CHECK(!strcmp(TX(erase_uid()), "04A1B2C3") && erase_go(fake_now, "lf"), "uid %s", erase_uid());
        CHECK(erase_show(true) && erase_shows_lf() && erase_allowed() && !strcmp(TX(erase_uid()), "lf"), "lf\n%s",
              lines());
        HAS("Two chips: 125 kHz");
        HAS("T5577, back");
        CHECK(erase_go(fake_now, "04A1B2C3") && !fake_writes && !fake_lf_writes, "the hidden chip's UID");
        CHECK(erase_show(pick), "show");
        go();
        done(WRITE_COMPLETE, "two");
        CHECK(!erase_two() && !erase_show(!pick), "a choice after the erase");
        if (pick) { /* only the chip shown */
            CHECK(t55_empty() && !fake_writes && !memcmp(fake_card.data, before, sizeof before), "125 kHz only");
        } else {
            CHECK(sector_empty(0) && sector_empty(15) && !fake_lf_writes &&
                      !memcmp(fake_tag.page0, tag.page0, sizeof tag.page0),
                  "13.56 MHz only");
        }
        look(); /* the other one, the erased one says so */
        CHECK(erase_two() && erase_show(pick) && !erase_allowed(), "again\n%s", lines());
        HAS("Already empty.");
        CHECK(erase_show(!pick) && erase_allowed(), "the other\n%s", lines());
        go();
        done(WRITE_COMPLETE, "the other");
        CHECK(t55_empty() && sector_empty(15), "both");
    }

    /* the 125 kHz chip refused: shown with its reason */
    two_chips(false);
    fake_tag.t55 = false;
    look();
    CHECK(erase_two() && erase_allowed() && erase_show(true) && erase_allowed(), "lf unrecognised\n%s", lines());
    HAS("It may have a password.");
    CHECK(erase_show(false) && erase_allowed(), "back to hf");
    go();
    done(WRITE_COMPLETE, "beside a refused one");
    CHECK(!fake_lf_writes, "125 kHz written");

    /* the 13.56 MHz chip refused, by its kind or before it could be judged */
    for (uint32_t ntag = 0; ntag < 2; ntag++) {
        fresh();
        if (ntag) {
            fake_classic(16, 0, 7);
            fake_card.sectors = 0;
            fake_card.sak = 0x00;
            may_write();
        } else {
            make_blank(B_QL88, 16);
            may_write();
        }
        em_tag(0);
        look();
        CHECK(erase_two() && !erase_allowed() && erase_go(fake_now, NULL), "hf refused\n%s", lines());
        HAS(ntag ? "!Not erased by this unit." : "!QL88 blank: not erased.");
        CHECK(erase_show(true) && erase_allowed(), "lf\n%s", lines());
        go();
        done(WRITE_COMPLETE, "beside a refused card");
        CHECK(t55_empty() && !fake_writes, "13.56 MHz written");
    }

    /* one chip: as before, no choice; no other carriers with a 13.56 MHz one */
    fresh();
    used_card(16, 0);
    look();
    CHECK(erase_state() == WRITE_READY && !erase_two() && !erase_show(true) && erase_allowed() && !fake_far_fields &&
              !strstr(lines(), "Two chips"),
          "hf alone\n%s", said);
    quiet("hf alone");
    fresh();
    em_tag(0);
    look();
    CHECK(erase_state() == WRITE_READY && !erase_two() && erase_shows_lf() && erase_allowed(), "lf alone\n%s",
          lines());

    /* BACK, or another job, while the second chip is looked for */
    two_chips(false);
    CHECK(!erase_look(fake_now), "look");
    for (uint32_t i = 0; i < 100000 && !erase_shows_lf(); i++)
        step();
    CHECK(erase_state() == WRITE_LOOKING, "not looking at 125 kHz");
    write_stop();
    CHECK(erase_state() == WRITE_IDLE && !fake_writes && !fake_lf_writes, "stopped");
    quiet("stopped in the look");
}

/* runs the job for this long */
static void run_for(uint32_t ms)
{
    for (uint32_t from = fake_now; fake_now - from < ms && erase_state() == WRITE_WRITING;)
        step();
}

/* the listen before the frames: one that misses is repeated, another card is not written */
static void test_start(void)
{
    for (uint32_t deaf = 0; deaf < 2; deaf++) {
        two_chips(false);
        look();
        CHECK(erase_show(true) && !erase_go(fake_now, "lf"), "go");
        *(deaf ? &fake_tag.t55_deaf : &fake_tag.present) = deaf != 0;
        run_for(600);
        CHECK(!fake_lf_writes, "a frame unheard");
        *(deaf ? &fake_tag.t55_deaf : &fake_tag.present) = deaf == 0;
        settle();
        done(WRITE_COMPLETE, deaf ? "deaf at first" : "missed at first");
        CHECK(t55_empty() && !fake_writes, "125 kHz only");
    }

    static const char *const why[] = {"The T5577 did not answer.", "Not the card looked at.", "Not the card looked at."};
    for (uint32_t i = 0; i < 3; i++) {
        two_chips(false);
        look();
        CHECK(erase_show(true), "show");
        if (i == 0)
            fake_tag.t55_deaf = true;
        else if (i == 1)
            fake_tag.present = false;
        else
            fake_tag.page0[2] ^= 0x00000F00u, fake_tag.page0[1] = (uint32_t)(em4100_frame(em_new) >> 32),
            fake_tag.page0[2] = (uint32_t)em4100_frame(em_new);
        CHECK(!erase_go(fake_now, "lf"), "go");
        settle();
        done(WRITE_NONE, why[i]);
        HAS(why[i]);
        CHECK(!fake_lf_writes && !fake_writes, "written");
    }

    /* show lf, then back: the 13.56 MHz chip by its UID */
    two_chips(false);
    look();
    CHECK(erase_show(true) && erase_show(false) && !erase_go(fake_now, "04A1B2C3"), "go hf");
    settle();
    done(WRITE_COMPLETE, "hf after show");
    CHECK(sector_empty(15) && !fake_lf_writes, "13.56 MHz only");
}

/* ---- the commands ---- */

static char got[2000];

static void print(const char *s)
{
    snprintf(got + strlen(got), sizeof got - strlen(got), "%s\n", s);
}

static const char *command(const char *line)
{
    const char *why = NULL;
    char copy[128];
    bool changed;

    got[0] = 0;
    snprintf(copy, sizeof copy, "%s", line);
    CHECK(cmd_erase(copy, print, &why, &changed), "%s: not taken", line);
    return why;
}

static void test_commands(void)
{
    fresh();
    used_card(16, 0);
    CHECK(command("erase go 04A1B2C3") && !command("erase") && strstr(got, "state idle"), "%s", got);
    CHECK(!command("erase look"), "look");
    settle();
    CHECK(!command("erase") && strstr(got, "state ready") && strstr(got, "card 04A1B2C3") &&
              strstr(got, "start possible"),
          "%s", got);
    CHECK(command("erase go 11223344") && !fake_writes, "another UID");
    CHECK(!command("erase go 04a1b2c3"), "go");
    CHECK(command("erase look") != NULL, "a second job over a running one");
    CHECK(!command("erase stop"), "stop");
    settle();
    CHECK(!command("erase") && strstr(got, "result not finished"), "%s", got);
    CHECK(command("erase now"), "unknown word");
    quiet("commands");

    two_chips(false);
    CHECK(command("erase show lf"), "nothing looked at");
    CHECK(!command("erase look"), "look");
    settle();
    CHECK(!command("erase") && strstr(got, "chip hf 04A1B2C3 (shown): start possible") &&
              strstr(got, "chip lf lf: start possible") && strstr(got, "card 04A1B2C3"),
          "%s", got);
    CHECK(!command("erase show lf") && !command("erase") && strstr(got, "chip lf lf (shown)") &&
              strstr(got, "card lf") && strstr(got, "T5577, back"),
          "%s", got);
    CHECK(command("erase go 04A1B2C3") && !command("erase go lf"), "go");
    settle();
    CHECK(!command("erase") && strstr(got, "result complete") && !strstr(got, "chip "), "%s", got);
    CHECK(t55_empty() && !fake_writes, "only the chip shown");

    two_chips(false);
    CHECK(!command("erase look"), "look");
    settle();
    CHECK(!command("erase show lf") && !command("erase show hf") && !command("erase go 04A1B2C3"), "go hf");
    settle();
    CHECK(!command("erase") && strstr(got, "result complete") && sector_empty(15) && !fake_lf_writes, "%s", got);
}

int erase_suite(void)
{
    test_plain();
    test_keys();
    test_gen1a();
    test_mplus();
    test_refused_kinds();
    test_broken();
    test_moments();
    test_t55();
    test_hitag();
    test_two_chips();
    test_start();
    test_commands();
    write_abort();
    printf("  erase: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

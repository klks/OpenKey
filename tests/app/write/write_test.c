/* SPDX-License-Identifier: MIT */
/* WRITE: the jobs on the models of fake_rf.c, taken away and stopped at every step. */
#include "write_test.h"

#include <stdlib.h>

#include "erase.h"
#include "fake_text.h"
#include "fm17580.h"
#include "settings.h"
const char *lfx_t_say(const char *line); /* lfx_test.c: the command on a whole unit */
void lfx_t_unit(void);

int write_suite(void);

long checks, failures;
static uint32_t longest_step;

static char said[1500];

static void collect(void *ctx, const char *s, bool red)
{
    (void)ctx;
    snprintf(said + strlen(said), sizeof said - strlen(said), "%s%s\n", red ? "!" : "", s);
}

const char *lines(void)
{
    said[0] = 0;
    write_lines(collect, NULL);
    return said;
}

/* ---- the card in memory and the blank ---- */

card_t memory;

static const uint8_t mem_uid[4] = {0x11, 0x22, 0x33, 0x44};
static const uint8_t key_a[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6}, key_b[6] = {0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6};
static const uint8_t open_access[3] = {0xFF, 0x07, 0x80};

static uint32_t blocks_of(uint32_t sectors)
{
    return mfc_first_block(sectors - 1) + mfc_blocks(sectors - 1);
}

static void set_known(uint32_t block, bool known)
{
    for (uint32_t i = block * 16; i < block * 16 + 16; i++) {
        if (known)
            memory.known[i / 8] |= (uint8_t)(1u << (i % 8));
        else
            memory.known[i / 8] &= (uint8_t)~(1u << (i % 8));
    }
}

static void trailer(uint32_t s, const uint8_t a[6], const uint8_t acc[3], const uint8_t b[6])
{
    uint8_t *t = memory.data + 16 * (mfc_first_block(s) + mfc_blocks(s) - 1);

    memcpy(t, a, 6);
    memcpy(t + 6, acc, 3);
    t[9] = 0x69;
    memcpy(t + 10, b, 6);
}

/* a card with its own UID, data everywhere and its own keys */
static void memory_card(uint32_t type)
{
    uint32_t sectors = mfc_types[type].sectors;

    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_CLASSIC;
    memory.type = (uint8_t)type;
    memory.id.uid_len = 4;
    memcpy(memory.id.uid, mem_uid, 4);
    memory.id.sak = 0x08;
    memory.id.atqa[0] = 0x04;
    for (uint32_t i = 0; i < blocks_of(sectors) * 16; i++)
        memory.data[i] = (uint8_t)(i * 3 + 5);
    memcpy(memory.data, mem_uid, 4);
    memory.data[4] = 0x11 ^ 0x22 ^ 0x33 ^ 0x44;
    for (uint32_t s = 0; s < sectors; s++)
        trailer(s, key_a, open_access, key_b);
    for (uint32_t b = 0; b < blocks_of(sectors); b++)
        set_known(b, true);
}

void fresh(void)
{
    write_kill();
    fake_rf_reset();
    fake_plat_reset();
    fake_now = 1000;
    reading_init();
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

/* what may be written: every known block of the card in memory */
static void load(void)
{
    memcard_set(&memory);
    fake_may_write = true;
    memset(fake_plan, 0, sizeof fake_plan);
    for (uint32_t b = 0; b < 256; b++) {
        bool known = b < blocks_of(mfc_types[memory.type].sectors);
        for (uint32_t i = 0; known && i < 16; i++)
            known = card_byte_known(&memory, b * 16 + i);
        if (known)
            fake_plan[b / 8] |= (uint8_t)(1u << (b % 8));
    }
}

void step(void)
{
    uint64_t before = ++fake_now;

    write_step(fake_now);
    if (fake_now - before > longest_step)
        longest_step = (uint32_t)(fake_now - before);
}

bool settle(void)
{
    for (uint32_t i = 0; i < 200000 && (write_state() == WRITE_LOOKING || write_state() == WRITE_WRITING); i++)
        step();
    return write_state() != WRITE_LOOKING && write_state() != WRITE_WRITING;
}

bool look(void)
{
    const char *why = write_look(fake_now);

    CHECK(!why, "look: %s", why);
    return !why && settle();
}

/* the page's way: OK, again for the original, and yes to the question */
static void go(bool change_uid)
{
    const char *why = write_go(fake_now, NULL);

    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
    if (write_state() == WRITE_ASKING) {
        char uid[2 * ISO_UID_MAX + 1];
        card_hex(uid, memory.data, memory.id.uid_len, 0);
        CHECK(!write_answer(fake_now, change_uid ? uid : NULL), "answer");
        settle();
    }
}

static void check_quiet(const char *what)
{
    CHECK(fake_all_off(), "%s: a field is left on", what);
    CHECK(!fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK(iso_write(0, 4, memory.data) == ISO_LOCKED, "%s: the lock is open", what);
}

/* every block of the blank is the card's */
static bool copied(uint32_t sectors, uint32_t from)
{
    for (uint32_t b = from; b < blocks_of(sectors); b++) {
        if (memcmp(fake_card.data + 16 * b, memory.data + 16 * b, 16))
            return false;
    }
    return true;
}

static void expect(write_result_t r, const char *what)
{
    CHECK(write_state() == WRITE_DONE && write_result() == r, "%s: state %d result %d\n%s", what, write_state(),
          write_result(), lines());
    check_quiet(what);
}

/* the UID does not follow block 0, and block 5 does not hold: never "data only" */
static void test_uid_stays_data_differs(void)
{
    for (uint32_t differs = 0; differs < 2; differs++) {
        fresh();
        memory_card(3);
        blank(16, 0, FAKE_ALWAYS);
        load();
        look();
        uint8_t uid[4];
        memcpy(uid, fake_card.uid, 4);
        CHECK(!write_go(fake_now, NULL), "go");
        bool done = false;
        for (uint32_t i = 0; i < 200000 && write_busy(); i++) {
            step();
            if (write_state() == WRITE_ASKING) {
                char t[2 * ISO_UID_MAX + 1];
                card_hex(t, memory.data, 4, 0);
                CHECK(!write_answer(fake_now, t), "answer");
            }
            if (fake_block0_writes) {
                memcpy(fake_card.uid, uid, 4);
                if (differs && !done) {
                    fake_card.data[5 * 16] ^= 1;
                    done = true;
                }
            }
        }
        expect(differs ? WRITE_UNFINISHED : WRITE_DATA_ONLY, differs ? "block 5 differs" : "block 0 reads right");
    }
}

/* ms of the first line of the trace with what, -1: none */
static long traced_at(const char *what)
{
    const char *p = strstr(fake_trace, what);
    if (!p)
        return -1;
    while (p > fake_trace && p[-1] != '\n')
        p--;
    return strtol(p, NULL, 10);
}

/* reader 1 without a chip: switched off when given up */
static void test_no_chip(void)
{
    fresh();
    memory_card(3);
    blank(16, 1, FAKE_NEVER);
    load();
    fake_chip_missing[0] = true;
    fake_trace[0] = 0;
    fake_tracing = true;
    look();
    fake_tracing = false;
    long on = traced_at("chip on"), off = traced_at("chip power-down");
    CHECK(on >= 0 && off - on == FM_BOOT_LIMIT_MS, "no chip: on %ld, off %ld\n%s", on, off, fake_trace);
    CHECK(write_state() == WRITE_READY, "no chip: reader 2 not looked at\n%s", lines());
    fake_chip_missing[0] = false;
    write_kill();
}

/* ---- the plain cases ---- */

static void test_plain(void)
{
    static const struct {
        uint8_t block0;
        bool gen1a, change;
        write_result_t result;
        const char *name;
    } v[] = {
        {FAKE_NEVER, false, true, WRITE_DATA_ONLY, "ordinary"},
        {FAKE_ALWAYS, false, true, WRITE_COMPLETE, "changeable"},
        {FAKE_ONCE, false, true, WRITE_COMPLETE, "once"},
        {FAKE_ONCE, false, false, WRITE_DATA_ONLY, "once, kept"},
        {FAKE_NEVER, true, true, WRITE_COMPLETE, "Gen1a"},
    };

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        for (uint32_t side = 0; side < 2; side++) {
            fresh();
            memory_card(3);
            blank(16, side, v[i].block0);
            fake_card.gen1a = v[i].gen1a;
            load();
            look();
            CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s: look\n%s", v[i].name, lines());
            CHECK(!strcmp(TX(write_blank_uid()), "04A1B2C3") && (v[i].gen1a ? fake_wakes >= 1 : fake_wakes == 1), "%s: %s, %u wakes", v[i].name,
                  write_blank_uid(), (unsigned)fake_wakes);
            CHECK(strstr(lines(), "Mifare 1K") && strstr(lines(), "Its data will be replaced.") &&
                      (!v[i].gen1a == !strstr(lines(), "Gen1a")),
                  "%s: shown\n%s", v[i].name, lines());
            CHECK(write_go(fake_now, "04A1B2C4") && !fake_writes, "%s: another UID", v[i].name);
            go(v[i].change);
            expect(v[i].result, v[i].name);
            CHECK(copied(16, v[i].result == WRITE_COMPLETE ? 0 : 1), "%s: data", v[i].name);
            CHECK(fake_block0_writes == (v[i].result == WRITE_COMPLETE || (v[i].change && !v[i].gen1a) ? 1u : 0u),
                  "%s: %u writes of block 0", v[i].name, (unsigned)fake_block0_writes);
            if (v[i].result == WRITE_COMPLETE) {
                CHECK(strstr(lines(), "64 of 64 blocks equal, same UID."), "%s: %s", v[i].name, lines());
                /* again: nothing differs, so nothing is written */
                look();
                CHECK(strstr(lines(), "Is this the original?"), "%s: asks\n%s", v[i].name, lines());
                uint32_t writes = fake_writes;
                CHECK(write_go(fake_now, NULL) && write_confirming() && fake_writes == writes, "%s: once", v[i].name);
                go(true);
                expect(WRITE_COMPLETE, "again");
                CHECK(fake_writes == writes, "%s: %u frames for an equal blank", v[i].name,
                      (unsigned)(fake_writes - writes));
            } else {
                CHECK(strstr(lines(), "The UID stays 04 A1 B2 C3."), "%s: %s", v[i].name, lines());
            }
        }
    }
}

/* an ordinary blank that gets other keys keeps them when the job runs again */
static void test_sizes(void)
{
    static const uint32_t types[] = {0, 1, 2, 3, 4};

    for (uint32_t i = 0; i < 5; i++) {
        uint32_t t = types[i], sectors = mfc_types[t].sectors;
        fresh();
        memory_card(t);
        blank(sectors, 0, FAKE_ALWAYS);
        load();
        look();
        CHECK(write_state() == WRITE_READY && write_allowed(), "%s: look\n%s", mfc_types[t].name, lines());
        go(true);
        expect(WRITE_COMPLETE, mfc_types[t].name);
        CHECK(copied(sectors, 0), "%s: data", mfc_types[t].name);
    }
}

/* ---- the table of WRITE.md: what is shown, and what forbids ---- */

static void refused(const char *what, const char *line)
{
    look();
    if (write_state() == WRITE_READY) {
        CHECK(!write_allowed() && strstr(lines(), line), "%s: allowed, or not said\n%s", what, lines());
        CHECK(write_go(fake_now, NULL) && write_go(fake_now, "04A1B2C3"), "%s: started", what);
    } else {
        CHECK(write_state() == WRITE_DONE && strstr(lines(), line), "%s: %s", what, lines());
    }
    settle();
    CHECK(!fake_writes, "%s: written", what);
    check_quiet(what);
}

/* a reader without a chip reads FF: said so, not taken for two cards */
static void test_no_chip_said(void)
{
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    fake_chip_missing[0] = fake_chip_missing[1] = true;
    refused("no chips", "The reader does not answer.");
    CHECK(!strstr(lines(), "Only the blank"), "no chips: two cards\n%s", lines());

    fresh(); /* the blank on reader 1, which has none; reader 2 finds nothing */
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    fake_chip_missing[0] = true;
    refused("no chip on reader 1", "The reader does not answer.");

    fresh(); /* gone between look and write: nothing written */
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    look();
    CHECK(write_state() == WRITE_READY, "chip gone: look\n%s", lines());
    fake_chip_missing[0] = true;
    go(false);
    expect(WRITE_NONE, "chip gone");
    CHECK(strstr(lines(), "The reader does not answer.") && !fake_writes, "chip gone: %u writes\n%s",
          (unsigned)fake_writes, lines());
    fake_chip_missing[0] = false;
}

static void test_table(void)
{
    static const uint8_t read_only[3] = {0x07, 0x87, 0x8F}; /* data blocks read only, trailer never */
    static const uint8_t bad[3] = {0xFF, 0x07, 0x81};
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};

    fresh();
    memory_card(3);
    load();
    refused("nothing there", "No blank found.");
    CHECK(!fake_wakes, "%u wakes with nothing there", (unsigned)fake_wakes);

    fresh(); /* an Ultralight or NTAG: no wake-up, no login, no block 255 */
    memory_card(3);
    fake_classic(16, 0, 7);
    fake_card.sectors = 0;
    fake_card.sak = 0x00;
    load();
    refused("an NTAG", "Not a Mifare blank.");
    CHECK(!fake_wakes && !fake_logins, "NTAG: %u wakes, %u logins", (unsigned)fake_wakes, (unsigned)fake_logins);

    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    fake_add(0, 0, other, 4);
    load();
    refused("two cards", "Only the blank, please.");

    fresh();
    memory_card(3);
    blank(5, 0, FAKE_NEVER);
    load();
    refused("smaller", "!The blank is smaller than the card.");

    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    fake_sector(3, other, NULL, other);
    fake_sector(9, other, NULL, other);
    load();
    refused("unknown keys", "!Sectors 3, 9 cannot be opened.");

    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    fake_sector(5, NULL, read_only, NULL);
    load();
    refused("read only", "!Sector 5: the access bits forbid a block.");

    fresh();
    memory_card(3);
    trailer(7, key_a, bad, key_b);
    blank(16, 0, FAKE_NEVER);
    load();
    refused("contradiction", "!Sector 7: access bits contradict themselves.");

    fresh();
    memory_card(3);
    memory.data[4] ^= 1;
    blank(16, 0, FAKE_ALWAYS);
    load();
    refused("check byte", "!UID and check byte in block 0 do not fit.");

    /* shown, not forbidding */
    fresh();
    memory_card(3);
    for (uint32_t b = 20; b < 24; b++)
        set_known(b, false);
    blank(16, 0, FAKE_ALWAYS);
    load();
    look();
    CHECK(write_allowed() && strstr(lines(), "Blocks 20 to 23 are unknown and stay as they are."), "%s", lines());
    uint8_t before[64];
    memcpy(before, fake_card.data + 320, 64);
    go(true);
    expect(WRITE_COMPLETE, "unknown blocks");
    CHECK(!memcmp(before, fake_card.data + 320, 64), "an unknown block changed");

    static const uint8_t final_access[3] = {0xF7, 0x8F, 0x00}; /* trailer condition 4: access never again */
    uint8_t c[4];
    CHECK(mfc_access(final_access, c) && c[3] == 4, "condition %u", c[3]);
    fresh();
    memory_card(3);
    trailer(5, key_a, final_access, key_b);
    blank(16, 0, FAKE_ALWAYS);
    load();
    look();
    CHECK(write_allowed() && strstr(lines(), "Sector 5 cannot be changed again afterwards."), "%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "final access");

    /* the battery */
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_ALWAYS);
    load();
    look();
    write_stop();
    CHECK(write_state() == WRITE_IDLE && write_go(fake_now, NULL) && !fake_writes, "BACK on the page");
    check_quiet("left");

    /* the card in memory changed after the look */
    fresh();
    blank(16, 0, FAKE_ALWAYS);
    load();
    look();
    memcard_edited();
    CHECK(write_go(fake_now, NULL) && !fake_writes, "changed memory");

    /* another card at go */
    fresh();
    blank(16, 0, FAKE_ALWAYS);
    load();
    look();
    fake_card.uid[0] ^= 1;
    CHECK(!write_go(fake_now, NULL), "go");
    settle();
    CHECK(strstr(lines(), "Another card. Nothing written.") && !fake_writes, "%s", lines());
    check_quiet("another card");
}

/* ---- the QL88 (ql88_huid.md section 3) ---- */

static void ql88_blank(bool locked)
{
    static const uint8_t b17[6] = {0x70, 0x7B, 0x11, 0xFC, 0x14, 0x81},
                         open_b[3] = {0x7F, 0x07, 0x88}; /* key B is a key */

    blank(18, 0, locked ? FAKE_NEVER : FAKE_ONCE);
    fake_sector(17, NULL, open_b, b17);
}

static void test_ql88(void)
{
    for (uint32_t locked = 0; locked < 2; locked++) {
        uint8_t last[64];
        fresh();
        memory_card(3);
        ql88_blank(locked);
        load();
        memcpy(last, fake_card.data + 16 * 68, 64);
        look();
        CHECK(write_allowed() && strstr(lines(), "QL88"), "look\n%s", lines());
        go(true);
        expect(locked ? WRITE_DATA_ONLY : WRITE_COMPLETE, "QL88");
        CHECK(!memcmp(last, fake_card.data + 16 * 68, 64), "sector 17 changed");
        CHECK(copied(16, locked ? 1 : 0), "data");
    }
}

/* ---- the field lost, or BACK, at every single step; then WRITE again ---- */

typedef struct {
    const char *name;
    uint8_t block0;
    bool gen1a, calc;
    write_result_t result;
    int made; /* of blank_cases.h, 0: by the fields above */
} blank_kind_t;

static const blank_kind_t kinds[] = {
    {"ordinary", FAKE_NEVER, false, false, WRITE_DATA_ONLY},
    {"once", FAKE_ONCE, false, false, WRITE_COMPLETE},
    {"Gen1a", FAKE_NEVER, true, false, WRITE_COMPLETE},
    {"UID keys", FAKE_ONCE, false, true, WRITE_COMPLETE},
    {"Gen1b", FAKE_NEVER, true, false, WRITE_COMPLETE, 2},
    {"QL88", FAKE_ONCE, false, false, WRITE_COMPLETE, 3},
    {"HUID", FAKE_ONCE, false, false, WRITE_COMPLETE, 4},
    {"M+", FAKE_ALWAYS, false, false, WRITE_COMPLETE, 5},
    {"FUID", FAKE_ONCE, false, false, WRITE_COMPLETE, 6},
    {"QL88 used", FAKE_ONCE, false, false, WRITE_DATA_ONLY, 7},
    {"USCUID", FAKE_NEVER, false, false, WRITE_COMPLETE, 8}, /* 8 on: of blank_magic.h */
    {"USCUID by 20", FAKE_NEVER, false, false, WRITE_COMPLETE, 9},
    {"PFUID", FAKE_NEVER, false, false, WRITE_COMPLETE, 11},
    {"GDM", FAKE_NEVER, false, false, WRITE_COMPLETE, 13},
};

static void make_kind(int made);

static void setup(const blank_kind_t *k)
{
    fresh();
    memory_card(4); /* a Mini: five sectors */
    if (k->made) {
        make_kind(k->made);
    } else if (k->calc) {
        blank(5, 0, k->block0);
        uint8_t key[6];
        mfc_uid_key(fake_card.uid, mfc_keys[MFC_SOURCE_LINE].key, key);
        fake_sector(0, key, NULL, key);
        fake_sector(3, key, NULL, key);
    } else {
        blank(5, 0, k->block0);
        fake_card.gen1a = k->gen1a;
    }
    load();
}

/* every sector of the blank opens with a key WRITE tries */
static bool not_locked_out(void)
{
    for (uint32_t s = 0; s < 5; s++) {
        const uint8_t *t = fake_trailer(s);
        bool ok = false;
        uint8_t calc[6];
        static const uint8_t factory[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        ok = !memcmp(t, factory, 6) || !memcmp(t, key_a, 6);
        for (uint32_t line = 0; line < MFC_CALC; line++) { /* from the UID the blank has */
            mfc_uid_key(fake_card.uid, mfc_keys[MFC_SOURCE_LINE + line].key, calc);
            ok |= !memcmp(t, calc, 6);
        }
        if (!ok)
            return false;
    }
    return true;
}

static void again(const blank_kind_t *k, uint32_t at, const char *how)
{
    bool was_uid = !memcmp(fake_card.uid, mem_uid, 4);

    fake_remove_after = -1;
    fake_card.present = true;
    CHECK(not_locked_out(), "%s %s %u: a sector no key opens", k->name, how, (unsigned)at);
    fake_block0_writes = 0; /* a new job, a new question */
    look();
    CHECK(write_state() == WRITE_READY && write_allowed(), "%s %s %u: not opened again (%s)\n%s", k->name, how,
          (unsigned)at, was_uid ? "new UID" : "old UID", lines());
    if (write_state() != WRITE_READY || !write_allowed())
        return;
    go(true);
    /* block 0 lost on the way of a once-changeable blank: the data still goes on */
    CHECK(write_state() == WRITE_DONE && write_result() == k->result, "%s %s %u: again %d\n%s", k->name, how,
          (unsigned)at, write_result(), lines());
    CHECK(copied(5, k->result == WRITE_COMPLETE ? 0 : 4), "%s %s %u: data", k->name, how, (unsigned)at);
    CHECK(k->made != 7 || !fake_block0_writes, "%s %s %u: block 0", k->name, how, (unsigned)at);
    check_quiet("again");
}

static void test_taken_away(void)
{
    uint32_t lost_block0 = 0;

    for (uint32_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        const blank_kind_t *k = &kinds[i];
        setup(k);
        look();
        uint32_t looked = fake_exchanges;
        go(true);
        expect(k->result, k->name);
        uint32_t all = fake_exchanges - looked;
        CHECK(all > 50 && all < 2000, "%s: %u exchanges", k->name, (unsigned)all);

        for (uint32_t late = 0; late < 2; late++) {
            const char *how = late ? "lost after" : "lost before";
            for (uint32_t at = 0; at < all; at++) {
                /* for good: the job gives up, then WRITE again. Slow: a third of them for blank_cases.h */
                if (!k->made || (at + late) % 3 == 0) {
                    setup(k);
                    look();
                    fake_remove_after = (int)at;
                    fake_remove_late = late;
                    go(true);
                    CHECK(write_state() == WRITE_DONE, "%s %s %u: state %d", k->name, how, (unsigned)at,
                          write_state());
                    check_quiet(how);
                    again(k, at, how);
                }

                /* for two seconds: the job goes on by itself */
                setup(k);
                look();
                fake_remove_after = (int)at;
                fake_remove_late = late;
                fake_return_ms = 2000;
                go(true);
                CHECK(write_state() == WRITE_DONE, "%s back %s %u: state %d", k->name, how, (unsigned)at,
                      write_state());
                check_quiet("back");
                /* the one send of block 0 may be what got lost: then the UID stays, and WRITE again */
                if (write_result() != k->result && !k->gen1a && write_result() == WRITE_DATA_ONLY &&
                    fake_block0_writes + late < 2 && strstr(lines(), "No answer to block 0")) {
                    lost_block0++;
                    again(k, at, "after block 0 was lost");
                } else {
                    CHECK(write_result() == k->result, "%s back %s %u: %d\n%s", k->name, how, (unsigned)at,
                          write_result(), lines());
                    CHECK(copied(5, k->result == WRITE_COMPLETE ? 0 : 4), "%s back %s %u: data", k->name, how,
                          (unsigned)at);
                }
            }
        }
    }
    /* the two frames of block 0, on the two blanks that take it once */
    CHECK(lost_block0 <= 18, "%u times the UID stayed", (unsigned)lost_block0);
}

static void test_stopped(void)
{
    for (uint32_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        const blank_kind_t *k = &kinds[i];
        for (uint32_t at = 0;; at += 1) {
            setup(k);
            look();
            const char *why = write_go(fake_now, NULL);
            CHECK(!why, "go: %s", why);
            uint32_t n = 0;
            for (; n < at && (write_state() == WRITE_WRITING || write_state() == WRITE_ASKING); n++) {
                if (write_state() == WRITE_ASKING)
                    CHECK(!write_answer(fake_now, "11223344"), "answer");
                step();
            }
            if (write_state() == WRITE_DONE)
                break;
            /* BACK at a step; every third one the hard way: another job starts */
            bool hard = at % 3 == 2;
            if (hard) {
                write_abort();
                settle(); /* what was begun is finished */
            } else {
                write_stop();
                settle();
                if (write_state() == WRITE_ASKING)
                    write_stop();
                CHECK(write_state() == WRITE_DONE, "%s stop %u: state %d", k->name, (unsigned)at, write_state());
            }
            check_quiet("stopped");
            again(k, at, hard ? "aborted" : "stopped");
            if (at > 100)
                at += 6;
        }
    }
}

/* refusals on the way: the job says where, and never writes block 0 twice */
static void test_refused(void)
{
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    look();
    CHECK(!write_go(fake_now, NULL), "go");
    for (uint32_t i = 0; i < 300; i++)
        step();
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};
    fake_sector(12, other, NULL, other);
    settle();
    expect(WRITE_UNFINISHED, "keys changed under the job");
    CHECK(strstr(lines(), "!Not finished: sector 12 refused."), "%s", lines());

    /* the card in memory edited under the job */
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_NEVER);
    load();
    look();
    CHECK(!write_go(fake_now, NULL), "go");
    for (uint32_t i = 0; i < 300; i++)
        step();
    uint32_t writes = fake_writes;
    memcard_edited();
    settle();
    CHECK(strstr(lines(), "The card in memory changed.") && fake_writes == writes, "%s", lines());
    expect(WRITE_UNFINISHED, "edited");

    /* no answer to the question about the UID */
    fresh();
    memory_card(3);
    blank(16, 0, FAKE_ONCE);
    load();
    look();
    CHECK(!write_go(fake_now, NULL), "go");
    settle();
    CHECK(write_state() == WRITE_ASKING && !fake_block0_writes && fake_all_off(), "asks");
    CHECK(write_answer(fake_now, "11223345") && write_state() == WRITE_ASKING, "another UID taken");
    for (uint32_t i = 0; i <= WRITE_ASK_MS; i++)
        step();
    expect(WRITE_UNFINISHED, "no answer");
    CHECK(!fake_block0_writes, "block 0 without an answer");
}

#include "blank_cases.h"

static const uint8_t factory_trailer[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07,
                                            0x80, 0x69, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t erase_zeros[16];
static void seven_from_a_card(void);

#include "blank_magic.h"

static void make_kind(int made)
{
    if (made >= 8) {
        make_magic(made - 8, 5);
        return;
    }
    static const made_t of[] = {B_PLAIN, B_PLAIN, B_GEN1B, B_QL88, B_HUID, B_MPLUS, B_FUID, B_QL88_USED};

    make_blank(of[made], 5);
}

/* a CPU or SM7 card as read: no blocks */
static void other_card(uint32_t uid_len, uint8_t atqa0, uint8_t sak)
{
    static const uint8_t uid[7] = {0x4A, 0xD7, 0xCC, 0x79, 0x12, 0x34, 0x56};

    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_OTHER;
    memory.id.uid_len = (uint8_t)uid_len;
    memcpy(memory.id.uid, uid, uid_len);
    memory.id.atqa[0] = atqa0;
    memory.id.sak = sak;
}

static void other_load(void)
{
    memcard_set(&memory);
    fake_may_write = true;
    memset(fake_plan, 0, sizeof fake_plan);
    fake_plan[0] = 1;
}

/* yes to the question, if one comes */
static void other_go(bool change)
{
    const char *why = write_go(fake_now, NULL);

    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
    if (write_state() == WRITE_ASKING) {
        char uid[2 * ISO_UID_MAX + 1];
        card_hex(uid, memory.id.uid, memory.id.uid_len, 0);
        CHECK(!write_answer(fake_now, change ? uid : NULL), "answer");
        settle();
    }
}

static void test_uid_only(void)
{
    static const uint8_t cpu_block[16] = {0x4A, 0xD7, 0xCC, 0x79, 0x4A ^ 0xD7 ^ 0xCC ^ 0x79, 0x20, 0x08, 0x00};
    static const struct {
        uint8_t block0;
        bool gen1a, change;
        write_result_t result;
        const char *name;
    } v[] = {
        {FAKE_NEVER, true, true, WRITE_COMPLETE, "Gen1a"},
        {FAKE_ALWAYS, false, true, WRITE_COMPLETE, "CUID"},
        {FAKE_ONCE, false, true, WRITE_COMPLETE, "once"},
        {FAKE_ONCE, false, false, WRITE_UNFINISHED, "once, kept"},
        {FAKE_NEVER, false, true, WRITE_UNFINISHED, "ordinary"},
    };
    static uint8_t before[4096];

    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        for (uint32_t side = 0; side < 2; side++) {
            fresh();
            other_card(4, 0x08, 0x20);
            blank(16, side, v[i].block0);
            fake_card.gen1a = v[i].gen1a;
            memcpy(before, fake_card.data, sizeof before);
            other_load();
            look();
            CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s: look\n%s", v[i].name, lines());
            CHECK(strstr(lines(), "Only the UID is copied; the CPU part cannot be copied.") &&
                      strstr(lines(), "Mifare blank"),
                  "%s: shown\n%s", v[i].name, lines());
            other_go(v[i].change);
            expect(v[i].result, v[i].name);
            CHECK(!memcmp(fake_card.data + 16, before + 16, sizeof before - 16), "%s: other blocks", v[i].name);
            if (v[i].result == WRITE_COMPLETE) {
                CHECK(!memcmp(fake_card.data, cpu_block, 16) && !memcmp(fake_card.uid, memory.id.uid, 4),
                      "%s: block 0", v[i].name);
                CHECK(strstr(lines(), "UID copied."), "%s: result\n%s", v[i].name, lines());
            } else {
                CHECK(!memcmp(fake_card.data, before, 16), "%s: block 0 stays", v[i].name);
                CHECK(!strstr(lines(), "Data only"), "%s: result\n%s", v[i].name, lines());
            }
            CHECK(fake_block0_writes <= 1, "%s: %u block 0 writes", v[i].name, (unsigned)fake_block0_writes);
        }
    }

    /* SM7; the same UID again asks first */
    fresh();
    other_card(4, 0x03, 0x08);
    blank(16, 0, FAKE_NEVER);
    fake_card.gen1a = true;
    other_load();
    look();
    other_go(true);
    expect(WRITE_COMPLETE, "SM7");
    CHECK(fake_card.data[5] == 0x08 && fake_card.data[6] == 0x03 && !fake_card.data[7], "SM7: SAK and ATQA");
    look();
    CHECK(strstr(lines(), "Is this the original?") && write_go(fake_now, NULL) && write_confirming(), "again\n%s",
          lines());

    /* 7 bytes onto a 4-byte blank: nothing */
    fresh();
    other_card(7, 0x44, 0x20);
    blank(16, 0, FAKE_ALWAYS);
    other_load();
    look();
    CHECK(write_state() == WRITE_READY && !write_allowed() && strstr(lines(), "!This blank cannot take a 7-byte UID.") &&
              write_go(fake_now, NULL) && !fake_writes,
          "7 bytes\n%s", lines());

    /* a card that has no name is not copied */
    fresh();
    other_card(4, 0x04, 0x10);
    other_load();
    CHECK(write_look(fake_now) != NULL, "unnamed");

    fresh();
    other_card(4, 0x04, 0x00);
    memory.kind = CARD_14443B;
    other_load();
    const char *why = write_look(fake_now);
    CHECK(why && !strcmp(TX(why), "An ISO 14443-B card cannot be copied.") && !fake_exchanges, "B: %s", why);

    /* taken away at every exchange: nothing but block 0 is ever touched */
    for (uint32_t gen1a = 0; gen1a < 2; gen1a++) {
        for (uint32_t at = 0; at < 60; at++) {
            fresh();
            other_card(4, 0x08, 0x20);
            blank(16, 0, gen1a ? FAKE_NEVER : FAKE_ALWAYS);
            fake_card.gen1a = gen1a;
            memcpy(before, fake_card.data, sizeof before);
            other_load();
            look();
            if (!write_allowed())
                break;
            fake_remove_after = (int)at;
            fake_return_ms = 300;
            other_go(true);
            CHECK(write_state() == WRITE_DONE, "away at %u: state %d", at, write_state());
            check_quiet("away");
            CHECK(!memcmp(fake_card.data + 16, before + 16, sizeof before - 16), "away at %u: other blocks", at);
            CHECK(write_result() != WRITE_COMPLETE || !memcmp(fake_card.data, cpu_block, 16), "away at %u", at);
            CHECK(write_result() != WRITE_DATA_ONLY, "away at %u: data only", at);
        }
    }
}

/* ---- SAK and ATQA after block 0: from a new field, docs/WRITE.md ---- */

static void test_sak_atqa(void)
{
    static const struct {
        bool gen1a;
        const char *name;
    } v[] = {{true, "Gen1a"}, {false, "CUID"}};

    for (uint32_t full = 0; full < 2; full++) {
        for (uint32_t i = 0; i < 2; i++) {
            for (uint32_t side = 0; side < 2; side++) {
                fresh();
                if (full) {
                    memory_card(3); /* 1K */
                    memory.id.sak = memory.data[5] = 0x88;
                    memory.id.atqa[0] = memory.data[6] = 0x02;
                    memory.data[7] = 0;
                } else {
                    other_card(4, 0x08, 0x20);
                }
                blank(16, side, v[i].gen1a ? FAKE_NEVER : FAKE_ALWAYS);
                fake_card.gen1a = fake_card.sak_at_power = v[i].gen1a;
                if (full)
                    load();
                else
                    other_load();
                look();
                if (full)
                    go(true);
                else
                    other_go(true);
                expect(WRITE_COMPLETE, v[i].name);
                bool warned = strstr(lines(), "SAK is 08, not ") && strstr(lines(), "ATQA is 0004, not ");
                bool silent = !strstr(lines(), "SAK is") && !strstr(lines(), "ATQA is");
                CHECK(v[i].gen1a ? silent : warned, "%s %s: SAK and ATQA\n%s", v[i].name, full ? "full" : "UID", lines());
            }
        }
    }

    /* gone at any exchange: never a mismatch that is not there */
    for (uint32_t at = 0; at < 60; at++) {
        fresh();
        other_card(4, 0x08, 0x20);
        blank(16, 0, FAKE_NEVER);
        fake_card.gen1a = fake_card.sak_at_power = true;
        other_load();
        look();
        if (!write_allowed())
            break;
        fake_remove_after = (int)at; /* and it stays away */
        other_go(true);
        check_quiet("SAK, away");
        CHECK(!strstr(lines(), "SAK is") && !strstr(lines(), "ATQA is"), "away at %u\n%s", at, lines());
    }
}

/* ---- onto a phone or wristband ---- */

static const uint8_t ff[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static bool phone_look(uint32_t which)
{
    const char *why = write_look_phone(which, fake_now);

    CHECK(!why, "phone look: %s", why);
    return !why && settle() && write_state() == WRITE_READY;
}

/* what a card for step 2 holds: the card's block 0, factory trailers, no data */
static bool is_stand_in(void)
{
    static const uint8_t zero[16], trail[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x80, 0x69,
                                                0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    bool ok = !memcmp(fake_card.data, memory.data, 16);

    for (uint32_t b = 1; b < 64; b++)
        ok &= !memcmp(fake_card.data + 16 * b, b % 4 == 3 ? trail : zero, 16);
    return ok;
}

/* the phone after step 2: the card's UID, factory keys, block 0 its own */
static void phone(uint8_t sak)
{
    blank(16, 0, FAKE_NEVER);
    memcpy(fake_card.uid, mem_uid, 4);
    memcpy(fake_card.data, memory.data, 5);
    fake_card.data[5] = 0x5C;
    fake_card.sak = sak;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] = 0xFE;
}

static void test_phone_card(void)
{
    for (uint32_t v = 0; v < 3; v++) { /* a Gen1a, a CUID, a CUID with the card's keys on it */
        fresh();
        memory_card(3);
        blank(16, 0, FAKE_ALWAYS);
        fake_card.gen1a = v == 0;
        for (uint32_t s = 0; v == 2 && s < 16; s++)
            fake_sector(s, key_a, open_access, key_b);
        load();
        memset(fake_plan, 0xFF, sizeof fake_plan);
        CHECK(phone_look(PHONE_CARD) && write_allowed() && write_phone() == PHONE_CARD && !fake_writes, "%u: %s",
              (unsigned)v, lines());
        CHECK(strstr(lines(), "Will be wiped"), "%s", lines());
        go(true);
        expect(WRITE_COMPLETE, "stand-in");
        CHECK(is_stand_in() && strstr(lines(), "The card is ready."), "%u: %s", (unsigned)v, lines());
        /* again: it has the UID and nothing on it */
        CHECK(phone_look(PHONE_CARD) && write_allowed(), "again: %s", lines());
    }

    static uint8_t was[1024];
    for (uint32_t keep = 0; keep < 2; keep++) { /* an ordinary card with data, and BACK on the question */
        fresh();
        memory_card(3);
        blank(16, 0, keep ? FAKE_ALWAYS : FAKE_NEVER);
        memset(fake_card.data + 64, 0x5A, 48);
        fake_sector(5, key_a, open_access, key_b);
        memcpy(was, fake_card.data, sizeof was);
        load();
        memset(fake_plan, 0xFF, sizeof fake_plan);
        CHECK(phone_look(PHONE_CARD) && write_allowed(), "%s", lines());
        go(!keep);
        expect(WRITE_NONE, "ordinary");
        CHECK(!memcmp(was, fake_card.data, sizeof was) && fake_writes == (keep ? 0u : 1u), "%u: %u frames",
              (unsigned)keep, (unsigned)fake_writes);
        CHECK(strstr(lines(), keep ? "The UID is kept. Nothing was written."
                                   : "This card's UID cannot be changed. Nothing was written."), "%s", lines());
    }

    fresh(); /* the original: it would be wiped */
    memory_card(3);
    blank(16, 0, FAKE_ALWAYS);
    memcpy(fake_card.uid, mem_uid, 4);
    memcpy(fake_card.data, memory.data, 16 * 64);
    load();
    CHECK(phone_look(PHONE_CARD) && !write_allowed() && strstr(lines(), "may be the original"), "%s", lines());
    CHECK(write_go(fake_now, NULL) && !fake_writes, "original written");

    fresh(); /* a UID that goes once */
    memory_card(3);
    blank(16, 0, FAKE_ONCE);
    memcpy(fake_card.uid, "\xAA\x55\xC3\x96", 4);
    memcpy(fake_card.data, "\xAA\x55\xC3\x96\xAA", 5);
    load();
    CHECK(phone_look(PHONE_CARD) && !write_allowed() && strstr(lines(), "goes only once"), "%s", lines());
    CHECK(write_go(fake_now, NULL) && !fake_writes, "FUID written");
}

static void test_phone_image(void)
{
    static const uint8_t saks[] = {0x08, 0x28};

    for (uint32_t i = 0; i < 2; i++) {
        fresh();
        memory_card(3);
        phone(saks[i]);
        load();
        fake_plan[0] = 0xFE;
        CHECK(phone_look(PHONE_IMAGE) && write_allowed() && !write_phone_has_keys(), "phone: %s", lines());
        CHECK(strstr(lines(), "63 blocks to write"), "%s", lines());
        CHECK(write_go(fake_now, NULL) && write_confirming() && !fake_writes, "no question");
        settle();
        CHECK(!fake_writes && write_state() == WRITE_READY, "written without the OK");
        go(true);
        expect(WRITE_COMPLETE, "phone");
        CHECK(copied(16, 1) && fake_card.data[5] == 0x5C && !fake_block0_writes && !fake_wakes, "%u, %u wakes",
              (unsigned)fake_block0_writes, (unsigned)fake_wakes);
        CHECK(strstr(lines(), "63 of 63 blocks read back equal."), "%s", lines());
    }

    /* once more: it has the card's keys now, as the original would */
    uint32_t writes = fake_writes;
    CHECK(phone_look(PHONE_IMAGE) && write_allowed() && write_phone_has_keys(), "%s", lines());
    CHECK(write_go(fake_now, NULL) && write_confirming(), "no question");
    go(true);
    expect(WRITE_COMPLETE, "phone again");
    CHECK(fake_writes == writes, "%u frames", (unsigned)(fake_writes - writes));

    /* its keys are neither the factory's nor the card's */
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};
    fresh();
    memory_card(3);
    phone(0x08);
    fake_sector(5, other, NULL, other);
    load();
    uint8_t before[1024];
    memcpy(before, fake_card.data, sizeof before);
    CHECK(phone_look(PHONE_IMAGE) && !write_allowed() && strstr(lines(), "!Sector 5 refused the keys."), "%s", lines());
    CHECK(write_go(fake_now, NULL) && !fake_writes && !memcmp(before, fake_card.data, sizeof before), "written");
    check_quiet("changed keys");

    static const struct {
        uint8_t uid0, sak;
        const char *say;
    } wrong[] = {{0x55, 0x08, "Another UID"}, {0x08, 0x20, "Random UID"}, {0x11, 0x20, "not a Classic 1K"}};
    for (uint32_t i = 0; i < 3; i++) {
        fresh();
        memory_card(3);
        phone(wrong[i].sak);
        fake_card.uid[0] = wrong[i].uid0;
        load();
        CHECK(phone_look(PHONE_IMAGE) && !write_allowed() && strstr(lines(), wrong[i].say), "%s", lines());
        CHECK(write_go(fake_now, NULL) && !fake_writes, "%s: written", wrong[i].say);
    }

    fresh();
    memory_card(3);
    load();
    CHECK(!phone_look(PHONE_IMAGE) && strstr(lines(), "Screen on?"), "%s", lines());
    check_quiet("no phone");

    /* stopped, taken away: a second run finishes */
    for (uint32_t gone = 0; gone < 2; gone++) {
        fresh();
        memory_card(3);
        phone(0x08);
        load();
        fake_plan[0] = 0xFE;
        CHECK(phone_look(PHONE_IMAGE) && write_go(fake_now, NULL) && !write_go(fake_now, NULL), "%s", lines());
        while (write_state() == WRITE_WRITING && fake_writes < 20)
            step();
        if (gone)
            fake_card.present = false;
        else
            write_stop();
        settle();
        expect(WRITE_UNFINISHED, gone ? "taken away" : "stopped");
        fake_card.present = true;
        CHECK(phone_look(PHONE_IMAGE) && write_allowed(), "after: %s", lines());
        go(true);
        expect(WRITE_COMPLETE, "second run");
        CHECK(copied(16, 1) && !fake_block0_writes, "data");
    }
}

static void test_phone_check(void)
{
    fresh();
    memory_card(3);
    load();
    CHECK(!phone_check(), "%s", phone_check());
    set_known(7, false); /* a key not found */
    load();
    CHECK(phone_check() && write_look_phone(PHONE_IMAGE, fake_now) && write_state() == WRITE_IDLE, "unknown keys");
    memory_card(4);
    load();
    CHECK(phone_check(), "Mini");
    memory_card(3);
    memory.id.uid_len = 7;
    load();
    CHECK(phone_check(), "7-byte UID");
    memory_card(3);
    memory.data[4] ^= 1;
    load();
    CHECK(phone_check(), "check byte");
    memory_card(3);
    memory.data[16 * 3 + 8] ^= 1;
    load();
    CHECK(phone_check(), "access bits");
}

#include "blank_after.h"
#include "blank_lock.h"

/* a card for step 1 of a phone is neither locked nor sealed */
static void test_phone_after(void)
{
    static const int kinds[] = {M_UFUID, M_PFUID};

    for (uint32_t i = 0; i < 2; i++) {
        fresh();
        memory_card(3);
        make_magic(kinds[i], 16);
        load();
        CHECK(phone_look(PHONE_CARD) && write_allowed(), "%s", lines());
        go(true);
        CHECK(write_state() == WRITE_DONE && !write_seal_offered() && !strstr(lines(), "Seal this blank?"),
              "%s: seal offered\n%s", magics[kinds[i]].name, lines());
    }

    fresh();
    memory_card(3);
    make_blank(B_MPLUS, 16);
    load();
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    CHECK(phone_look(PHONE_CARD) && write_allowed() && !strstr(lines(), "M+ lock"), "%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "stand-in on an M+");
    CHECK(cond(1, 0) == 0 && cond(0, 0) == 0 && !strstr(lines(), "lock:"), "locked\n%s", lines());
    settings_set(SET_MLOCK, MLOCK_NONE, fake_now);
}

int write_suite(void)
{
    test_phone_check();
    test_phone_card();
    test_phone_image();
    test_phone_after();
    test_uid_stays_data_differs();
    test_no_chip();
    test_plain();
    test_uid_only();
    test_sak_atqa();
    test_sizes();
    test_table();
    test_no_chip_said();
    test_ql88();
    test_taken_away();
    test_stopped();
    test_refused();
    test_kinds();
    test_twin();
    test_seven();
    test_magic();
    test_after();
    test_lock_by_b();
    test_em4100();
    test_lf_kinds();
    test_content();
    test_password();
    test_far_password();
    test_em4305();
    CHECK(longest_step <= 20, "a step of %u ms", (unsigned)longest_step);
    printf("  write: %ld checks, %ld failures, longest step %u ms\n", checks, failures, (unsigned)longest_step);
    return failures ? 1 : 0;
}

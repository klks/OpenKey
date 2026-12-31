/* SPDX-License-Identifier: MIT */
/* USCUID, UFUID, PFUID, M1-7B and the 80 login (spec/mifare_blanks.md), part of write/write_test.c. */

/* M_GDM and on: no wake-up */
enum { M_USCUID40, M_USCUID20, M_UFUID, M_PFUID, M_M17B, M_GDM, M_GDCUID, M_COUNT };

static const struct {
    const char *name;
    uint8_t config[16];
} magics[M_COUNT] = {
    /* the delivered configurations of the spec */
    [M_USCUID40] = {"USCUID blank", {0x7A, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x08}},
    [M_USCUID20] = {"USCUID blank", {0x7A, 0xFF, 0x85, 0, 0, 0, 0, 0, 0, 0xFF, 0, 0, 0, 0, 0, 0x08}},
    [M_UFUID] = {"UFUID blank", {0x7A, 0xFF, 0, 0, 0, 0, 0, 0, 0xBA, 0xFA, 0, 0, 0, 0, 0, 0x08}},
    [M_PFUID] = {"PFUID blank", {0x7A, 0xFF, 0, 0, 0, 0, 0, 0, 0xBA, 0xFA, 0x35, 0x85, 0, 0, 0, 0x08}},
    [M_M17B] = {"M1-7B blank", {0x7A, 0xFF, 0x85, 1, 2, 1, 0x5A, 0, 0, 0x5A, 0, 0x5A, 0, 0x5A, 0, 0x08}},
    [M_GDM] = {"GDM blank", {0x85, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x5A, 0x5A, 0, 0, 0, 0x08}},
    [M_GDCUID] = {"GDM blank", {0x85, 0, 0, 0, 0, 0, 0, 0x5A, 0, 0xFF, 0, 0x5A, 0, 0, 0, 0x08}},
};

static bool woken_kind(int m) { return m < M_GDM; }

static void set_magic(int m)
{
    fake_card.magic = true;
    memcpy(fake_card.config, magics[m].config, 16);
    fake_card.pfuid = m == M_PFUID;
    fake_card.block0 = m == M_GDCUID ? FAKE_ALWAYS : FAKE_NEVER; /* to an ordinary write */
}

static void make_magic(int m, uint32_t sectors)
{
    blank(sectors, 0, FAKE_NEVER);
    set_magic(m);
}

/* the configuration is never written, and nothing of an erase reached block 0 */
static void untouched(int m, const char *what)
{
    CHECK(!memcmp(fake_card.config, magics[m].config, 16), "%s: the configuration changed", what);
}

static void test_magic_kinds(void)
{
    for (int m = 0; m < M_COUNT; m++) {
        for (uint32_t side = 0; side < 2 && m != M_M17B; side++) { /* M1-7B: 7 bytes, below */
            const char *name = magics[m].name;
            fresh();
            memory_card(3);
            blank(16, side, FAKE_NEVER);
            set_magic(m);
            load();
            look();
            CHECK(write_state() == WRITE_READY && write_allowed() && !fake_writes, "%s %d: look\n%s", name, m,
                  lines());
            CHECK(strstr(lines(), name) && strstr(lines(), "The UID can be changed again.") &&
                      strstr(lines(), "Nothing gets locked or sealed."),
                  "%s %d: said\n%s", name, m, lines());
            untouched(m, name);
            CHECK(!write_go(fake_now, NULL), "%s: go", name);
            settle();
            CHECK((write_state() == WRITE_ASKING) == !woken_kind(m), "%s %d: asks\n%s", name, m, lines());
            if (write_state() == WRITE_ASKING) {
                CHECK(!write_answer(fake_now, "11223344"), "%s: answer", name);
                settle();
            }
            expect(WRITE_COMPLETE, name);
            CHECK(copied(16, 0), "%s %d: data\n%s", name, m, lines());
            CHECK(!memcmp(fake_card.uid, mem_uid, 4), "%s %d: UID", name, m);
            CHECK(strstr(lines(), "64 of 64 blocks equal, same UID."), "%s %d\n%s", name, m, lines());
            untouched(m, name);
        }
    }

    /* the kinds that were there before stay what they were, and no E0 makes them another */
    static const struct {
        made_t kind;
        const char *name;
    } old[] = {{B_GEN1A, "Gen1a blank"}, {B_GEN1B, "Gen1b blank"}, {B_PLAIN, "Kind of blank not known"},
               {B_QL88, "QL88 blank"}, {B_MPLUS, "M+ blank"}};
    for (uint32_t i = 0; i < sizeof old / sizeof old[0]; i++) {
        fresh();
        memory_card(3);
        make_blank(old[i].kind, 16);
        load();
        look();
        CHECK(strstr(lines(), old[i].name) && !strstr(lines(), "CUID blank") && !strstr(lines(), "GDM") &&
                  !strstr(lines(), "M1-7B"),
              "%s\n%s", old[i].name, lines());
    }

    /* the settings take the UID from elsewhere: data only, block 0 not sent */
    fresh();
    memory_card(3);
    make_magic(M_USCUID40, 16);
    fake_card.config[9] = 0x69;
    load();
    look();
    CHECK(strstr(lines(), "The blank's settings keep its UID."), "%s", lines());
    go(true);
    expect(WRITE_DATA_ONLY, "byte 9");
    CHECK(!fake_block0_writes && copied(16, 1), "byte 9: block 0 %u", (unsigned)fake_block0_writes);

    /* shadow mode on a woken kind: the backdoor writes stay, so it completes */
    fresh();
    memory_card(3);
    make_magic(M_USCUID20, 16);
    fake_card.config[10] = 0x5A;
    load();
    look();
    go(true);
    expect(WRITE_COMPLETE, "shadow, woken");
}

/* the 80 login does not reach the blocks: keys, and what does not stay is found out */
static void test_magic_no80(void)
{
    /* CUID mode: an ordinary write does it all */
    fresh();
    memory_card(3);
    make_magic(M_GDCUID, 16);
    fake_card.no80write = true;
    load();
    look();
    go(true);
    expect(WRITE_COMPLETE, "no80, CUID");
    CHECK(copied(16, 0), "no80, CUID: data");

    /* no CUID mode: the data only */
    fresh();
    memory_card(3);
    make_magic(M_GDM, 16);
    fake_card.config[10] = 0;
    fake_card.no80write = true;
    load();
    look();
    go(true);
    expect(WRITE_DATA_ONLY, "no80");
    CHECK(copied(16, 1) && strstr(lines(), "The blank refused block 0."), "no80\n%s", lines());

    /* shadow mode on top: nothing lasts, and the result says so */
    fresh();
    memory_card(3);
    make_magic(M_GDM, 16);
    fake_card.no80write = true;
    load();
    look();
    go(true);
    expect(WRITE_UNFINISHED, "no80, shadow");
}

static void test_magic_erase(void)
{
    for (int m = 0; m < M_COUNT; m++) {
        const char *name = magics[m].name;
        uint8_t block0[16];

        fresh();
        make_magic(m, 16);
        fake_sector(2, key_a, NULL, key_b);
        if (!woken_kind(m)) { /* the keys of an ordinary card are needed */
            memory_card(3);
            memcard_set(&memory);
        }
        memcpy(block0, fake_card.data, 16);
        fake_may_write = true;
        memset(fake_plan, 0xFF, sizeof fake_plan);
        fake_plan[0] &= 0xFE;
        CHECK(!erase_look(fake_now), "%s: erase look", name);
        for (uint32_t i = 0; i < 200000 && erase_state() == WRITE_LOOKING; i++)
            step();
        CHECK(erase_state() == WRITE_READY && erase_allowed(), "%s %d: erase ready\n%s", name, m, lines());
        CHECK(!erase_go(fake_now, NULL), "%s %d: erase go", name, m);
        for (uint32_t i = 0; i < 200000 && erase_state() == WRITE_WRITING; i++)
            step();
        CHECK(erase_state() == WRITE_DONE && write_result() == WRITE_COMPLETE, "%s %d: erased %d", name, m,
              write_result());
        CHECK(!memcmp(block0, fake_card.data, 16) && !fake_block0_writes, "%s %d: block 0", name, m);
        for (uint32_t b = 1; b < 64; b++) {
            const uint8_t *d = fake_card.data + 16 * b;
            bool ok = b % 4 == 3 ? !memcmp(d, factory_trailer, 16) : !memcmp(d, erase_zeros, 16);
            CHECK(ok, "%s %d: block %u", name, m, (unsigned)b);
        }
        untouched(m, name);
        check_quiet("erase");
    }
}

/* taken away at every exchange of a PFUID look: the 16 bytes are never sent */
static void test_magic_pfuid(void)
{
    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = 0; at < 60; at++) {
            fresh();
            memory_card(4);
            make_magic(M_PFUID, 5);
            load();
            fake_remove_after = (int)at;
            fake_remove_late = late;
            fake_return_ms = 300;
            look();
            check_quiet("PFUID look");
            untouched(M_PFUID, "PFUID");
        }
    }
    /* the ACK alone tells it; on either wake-up */
    fresh();
    memory_card(3);
    make_magic(M_PFUID, 16);
    fake_card.config[2] = 0x85;
    load();
    look();
    CHECK(strstr(lines(), "PFUID blank"), "PFUID by 20\n%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "PFUID by 20");
}

/* ---- M1-7B with a 7-byte UID ---- */

static void m17b_blank(void)
{
    fake_classic(16, 0, 7);
    fake_may_write = true;
    set_magic(M_M17B);
}

static bool hidden_right(void)
{
    static const uint8_t want[16] = {0x88, 0x04, 0x51, 0x62, 0x88 ^ 0x04 ^ 0x51 ^ 0x62, 0x04, 0x73, 0x84, 0x95, 0xA6,
                                     0x73 ^ 0x84 ^ 0x95 ^ 0xA6, 0x08, 0, 0, 0, 0};
    return !memcmp(fake_card.hidden, want, 16);
}

static void test_magic_seven(void)
{
    seven_from_a_card();
    card_t seven = memory;

    fresh();
    memory = seven;
    m17b_blank();
    load();
    look();
    CHECK(write_allowed() && strstr(lines(), "M1-7B blank") && strstr(lines(), "The UID can be changed again."),
          "7 byte\n%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "M1-7B");
    CHECK(!memcmp(fake_card.uid, uid7, 7) && hidden_right() && !memcmp(fake_card.data, memory.data, 16),
          "M1-7B: UID\n%s", lines());

    /* again: the same UID, no A8 */
    uint8_t hidden[16];
    memcpy(hidden, fake_card.hidden, 16);
    memset(fake_card.hidden, 0, 16);
    look();
    go(true);
    expect(WRITE_COMPLETE, "M1-7B again");
    CHECK(!fake_card.hidden[0], "M1-7B: A8 for the UID it has");

    /* taken away at each exchange, for good and for two seconds; WRITE again completes it */
    fresh();
    memory = seven;
    m17b_blank();
    load();
    look();
    uint32_t looked = fake_exchanges;
    go(true);
    uint32_t all = fake_exchanges - looked;
    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = 0; at < all; at += 1 + 2 * (at > 20 && at + 40 < all)) {
            for (uint32_t back = 0; back < 2; back++) {
                fresh();
                memory = seven;
                m17b_blank();
                load();
                look();
                fake_remove_after = (int)at;
                fake_remove_late = late;
                fake_return_ms = back ? 2000 : 0;
                go(true);
                CHECK(write_state() == WRITE_DONE, "M1-7B away %u: state %d", (unsigned)at, write_state());
                check_quiet("M1-7B away");
                if (write_result() != WRITE_COMPLETE) {
                    fake_remove_after = -1;
                    fake_card.present = true;
                    look();
                    go(true);
                    expect(WRITE_COMPLETE, "M1-7B once more");
                }
                CHECK(!memcmp(fake_card.uid, uid7, 7) && !memcmp(fake_card.data + 16, memory.data + 16, 32),
                      "M1-7B %u %u %u: end", (unsigned)late, (unsigned)at, (unsigned)back);
            }
        }
    }

    /* a 4-byte card onto it: the data only, no A8 */
    fresh();
    memory_card(3);
    m17b_blank();
    load();
    look();
    CHECK(strstr(lines(), "The UID lengths differ") || strstr(lines(), "cannot take"), "4 onto M1-7B\n%s", lines());
    go(true);
    expect(WRITE_DATA_ONLY, "4 onto M1-7B");
    CHECK(!fake_card.hidden[0] && !fake_block0_writes, "4 onto M1-7B: a UID frame");

    /* other USCUIDs with a 7-byte UID: no known way */
    fresh();
    memory = seven;
    fake_classic(16, 0, 7);
    fake_may_write = true;
    set_magic(M_USCUID40);
    load();
    look();
    CHECK(strstr(lines(), "No known way to set a 7-byte UID here."), "%s", lines());
    go(true);
    expect(WRITE_DATA_ONLY, "7 onto USCUID");
}

/* the lowest layer: without a plan none of the new frames goes out */
static void test_magic_lock(void)
{
    uint8_t out[16], nt[4];

    fresh();
    make_magic(M_M17B, 16);
    iso_lock_close();
    CHECK(iso_wake20(0) == 0 && iso_config(0, out) == CFG_NONE && !iso_ask80(0, nt) && !iso_login80(0, 0, mem_uid) &&
              iso_write_uid7(0, 8) == ISO_LOCKED && !fake_exchanges,
          "open without a lock");
}

/* mf magic: what it hears, and it writes nothing */
static void test_magic_command(void)
{
    static const struct {
        int m;
        const char *a, *b;
    } v[] = {
        {M_USCUID40, "config after 40: 7A FF 00", "80 00: no answer"},
        {M_PFUID, "config after 40: ACK, waits to be written (PFUID)", "PFUID blank"},
        {M_M17B, "20 23: both answered", "80 00: 12 34 56 78"},
        {M_GDM, "40 43: no answer", "GDM blank"},
    };

    for (uint32_t i = 0; i <= sizeof v / sizeof v[0]; i++) {
        lfx_t_unit();
        if (i < sizeof v / sizeof v[0]) {
            make_magic(v[i].m, 16);
        } else {
            blank(16, 0, FAKE_NEVER);
        }
        fake_may_write = true;
        const char *out = lfx_t_say("mf magic");
        if (i < sizeof v / sizeof v[0]) {
            CHECK(strstr(out, v[i].a) && strstr(out, v[i].b), "mf magic %u: %s", (unsigned)i, out);
            untouched(v[i].m, "mf magic");
        } else {
            CHECK(strstr(out, "Kind of blank not known") && strstr(out, "80 00: no answer"), "plain: %s", out);
        }
        CHECK(!fake_writes && !fake_violations && fake_all_off(), "mf magic %u wrote", (unsigned)i);
        CHECK(write_state() == WRITE_IDLE && write_go(fake_now, NULL), "mf magic is no write look");
    }
    lfx_t_unit();
    CHECK(strstr(lfx_t_say("mf magic"), "No blank found."), "nothing there");
    CHECK(strstr(lfx_t_say("mf"), "error mf magic"), "mf alone");
    fresh();
}

static void test_magic(void)
{
    test_magic_kinds();
    test_magic_no80();
    test_magic_erase();
    test_magic_pfuid();
    test_magic_seven();
    test_magic_lock();
    test_magic_command();
}

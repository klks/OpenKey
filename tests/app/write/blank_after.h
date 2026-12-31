/* SPDX-License-Identifier: MIT */
/* The seal and the M+ lock, part of write/write_test.c. */

static const uint8_t seal_block[16] = {0x85, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x08};

/* a complete copy onto this blank */
static void copy_magic(int m)
{
    fresh();
    memory_card(3);
    make_magic(m, 16);
    load();
    look();
    go(true);
    expect(WRITE_COMPLETE, magics[m].name);
}

static void seal_now(void)
{
    fake_may_seal = true;
    const char *why = write_seal(fake_now, write_blank_uid());
    CHECK(!why, "seal: %s\n%s", why, lines());
    settle();
}

static bool sealed(void) { return !memcmp(fake_card.config, seal_block, 16); }

static void test_seal(void)
{
    /* offered for these two kinds only; nothing seals by itself (fake_may_seal is off) */
    for (int m = 0; m < M_COUNT; m++) {
        if (m == M_M17B)
            continue;
        copy_magic(m);
        bool can = m == M_UFUID || m == M_PFUID;
        CHECK(write_seal_offered() == can && !!strstr(lines(), "Seal this blank?") == can, "%s: offered\n%s",
              magics[m].name, lines());
        if (!can)
            CHECK(write_seal(fake_now, NULL) && !fake_seals, "%s: sealed", magics[m].name);
    }
    static const made_t others[] = {B_PLAIN, B_GEN1A, B_GEN1B, B_QL88, B_MPLUS};
    for (uint32_t i = 0; i < sizeof others / sizeof others[0]; i++) {
        fresh();
        memory_card(3);
        make_blank(others[i], 16);
        load();
        look();
        go(true);
        CHECK(!write_seal_offered() && write_seal(fake_now, NULL), "kind %u offered", (unsigned)i);
    }

    for (int m = M_UFUID; m <= M_PFUID; m++) {
        const char *name = magics[m].name;
        copy_magic(m);
        CHECK(write_seal(fake_now, "11223345") && !fake_seals, "%s: another UID", name);
        seal_now();
        CHECK(write_state() == WRITE_DONE && write_result() == WRITE_COMPLETE && sealed() && fake_seals == 1,
              "%s: sealed %u\n%s", name, (unsigned)fake_seals, lines());
        CHECK(strstr(lines(), "Sealed. It answers no wake-up.") && strstr(lines(), "64 of 64 blocks read back equal."),
              "%s\n%s", name, lines());
        CHECK(copied(16, 0) && !memcmp(fake_card.uid, mem_uid, 4), "%s: data", name);
        check_quiet("sealed");
        CHECK(!write_seal_offered() && write_seal(fake_now, NULL), "%s: twice", name);
        look();
        CHECK(!strstr(lines(), "UFUID") && !strstr(lines(), "PFUID"), "%s: after\n%s", name, lines());
    }

    /* the lowest layer: closed unless opened for it */
    fresh();
    make_magic(M_UFUID, 16);
    iso_lock_close();
    CHECK(iso_seal(0, false) == ISO_SEAL_ASLEEP && iso_seal(0, true) == ISO_SEAL_ASLEEP && !fake_exchanges, "open");
    iso_lock_seal(1);
    CHECK(iso_seal(0, false) == ISO_SEAL_ASLEEP && !fake_exchanges, "another reader");
    iso_lock_close();

    /* no other way there: every other step with the model ready to take it */
    for (int m = M_UFUID; m <= M_PFUID; m++) {
        copy_magic(m);
        fake_may_seal = true;
        CHECK(write_go(fake_now, NULL) && write_answer(fake_now, NULL), "go after done");
        look();
        CHECK(write_seal(fake_now, NULL), "seal before a copy");
        go(true);
        write_stop();
        look();
        const char *why = write_go(fake_now, NULL); /* the same UID: asks first */
        CHECK(why && write_confirming() && write_seal(fake_now, NULL), "seal while it waits");
        write_abort();
        CHECK(write_seal(fake_now, NULL), "seal when idle");
        CHECK(!fake_seals && !sealed(), "sealed by another path");
    }

    /* anything unexpected: nothing is written */
    static const struct {
        int m, what;
        const char *line;
    } v[] = {
        {M_UFUID, 0, "Not sealed: unexpected settings."}, /* a byte changed since the look */
        {M_PFUID, 0, "Not sealed: unexpected settings."},
        {M_UFUID, 1, "Not sealed: unexpected settings."}, /* E0 00 answered A: nothing may follow */
        {M_PFUID, 1, "Not sealed: unexpected settings."}, /* E1 00 answered A: the same */
        {M_UFUID, 2, "Not sealed: the blank refused."},
        {M_PFUID, 2, "Not sealed: the blank refused."},
        {M_UFUID, 3, "Not sealed: it still answers the wake-up."},
        {M_PFUID, 3, "Not sealed: it still answers the wake-up."},
        {M_UFUID, 4, "Not sealed: the data differs."},
        {M_UFUID, 5, "Not sealed: "}, /* two cards */
        {M_UFUID, 6, "Not sealed: the blank was taken away."},
    };
    static const uint8_t second[4] = {9, 8, 7, 6};
    for (uint32_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        uint8_t config[16];
        copy_magic(v[i].m);
        if (v[i].what == 0)
            fake_card.config[7] = 0x5A;
        if (v[i].what == 1)
            fake_card.pfuid = !fake_card.pfuid;
        fake_card.seal_nak = v[i].what == 2;
        fake_card.seal_deaf = v[i].what == 3;
        if (v[i].what == 4)
            fake_card.data[16 * 5] ^= 1;
        if (v[i].what == 5)
            fake_add(0, 0, second, 4);
        if (v[i].what == 6)
            fake_card.uid[0] ^= 1;
        memcpy(config, fake_card.config, 16);
        seal_now();
        CHECK(write_state() == WRITE_DONE && write_result() == WRITE_UNFINISHED && strstr(lines(), v[i].line),
              "refusal %u\n%s", (unsigned)i, lines());
        CHECK(!memcmp(config, fake_card.config, 16) && fake_seals == (v[i].what == 3), "refusal %u: written",
              (unsigned)i);
        check_quiet("not sealed");
    }

    /* stopped before the block: nothing */
    copy_magic(M_UFUID);
    fake_may_seal = true;
    CHECK(!write_seal(fake_now, NULL), "seal");
    write_stop();
    settle();
    CHECK(strstr(lines(), "Stopped. Not sealed.") && !fake_seals, "stopped\n%s", lines());

    /* a copy that is not complete, or of a UID only */
    fresh();
    memory_card(3);
    set_known(9, false);
    make_magic(M_UFUID, 16);
    load();
    look();
    go(true);
    CHECK(write_result() == WRITE_COMPLETE && !write_seal_offered(), "unknown block\n%s", lines());
    fresh();
    other_card(4, 0x08, 0x20);
    make_magic(M_UFUID, 16);
    other_load();
    look();
    other_go(true);
    CHECK(write_result() == WRITE_COMPLETE && !write_seal_offered(), "UID only\n%s", lines());

    /* taken away at every exchange of the seal */
    for (int m = M_UFUID; m <= M_PFUID; m++) {
        copy_magic(m);
        uint32_t before = fake_exchanges;
        seal_now();
        uint32_t all = fake_exchanges - before;
        for (uint32_t late = 0; late < 2; late++) {
            for (uint32_t at = 0; at < all; at += 1 + 6 * (at > 30 && at + 30 < all)) {
                for (uint32_t back = 0; back < 2; back++) {
                    copy_magic(m);
                    fake_remove_after = (int)at;
                    fake_remove_late = late;
                    fake_return_ms = back ? 1000 : 0;
                    seal_now();
                    CHECK(write_state() == WRITE_DONE, "away %u: state %d", (unsigned)at, write_state());
                    check_quiet("seal away");
                    CHECK(fake_seals <= 1, "away %u: %u seals", (unsigned)at, (unsigned)fake_seals);
                    CHECK(write_result() != WRITE_COMPLETE || sealed(), "away %u %u: complete\n%s", (unsigned)at,
                          (unsigned)late, lines());
                    CHECK(!sealed() || !strstr(lines(), "Not sealed"), "away %u %u: sealed but\n%s", (unsigned)at,
                          (unsigned)late, lines());
                }
            }
        }
    }
}

/* ---- the M+ lock ---- */

/* C1 C2 C3 of a group of a blank's sector */
static int cond(uint32_t s, uint32_t g)
{
    uint8_t c[4];
    return mfc_access(fake_trailer(s) + 6, c) ? c[g] : -1;
}

static const uint8_t ff6[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

/* sectors 2 and 5 of the card with factory keys */
static void mplus_card(uint32_t uid_len)
{
    if (uid_len == 7) {
        seven_from_a_card();
    } else {
        memory_card(3);
        trailer(2, ff6, open_access, ff6);
        trailer(5, ff6, open_access, ff6);
    }
}

static void mplus_blank(uint32_t uid_len)
{
    if (uid_len == 7) {
        fake_classic(16, 0, 7);
        fake_may_write = true;
        fake_card.block0 = FAKE_ALWAYS;
        fake_card.mplus = true;
        memcpy(fake_card.block255, block255_7, 16);
    } else {
        make_blank(B_MPLUS, 16);
    }
}

static bool own_keys(uint32_t s)
{
    const uint8_t *t = memory.data + 16 * (4 * s + 3);
    return memcmp(t, ff6, 6) || memcmp(t + 10, ff6, 6);
}

static void check_locked(uint32_t mode, bool seven, const char *what)
{
    for (uint32_t s = 0; s < 16; s++) {
        bool data = !seven && (mode == MLOCK_ALL || (mode == MLOCK_OWN && own_keys(s)));
        CHECK(cond(s, 3) == 1, "%s %u: trailer %u has %d", what, (unsigned)mode, (unsigned)s, cond(s, 3));
        for (uint32_t g = 0; g < 3; g++) {
            int want = data || (!s && !g) ? 2 : 0;
            CHECK(cond(s, g) == want, "%s %u: sector %u group %u has %d", what, (unsigned)mode, (unsigned)s,
                  (unsigned)g, cond(s, g));
        }
        const uint8_t *m = memory.data + 16 * (4 * s + 3);
        CHECK(!memcmp(fake_trailer(s), m, 6) && !memcmp(fake_trailer(s) + 9, m + 9, 7), "%s: keys %u", what,
              (unsigned)s);
    }
}

static void mplus_copy(uint32_t uid_len, uint32_t mode)
{
    fresh();
    mplus_card(uid_len);
    mplus_blank(uid_len);
    load();
    settings_set(SET_MLOCK, mode, fake_now);
    look();
}

static void test_mlock(void)
{
    for (uint32_t uid_len = 4; uid_len <= 7; uid_len += 3) {
        bool seven = uid_len == 7;
        uint32_t plain = 0;
        for (uint32_t mode = 0; mode < MLOCKS; mode++) {
            mplus_copy(uid_len, mode);
            if (mode == MLOCK_NONE) {
                CHECK(!strstr(lines(), "lock:") && strstr(lines(), "Nothing gets locked or sealed."), "none\n%s",
                      lines());
            } else {
                CHECK(strstr(lines(), "M+ lock: block 0 read only.") &&
                          strstr(lines(), "Locked blocks cannot be written.") &&
                          strstr(lines(), "Only their keys can unlock them.") && !strstr(lines(), "Nothing gets locked"),
                      "page %u\n%s", (unsigned)mode, lines());
                if (seven)
                    CHECK(!strstr(lines(), "read only too."), "7 bytes: data\n%s", lines());
                else
                    CHECK(strstr(lines(), mode == MLOCK_ALL ? "Sectors 0 to 15 read only too."
                                                            : "Sectors 0 to 1, 3 to 4, 6 to 15 read only too."),
                          "sectors %u\n%s", (unsigned)mode, lines());
            }
            go(true);
            expect(WRITE_COMPLETE, "M+");
            CHECK(!memcmp(fake_card.data + 16, memory.data + 16, 32), "M+ %u: data", (unsigned)mode);
            if (mode == MLOCK_NONE) {
                plain = fake_writes;
                CHECK(!strstr(lines(), "lock:") && copied(16, 0), "none: result\n%s", lines());
                continue;
            }
            CHECK(fake_writes > plain && strstr(lines(), "M+ lock: block 0 read only.") &&
                      (seven || strstr(lines(), "read only too.")),
                  "M+ %u: result\n%s", (unsigned)mode, lines());
            check_locked(mode, seven, "M+");
            /* again: it completes, and the lock is there again */
            look();
            go(true);
            expect(WRITE_COMPLETE, "M+ again");
            check_locked(mode, seven, "M+ again");
            /* with "nothing" and data that differs: the trailers are opened first */
            for (uint32_t b = 1; b < 64; b++) {
                if (b % 4 != 3)
                    memory.data[16 * b] ^= 0x5A;
            }
            load();
            settings_set(SET_MLOCK, MLOCK_NONE, fake_now);
            look();
            CHECK(write_allowed() && !strstr(lines(), "forbid") && !!strstr(lines(), "Lock is undone first: ") == !seven,
                  "M+ %u: unlock page\n%s", (unsigned)mode, lines());
            go(true);
            expect(WRITE_COMPLETE, "M+ unlocked");
            CHECK(copied(16, 0) && cond(1, 0) == 0 && cond(1, 3) == 1 && cond(0, 0) == 0, "M+ %u: not unlocked",
                  (unsigned)mode);
        }
    }

    /* another kind of blank is never locked */
    fresh();
    memory_card(3);
    make_blank(B_GEN1A, 16);
    load();
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    look();
    CHECK(!strstr(lines(), "lock:"), "Gen1a\n%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "Gen1a");
    CHECK(copied(16, 0), "Gen1a: locked");

    /* a CPU card's UID: block 0 and the trailer of sector 0 */
    fresh();
    other_card(4, 0x08, 0x20);
    make_blank(B_MPLUS, 16);
    other_load();
    fake_plan[0] |= 8;
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    look();
    CHECK(strstr(lines(), "M+ lock: block 0 read only."), "UID only\n%s", lines());
    other_go(true);
    expect(WRITE_COMPLETE, "UID only");
    static const uint8_t uid_access[4] = {0xEF, 0x07, 0x81, 0x69};
    CHECK(!memcmp(fake_trailer(0) + 6, uid_access, 4) && !memcmp(fake_trailer(0), ff6, 6) &&
              !memcmp(fake_trailer(0) + 10, ff6, 6),
          "UID only: trailer");

    /* the lock would show a key B that is secret on the card: said before the start */
    static const uint8_t secret_b[3] = {0x78, 0x77, 0x88};
    static const char reader[] = "a reader that logs in with key B may refuse the copy.";
    for (uint32_t one = 0; one < 2; one++) {
        for (uint32_t mode = 0; mode < MLOCKS; mode++) {
            fresh();
            mplus_card(4);
            if (one)
                trailer(7, key_a, secret_b, key_b);
            mplus_blank(4);
            load();
            settings_set(SET_MLOCK, mode, fake_now);
            look();
            bool warns = one && mode != MLOCK_NONE;
            CHECK(!!strstr(lines(), "Locking makes key B readable in sector 7;") == warns &&
                      !!strstr(lines(), reader) == warns && !!strstr(lines(), "key B") == warns,
                  "key B %u %u\n%s", (unsigned)one, (unsigned)mode, lines());
        }
    }

    /* a trailer whose access bits can never change: that sector is named */
    static const uint8_t final_access[3] = {0xF7, 0x8F, 0x00};
    fresh();
    mplus_card(4);
    trailer(7, key_a, final_access, key_b);
    mplus_blank(4);
    load();
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    look();
    CHECK(strstr(lines(), "Sector 7 cannot be locked."), "page\n%s", lines());
    go(true);
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "!Sector 7 not locked.") &&
              strstr(lines(), "Copy complete, M+ lock not finished.") && cond(8, 0) == 2,
          "final\n%s", lines());
    check_quiet("final");

    /* the lock would show key B, and a block needs it: said before the start, where the data stays writable */
    static const uint8_t by_b[2][3] = {{0x5F, 0x05, 0xAA}, {0x7D, 0x25, 0xA8}}; /* block 1: 011, 101 */
    for (uint32_t one = 0; one < 2; one++) {
        for (uint32_t mode = MLOCK_NONE + 1; mode < MLOCKS; mode++) {
            fresh();
            mplus_card(4);
            trailer(7, ff6, by_b[one], ff6);
            mplus_blank(4);
            load();
            settings_set(SET_MLOCK, mode, fake_now);
            look();
            bool stays = mode == MLOCK_OWN;
            CHECK(!!strstr(lines(), "Sector 7 cannot be locked.") == stays &&
                      !!strstr(lines(), "key B readable in sector 7;") == !stays,
                  "by key B %u %u\n%s", (unsigned)one, (unsigned)mode, lines());
            go(true);
            if (stays)
                CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "!Sector 7 not locked.") &&
                          !memcmp(fake_card.data + 28 * 16, memory.data + 28 * 16, 64),
                      "by key B %u: result\n%s", (unsigned)one, lines());
            else
                CHECK(write_result() == WRITE_COMPLETE && cond(7, 0) == 2 && cond(7, 1) == 2 && cond(7, 3) == 1,
                      "by key B %u: locked\n%s", (unsigned)one, lines());
        }
    }

    /* data only: not locked */
    fresh();
    mplus_card(4);
    make_blank(B_MPLUS, 16);
    fake_card.block0 = FAKE_NEVER;
    load();
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    look();
    go(true);
    CHECK(write_result() == WRITE_DATA_ONLY && cond(1, 0) == 0, "data only\n%s", lines());

    /* taken away at every step of the lock; WRITE again completes it */
    mplus_copy(4, MLOCK_NONE);
    uint32_t looked = fake_exchanges;
    go(true);
    uint32_t copy = fake_exchanges - looked;
    mplus_copy(4, MLOCK_ALL);
    looked = fake_exchanges;
    go(true);
    uint32_t all = fake_exchanges - looked;
    CHECK(all > copy, "no exchanges for the lock");
    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = copy - 2; at < all; at += 3) {
            mplus_copy(4, MLOCK_ALL);
            fake_remove_after = (int)at;
            fake_remove_late = late;
            fake_return_ms = 0;
            go(true);
            CHECK(write_state() == WRITE_DONE, "lock away %u: state %d", (unsigned)at, write_state());
            check_quiet("lock away");
            CHECK(write_result() != WRITE_COMPLETE || cond(0, 0) == 2, "lock away %u: complete\n%s", (unsigned)at,
                  lines());
            fake_remove_after = -1;
            fake_card.present = true;
            look();
            go(true);
            expect(WRITE_COMPLETE, "lock once more");
            check_locked(MLOCK_ALL, false, "lock once more");
        }
    }
    settings_set(SET_MLOCK, MLOCK_NONE, fake_now);
}

/* the M+'s own dump as it came: factory keys, no data */
static card_t came;

static void save_dump(void)
{
    memory_card(3);
    memcpy(memory.data, fake_card.data, 64 * 16);
    memcpy(memory.id.uid, fake_card.uid, 4);
    came = memory;
}

/* a locked copy on the blank, the M+'s own dump in memory */
static void locked_then_dump(uint32_t mode)
{
    fresh();
    mplus_blank(4);
    save_dump();
    fresh();
    mplus_card(4);
    for (uint32_t i = 0; i < 16; i++) { /* keys that open again with no list in memory */
        if (i != 2 && i != 5)
            trailer(i, mfc_keys[2].key, open_access, mfc_keys[3].key);
    }
    mplus_blank(4);
    load();
    settings_set(SET_MLOCK, mode, fake_now);
    look();
    go(true);
    expect(WRITE_COMPLETE, "locked copy");
    memory = came;
    load();
    fake_block0_writes = 0; /* a new job: block 0 once more */
    settings_set(SET_MLOCK, MLOCK_NONE, fake_now);
}

static bool as_came(void)
{
    return !memcmp(fake_card.data, came.data, 64 * 16) && !memcmp(fake_card.uid, came.id.uid, 4);
}

static void test_unlock(void)
{
    for (uint32_t mode = MLOCK_OWN; mode < MLOCKS; mode++) {
        locked_then_dump(mode);
        CHECK(cond(0, 0) == 2 && cond(1, 0) == 2, "not locked");
        look();
        CHECK(write_allowed() && strstr(lines(), "Lock is undone first: sectors 0") && !strstr(lines(), "forbid") &&
                  !strstr(lines(), "keep its UID"),
              "page %u\n%s", (unsigned)mode, lines());
        go(true);
        expect(WRITE_COMPLETE, "undone");
        CHECK(as_came() && strstr(lines(), "64 of 64 blocks equal, same UID."), "undone %u\n%s", (unsigned)mode,
              lines());
    }

    /* a trailer the dump does not have: opened with the blank's own keys */
    locked_then_dump(MLOCK_ALL);
    set_known(7, false);
    load();
    fake_plan[0] |= 0x80; /* the trailer is written to open the sector */
    uint8_t keys[16];
    memcpy(keys, fake_trailer(1), 16);
    look();
    CHECK(write_allowed() && strstr(lines(), "Lock is undone first: "), "no trailer\n%s", lines());
    go(true);
    expect(WRITE_COMPLETE, "no trailer");
    CHECK(!memcmp(fake_card.data + 64, came.data + 64, 48) && cond(1, 0) == 0 && !memcmp(fake_trailer(1), keys, 6) &&
              !memcmp(fake_trailer(1) + 10, keys + 10, 6),
          "no trailer: sector 1");

    /* a CPU card's UID onto it: block 0 alone */
    locked_then_dump(MLOCK_ALL);
    other_card(4, 0x08, 0x20);
    other_load();
    fake_plan[0] |= 8;
    look();
    CHECK(write_allowed() && strstr(lines(), "Lock is undone first: sector 0."), "UID only\n%s", lines());
    other_go(true);
    expect(WRITE_COMPLETE, "UID only onto a lock");
    CHECK(cond(0, 0) == 0 && cond(1, 0) == 2, "UID only: sectors");

    /* a trailer that protects itself: refused, nothing written */
    static const uint8_t shut[3] = {0x07, 0x8F, 0x0F};
    locked_then_dump(MLOCK_ALL);
    fake_sector(1, NULL, shut, NULL);
    uint32_t writes = fake_writes;
    look();
    CHECK(!write_allowed() && strstr(lines(), "!Sector 1: the access bits forbid a block.") &&
              !strstr(lines(), "Lock is undone"),
          "shut\n%s", lines());
    CHECK(write_go(fake_now, NULL) && fake_writes == writes, "shut: written");

    /* taken away at every step; WRITE again completes it */
    locked_then_dump(MLOCK_ALL);
    look();
    uint32_t looked = fake_exchanges;
    go(true);
    uint32_t all = fake_exchanges - looked;
    for (uint32_t late = 0; late < 2; late++) {
        for (uint32_t at = 0; at < all; at += 1 + 4 * (at > 60 && at + 60 < all)) {
            locked_then_dump(MLOCK_ALL);
            look();
            fake_remove_after = (int)at;
            fake_remove_late = late;
            fake_return_ms = 0;
            go(true);
            CHECK(write_state() == WRITE_DONE, "undo away %u: state %d", (unsigned)at, write_state());
            check_quiet("undo away");
            CHECK(write_result() != WRITE_COMPLETE || as_came(), "undo away %u: complete\n%s", (unsigned)at, lines());
            fake_remove_after = -1;
            fake_card.present = true;
            fake_block0_writes = 0;
            look();
            go(true);
            CHECK(write_result() == WRITE_COMPLETE && as_came(), "undo once more %u %u\n%s", (unsigned)at,
                  (unsigned)late, lines());
        }
    }
}

static void test_after(void)
{
    test_seal();
    test_mlock();
    test_unlock();
}

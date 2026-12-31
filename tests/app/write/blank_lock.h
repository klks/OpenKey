/* SPDX-License-Identifier: MIT */
/* The M+ lock where the card's trailer is written with key B, part of write/write_test.c. */

#define LOCK_SECTORS 5u /* of a Mini: short jobs */

static const uint8_t by_b_3[3] = {0x78, 0x77, 0x88}; /* data 100, trailer 011 */
static const uint8_t by_b_5[3] = {0xF7, 0x87, 0x80}; /* data 000, trailer 101 */

static struct {
    uint32_t puts[16], trailers[16]; /* lock writes, all writes of a trailer */
    bool wrong;
} lk;

/* a lock write: only what the blank's own trailer says, with the lock in its access bits */
static void lock_watch(uint32_t block, const uint8_t *d)
{
    uint32_t s = block / 4;
    const uint8_t *now = fake_card.data + 16 * block;
    uint8_t c[4];

    if (block % 4 != 3)
        return;
    lk.trailers[s]++;
    if (!memcmp(d + 6, memory.data + 16 * block + 6, 3) || !memcmp(d + 6, open_access, 3))
        return;
    lk.puts[s]++;
    lk.wrong |= memcmp(d, now, 6) || d[9] != now[9] || memcmp(d + 10, now + 10, 6) || !mfc_access(d + 6, c) ||
                (c[3] & 3) != 1 || c[0] != 2 || memcmp(fake_card.uid, memory.data, 4);
}

static void watch(void)
{
    memset(&lk, 0, sizeof lk);
    fake_block_hook = lock_watch;
}

static void puts_fine(const char *what, uint32_t at)
{
    CHECK(!lk.wrong, "%s %u: a trailer that was not worked out from the blank's", what, (unsigned)at);
    for (uint32_t s = 0; s < 16; s++)
        CHECK(lk.puts[s] <= 2, "%s %u: %u writes of trailer %u", what, (unsigned)at, (unsigned)lk.puts[s], (unsigned)s);
}

static void lock_job(const uint8_t access[3], uint32_t mode)
{
    fresh();
    memory_card(MFC_MINI);
    for (uint32_t s = 0; s < LOCK_SECTORS; s++)
        trailer(s, key_a, access, key_b);
    make_blank(B_MPLUS, 16);
    load();
    settings_set(SET_MLOCK, mode, fake_now);
    look();
    watch();
}

/* the job up to so many exchanges from its start */
static void go_until(uint32_t exchanges)
{
    uint32_t from = fake_exchanges;
    const char *why = write_go(fake_now, NULL);
    char uid[9];

    if (why && write_confirming())
        why = write_go(fake_now, NULL);
    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
    card_hex(uid, memory.data, 4, 0);
    CHECK(write_state() == WRITE_ASKING && !write_answer(fake_now, uid), "no question\n%s", lines());
    while (write_state() == WRITE_WRITING && fake_exchanges - from < exchanges)
        step();
}

static bool sector_is_locked(uint32_t s, uint32_t trailer_cond)
{
    const uint8_t *t = fake_trailer(s);

    return cond(s, 0) == 2 && cond(s, 1) == 2 && cond(s, 2) == 2 && cond(s, 3) == (int)trailer_cond &&
           !memcmp(t, key_a, 6) && !memcmp(t + 10, key_b, 6);
}

static void all_locked(uint32_t trailer_cond, const char *what, uint32_t at)
{
    CHECK(write_state() == WRITE_DONE && write_result() == WRITE_COMPLETE &&
              strstr(lines(), "Sectors 0 to 4 read only too.") && strstr(lines(), "M+ lock: block 0 read only.") &&
              !strstr(lines(), "not locked"),
          "%s %u: state %d result %d\n%s", what, (unsigned)at, write_state(), write_result(), lines());
    for (uint32_t s = 0; s < LOCK_SECTORS; s++) {
        CHECK(sector_is_locked(s, trailer_cond), "%s %u: sector %u has %d %d %d %d", what, (unsigned)at, (unsigned)s,
              cond(s, 0), cond(s, 1), cond(s, 2), cond(s, 3));
        CHECK(!memcmp(fake_card.data + 64 * s, memory.data + 64 * s, 48), "%s %u: data %u", what, (unsigned)at, (unsigned)s);
    }
    check_quiet(what);
}

static void once_more(uint32_t trailer_cond, const char *what, uint32_t at)
{
    fake_remove_after = -1;
    fake_twin = NULL;
    fake_card.present = true;
    fake_block0_writes = 0;
    look();
    watch();
    go(true);
    all_locked(trailer_cond, what, at);
    puts_fine(what, at);
}

static void test_lock_by_b(void)
{
    static const struct {
        const uint8_t *access;
        uint32_t after; /* the trailer's condition with the lock */
    } v[] = {{by_b_3, 1}, {by_b_5, 5}};
    uint32_t copy[2], all[2];

    for (uint32_t i = 0; i < 2; i++) {
        lock_job(v[i].access, MLOCK_NONE);
        uint32_t from = fake_exchanges;
        go(true);
        expect(WRITE_COMPLETE, "by key B, no lock");
        copy[i] = fake_exchanges - from;
        for (uint32_t mode = MLOCK_OWN; mode < MLOCKS; mode++) {
            lock_job(v[i].access, mode);
            from = fake_exchanges;
            go(true);
            all[i] = fake_exchanges - from;
            all_locked(v[i].after, "by key B", mode);
            for (uint32_t s = 0; s < LOCK_SECTORS; s++)
                CHECK(lk.puts[s] == 1, "sector %u: %u lock writes", (unsigned)s, (unsigned)lk.puts[s]);
            puts_fine("by key B", mode);
            if (write_state() != WRITE_DONE)
                goto out; /* the rest would only wait as long, over and over */
            once_more(v[i].after, "by key B again", mode);
        }
    }

    /* the lock is in the card's trailers already: found so, not written again */
    static const uint8_t done[2][3] = {{0x8F, 0x07, 0x87}, {0x87, 0x87, 0x87}};
    for (uint32_t i = 0; i < 2; i++) {
        lock_job(done[i], MLOCK_ALL);
        go(true);
        all_locked(v[i].after, "locked before", i);
        for (uint32_t s = 0; s < LOCK_SECTORS; s++)
            CHECK(lk.trailers[s] == 1, "locked before %u: %u writes of trailer %u", (unsigned)i, (unsigned)lk.trailers[s],
                  (unsigned)s);
    }

    /* another key B on the blank by then: not written, said, the others locked */
    lock_job(by_b_3, MLOCK_ALL);
    go_until(copy[0]);
    fake_trailer(3)[10] ^= 1;
    settle();
    CHECK(write_state() == WRITE_DONE && write_result() == WRITE_UNFINISHED && strstr(lines(), "!Sector 3 not locked.") &&
              strstr(lines(), "Copy complete, M+ lock not finished.") && !lk.puts[3] && cond(3, 3) == 3,
          "wrong key B: %u writes\n%s", (unsigned)lk.puts[3], lines());
    CHECK(sector_is_locked(2, 1) && sector_is_locked(4, 1) && sector_is_locked(0, 1), "wrong key B: the others");
    puts_fine("wrong key B", 0);
    check_quiet("wrong key B");

    /* answered, but not kept: twice, no more */
    lock_job(by_b_3, MLOCK_ALL);
    go_until(copy[0]);
    fake_forgets = 11;
    settle();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "!Sector 2 not locked.") && lk.puts[2] == 2,
          "not kept: %u writes\n%s", (unsigned)lk.puts[2], lines());
    check_quiet("not kept");

    /* taken away at every exchange of the lock: for good, back again, a twin with another
     * byte 9 back, one with another UID back */
    for (uint32_t i = 0; i < 2; i++) {
        lock_job(v[i].access, MLOCK_NONE);
        go(true);
        fake_card_t twin = fake_card;
        for (uint32_t s = 0; s < LOCK_SECTORS; s++)
            fake_trailer(s)[9] = 0x69;
        for (uint32_t at = copy[i]; at < all[i]; at++) {
            for (uint32_t how = 0; how < 8; how++) {
                lock_job(v[i].access, MLOCK_ALL);
                for (uint32_t s = 0; s < LOCK_SECTORS; s++)
                    twin.data[64 * s + 48 + 9] = 0x5A;
                fake_remove_after = (int)at;
                fake_remove_late = how & 1;
                fake_return_ms = how / 2 ? 20 : 0;
                fake_twin = how / 2 == 2 ? &twin : NULL;
                fake_return_other = how / 2 == 3;
                go(true);
                uint32_t id = 10 * at + how;
                CHECK(write_state() == WRITE_DONE, "lock away %u: state %d", (unsigned)id, write_state());
                CHECK(write_result() == WRITE_COMPLETE || how / 2 == 0 || how / 2 == 3, "lock away %u: back\n%s", (unsigned)id, lines());
                CHECK(how / 2 != 2 || fake_swaps, "lock away %u: no twin", (unsigned)id);
                puts_fine("lock away", id);
                check_quiet("lock away");
                if (how / 2 < 2)
                    once_more(v[i].after, "lock once more", id);
            }
        }
    }

    /* stopped at every step of the lock, by BACK and from outside */
    for (uint32_t how = 0; how < 2; how++) {
        uint32_t stopped = 0;
        for (uint32_t at = 0;; at++) {
            lock_job(by_b_3, MLOCK_ALL);
            go_until(copy[0]);
            for (uint32_t i = 0; i < at && write_state() == WRITE_WRITING; i++)
                step();
            if (write_state() != WRITE_WRITING)
                break;
            if (how)
                write_abort();
            else
                write_stop();
            settle();
            uint32_t locked = 0;
            for (uint32_t s = 1; s < LOCK_SECTORS; s++) {
                CHECK(cond(s, 3) == 3 || sector_is_locked(s, 1), "stop %u: sector %u in between", (unsigned)at, (unsigned)s);
                locked += cond(s, 3) == 1;
            }
            if (!how && write_result() != WRITE_COMPLETE) {
                char want[40];
                snprintf(want, sizeof want, locked == 1 ? "Sector %u read" : "Sectors 1 to %u read", (unsigned)locked);
                CHECK(write_state() == WRITE_DONE && strstr(lines(), "Stopped. M+ lock not finished.") &&
                          !strstr(lines(), "not locked") && !!strstr(lines(), want) == !!locked,
                      "stop %u, %u locked: state %d\n%s", (unsigned)at, (unsigned)locked, write_state(), lines());
                stopped++;
            }
            puts_fine("stop", at);
            check_quiet("lock stopped");
            once_more(1, "after a stop", at);
        }
        CHECK(how || stopped > 20, "only %u stops", (unsigned)stopped);
    }

    /* a CPU card's UID onto a used M+: the trailer the blank has */
    fresh();
    other_card(4, 0x08, 0x20);
    make_blank(B_MPLUS, 16);
    fake_sector(0, mfc_keys[2].key, by_b_3, mfc_keys[3].key);
    other_load();
    fake_plan[0] |= 8;
    settings_set(SET_MLOCK, MLOCK_ALL, fake_now);
    look();
    other_go(true);
    expect(WRITE_COMPLETE, "UID only, by key B");
    CHECK(cond(0, 0) == 2 && cond(0, 3) == 1 && !memcmp(fake_trailer(0), mfc_keys[2].key, 6) &&
              !memcmp(fake_trailer(0) + 10, mfc_keys[3].key, 6),
          "UID only, by key B: trailer");
out:
    settings_set(SET_MLOCK, MLOCK_NONE, fake_now);
}

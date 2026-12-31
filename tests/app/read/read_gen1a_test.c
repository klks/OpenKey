/* SPDX-License-Identifier: MIT */
/* READ through the Gen1a backdoor (docs/READ.md): who is woken, what comes of it. */
#include "read_test.h"

#include "em4305.h"
#include "fm17580.h"
#include "id82.h"

/* of 32; a key B that is data counts */
static uint32_t keys_known(void)
{
    return mfc_keys_found(memcard()) + mfc_keys_readable(memcard());
}

/* a 1K with unknown keys in sectors 3 and 9 */
static void make(uint32_t sectors, uint32_t uid_len, bool gen1a)
{
    fresh();
    fake_classic(sectors, 0, uid_len);
    fake_card.gen1a = gen1a;
    for (uint32_t s = 3; s < sectors; s += 6) {
        if (s > 9)
            break;
        fake_sector(s, secret_a, hidden_b, secret_b);
        for (uint32_t i = 0; i < 48; i++)
            fake_card.data[s * 64 + i] = (uint8_t)(s + i);
    }
}

static void read_all(void)
{
    reading_read(fake_now, WHERE_ALL);
    CHECK(finish_within(100000), "the read does not end");
}

static void list_is(const char *want, const char *what)
{
    char list[MFC_LIST];

    mfc_gen1a_list(memcard(), list);
    CHECK(!strcmp(list, want), "%s: \"%s\"", what, list);
}

static void test_copy(void)
{
    make(16, 4, true);
    read_all();
    const card_t *c = memcard();

    ended_well("a Gen1a copy");
    nothing_invented("a Gen1a copy");
    CHECK(reading_state() == READ_DONE && mfc_sectors_read(c) == 16 && keys_known() == 32 &&
              mfc_keys_found(c) == 18, "%u sectors, %u keys", (unsigned)mfc_sectors_read(c), (unsigned)keys_known());
    CHECK(known_bytes() == 1024, "%u bytes", (unsigned)known_bytes());
    CHECK(!memcmp(c->key[9][0], secret_a, 6) && !memcmp(c->key[9][1], secret_b, 6), "keys of sector 9");
    list_is("3 9", "which sectors");
    CHECK(fake_wakes == 1 && fake_wakes43 == 1 && !fake_maker_logins && !fake_writes, "%u/%u wake-ups, %u of 64",
          (unsigned)fake_wakes, (unsigned)fake_wakes43, (unsigned)fake_maker_logins);

    make(16, 4, true); /* key B as data: not taken for a key */
    fake_sector(3, secret_a, (const uint8_t[3]){0xFF, 0x07, 0x80}, secret_b);
    read_all();
    CHECK(mfc_sectors_read(memcard()) == 16 && mfc_keys_readable(memcard()) == 15 &&
          mfc_keys_found(memcard()) == 17, "key B data: %u", (unsigned)mfc_keys_readable(memcard()));
}

static void test_not_woken(void)
{
    make(16, 4, true); /* every sector opens */
    for (uint32_t s = 3; s < 10; s += 6)
        fake_sector(s, mad, (const uint8_t[3]){0xFF, 0x07, 0x80}, common_b);
    read_all();
    CHECK(mfc_sectors_read(memcard()) == 16 && !fake_wakes, "all open: %u wake-ups", (unsigned)fake_wakes);
    list_is("", "all open");

    static const struct {
        uint32_t sectors, uid_len;
        const char *what;
    } others[] = {{40, 4, "4K"}, {16, 7, "7-byte UID"}, {18, 4, "18 sectors"}, {5, 4, "Mini"}};
    for (uint32_t i = 0; i < sizeof others / sizeof others[0]; i++) {
        make(others[i].sectors, others[i].uid_len, true);
        if (others[i].sectors == 5)
            fake_sector(3, secret_a, hidden_b, secret_b);
        read_all();
        ended_well(others[i].what);
        CHECK(!fake_wakes && !fake_wakes43 && mfc_sectors_read(memcard()) < others[i].sectors, "%s: %u wake-ups",
              others[i].what, (unsigned)fake_wakes);
    }

    make(16, 4, false); /* a Gen1b: 43 is not answered */
    fake_card.gen1b = true;
    read_all();
    ended_well("Gen1b");
    CHECK(fake_wakes == 1 && fake_wakes43 == 1 && mfc_sectors_read(memcard()) == 14, "Gen1b: %u",
          (unsigned)mfc_sectors_read(memcard()));
    list_is("", "Gen1b");
}

/* when the line with this text was sent, the last one */
static uint32_t sent_at(const char *what)
{
    const char *found = NULL;

    for (const char *p = fake_trace; (p = strstr(p, what)) != NULL; p++)
        found = p;
    CHECK(found, "no \"%s\" in the trace", what);
    if (!found)
        return 0;
    while (found > fake_trace && found[-1] != '\n')
        found--;
    return (uint32_t)strtoul(found, NULL, 10);
}

/* one 40, no answer, and on as before */
static void test_genuine(void)
{
    make(16, 4, false);
    fake_tracing = true;
    reading_read(fake_now, WHERE_ALL);
    uint32_t from = 0, to = 0;
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        if (!fake_wakes)
            fake_trace[0] = 0; /* it must not fill up before */
        step();
        if (fake_maker_logins && !to) {
            from = sent_at("tx 5000");
            to = sent_at("tx 64");
        }
    }
    fake_tracing = false;
    ended_well("genuine");
    nothing_invented("genuine");
    CHECK(fake_wakes == 1 && !fake_wakes43, "genuine: %u of 40, %u of 43", (unsigned)fake_wakes,
          (unsigned)fake_wakes43);
    CHECK(mfc_sectors_read(memcard()) == 14 && fake_maker_logins == MFC_MAKER_KEYS, "genuine: %u sectors",
          (unsigned)mfc_sectors_read(memcard()));
    list_is("", "genuine");
    printf("  read: %u ms more for a card that is no Gen1a\n", (unsigned)(to - from));
    CHECK(to > from && to - from < 40, "%u ms more", (unsigned)(to - from));
}

/* taken away at every exchange of the backdoor, back or not */
static void test_leaves(void)
{
    make(16, 4, true);
    reading_read(fake_now, WHERE_ALL);
    uint32_t first = 0;
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        step();
        if (fake_wakes && !first)
            first = fake_exchanges;
    }
    uint32_t last = fake_exchanges;
    CHECK(first && last > first + 64, "exchanges %u to %u", (unsigned)first, (unsigned)last);

    uint32_t part = 0;
    for (uint32_t n = first - 4; n < last; n++) {
        for (uint32_t back = 0; back < 3; back++) {
            make(16, 4, true);
            fake_remove_after = (int)n;
            fake_return_ms = back ? 600 : 0;
            fake_return_other = back == 2;
            read_all();
            ended_well("leaves");
            nothing_invented("leaves");
            const card_t *c = memcard();
            if (back == 1)
                CHECK(reading_state() == READ_DONE && mfc_sectors_read(c) == 16 && keys_known() == 32,
                      "back at %u: %u sectors, %u keys", (unsigned)n, (unsigned)mfc_sectors_read(c),
                      (unsigned)keys_known());
            else if (!back && mfc_sectors_read(c) > 14 && mfc_sectors_read(c) < 16)
                part++;
        }
    }
    CHECK(part, "never cut in the middle");
}

static void test_commands_gen1a(void)
{
    unit();
    fake_classic(16, 0, 4);
    fake_card.gen1a = true;
    fake_sector(3, secret_a, hidden_b, secret_b);
    fake_sector(9, secret_a, hidden_b, secret_b);
    say("read");
    app_ms(5000);
    SAYS("card", "sectors 16 of 16 read\r\nkeys 18 of 32 found\r\nkey B readable 14\r\n"
                 "Gen1a: read without keys, sectors 3 9\r\n");
}

static void test_refused_commands(void)
{
    uint8_t f[2] = {0x41, 0};

    CHECK(!iso_allowed(f, 1, 0, false) && !iso_allowed(f, 1, 7, false), "41");
    f[0] = 0xA0;
    CHECK(!iso_allowed(f, 2, 0, false), "A0");
}

/* 40 and 43 are not on the list now */
static bool wake_refused(void)
{
    static const uint8_t first = 0x40, second = 0x43;

    return !iso_in_backdoor() && !iso_allowed(&first, 1, 7, false) && !iso_allowed(&second, 1, 0, false);
}

/* DETECT and the steps of a plain READ; a 40 outside the backdoor step is a violation */
static void test_wake_outside(void)
{
    make(16, 4, true);
    CHECK(wake_refused(), "idle");
    reading_detect(fake_now, WHERE_ALL);
    while (reading_active()) {
        step();
        CHECK(wake_refused(), "DETECT");
    }
    CHECK(!fake_wakes && !fake_wakes43 && !fake_violations, "DETECT: %u wake-ups", (unsigned)fake_wakes);

    reading_read(fake_now, WHERE_ALL);
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        step();
        CHECK(wake_refused(), "READ");
    }
    CHECK(fake_wakes == 1 && fake_wakes43 == 1 && !fake_violations, "READ: %u violations", (unsigned)fake_violations);

    make(16, 4, true);
    fm_power(0, true);
    fake_now += 10;
    fm_config(0);
    fake_now += 10;
    static const uint8_t w40 = 0x40, w43 = 0x43; /* a wake-up past the list */
    fm_io_t io = {.tx = &w40, .tx_len = 1, .tx_bits = 7};
    fm_exchange(0, &io);
    CHECK(fake_violations == 1, "a stray 40: %u violations", (unsigned)fake_violations);
    io = (fm_io_t){.tx = &w43, .tx_len = 1};
    fm_exchange(0, &io);
    CHECK(fake_violations == 2, "a stray 43: %u violations", (unsigned)fake_violations);
    fake_violations = 0; /* meant */
    fm_power(0, false);
}

/* 40 answered, 43 not: the field off before anything else is sent */
static void test_gen1b_cycle(void)
{
    make(16, 4, false);
    fake_card.gen1b = true;
    fake_tracing = true;
    reading_read(fake_now, WHERE_ALL);
    bool off = false;
    char after[64] = "";
    for (uint32_t i = 0; i < 100000 && reading_active(); i++) {
        if (!fake_wakes)
            fake_trace[0] = 0;
        step();
        if (fake_wakes && !off && fake_all_off()) {
            off = true;
            const char *p = strstr(fake_trace, "tx 43"); /* the last frame before the field went */
            CHECK(p && !strstr(p + 1, "tx "), "frames after the wake-up:\n%s", fake_trace);
            snprintf(after, sizeof after, "%s", p ? p : "");
        }
    }
    fake_tracing = false;
    ended_well("Gen1b cycle");
    CHECK(off && *after && mfc_sectors_read(memcard()) == 14 && fake_maker_logins == MFC_MAKER_KEYS,
          "Gen1b: field %s, %u sectors", off ? "cycled" : "kept on", (unsigned)mfc_sectors_read(memcard()));
}

/* whatever else starts also shuts the 125 kHz writers' locks */
static void test_stop_locks(void)
{
    lf_frame_t f;
    em4305_cmd_t c = {.op = EM4305_WRITE, .word = 5, .lead = EM4305_LEAD_US};

    fresh();
    CHECK(em4305_lock_open(EM4305_CONFIG_EM4100, 1, 2), "no lock");
    c.data = 1;
    id82_lock_open(1, 2);
    CHECK(em4305_frame(&c, &f) && id82_frame(ID82_BLOCK_0, &f), "open");
    reading_stop();
    CHECK(!em4305_frame(&c, &f) && !id82_frame(ID82_BLOCK_0, &f), "left open");
}

void test_gen1a(void)
{
    test_gen1b_cycle();
    test_stop_locks();
    test_refused_commands();
    test_wake_outside();
    test_copy();
    test_not_woken();
    test_genuine();
    test_leaves();
    test_commands_gen1a();
}

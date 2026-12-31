/* SPDX-License-Identifier: MIT */
/* WRITE at 125 kHz: EM4100, HID, FDX-B and T5577 content. */
#include "settings.h"
#include "fake_text.h"
#include "write_test.h"

/* ---- EM4100 onto a T5577 ---- */

static const uint8_t em_new[5] = {0x12, 0x34, 0x56, 0x78, 0x90}, em_old[5] = {0x0F, 0x03, 0x68, 0x56, 0x8B};

static void em_memory(uint32_t periods)
{
    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_EM4100;
    memcpy(memory.em_id, em_new, 5);
    memory.khz = 125;
    memory.periods = (uint16_t)periods;
    memcard_set(&memory);
    fake_may_write = true;
}

static void t55_tag(void)
{
    fake_tag.present = true;
    fake_tag.at125 = fake_tag.at134 = true;
    fake_tag.t55 = true;
    fake_tag.periods = 32;
    fake_tag.late_us = 22;
    fake_tag.page0[0] = 0x000880E8u;
    fake_tag.page1[1] = 0xE0158A46u;
    fake_tag.page1[2] = 0x9C32D2A7u;
}

/* a T5577 that already sends a number */
static void written_tag(uint32_t password)
{
    uint64_t f = em4100_frame(em_old);

    t55_tag();
    fake_tag.periods = 64;
    fake_tag.page0[0] = 0x00148040u;
    fake_tag.page0[1] = (uint32_t)(f >> 32);
    fake_tag.page0[2] = (uint32_t)f;
    if (password) {
        fake_tag.page0[0] |= 0x10u;
        fake_tag.page0[7] = fake_tag.password = password;
    }
}

static bool holds(uint32_t config)
{
    uint64_t f = em4100_frame(em_new);

    return fake_tag.page0[0] == config && fake_tag.page0[1] == (uint32_t)(f >> 32) && fake_tag.page0[2] == (uint32_t)f;
}

static void lf_quiet(const char *what)
{
    CHECK(fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK(!plat_lf_write(1, 0x12345678u, NULL), "%s: the lock is open", what);
}

static void lf_go(void)
{
    const char *why = write_go(fake_now, "lf");

    CHECK(!why, "go: %s\n%s", why, lines());
    settle();
}

void test_em4100(void)
{
    static const uint32_t config[3] = {0x00148040u, 0x00088040u, 0x00048040u}, periods[3] = {64, 32, 16};

    for (uint32_t i = 0; i < 3; i++) {
        fresh();
        em_memory(periods[i]);
        t55_tag();
        look();
        CHECK(write_state() == WRITE_READY && write_allowed() && strstr(lines(), "T5577, back") &&
                  strstr(lines(), "New EM4100 1234567890") && !strstr(lines(), "Not recognised") && !fake_lf_writes,
              "%u: look\n%s", (unsigned)periods[i], lines());
        CHECK(!strcmp(TX(write_blank_uid()), "lf") && write_go(fake_now, "04A1B2C3"), "blank");
        lf_go();
        CHECK(write_state() == WRITE_DONE && write_result() == WRITE_COMPLETE && holds(config[i]) &&
                  fake_lf_writes == 3,
              "%u: %u writes\n%s", (unsigned)periods[i], (unsigned)fake_lf_writes, lines());
        lf_quiet("copy");
        /* again: already right, nothing is written */
        look();
        CHECK(!write_allowed() && strstr(lines(), "Nothing to write.") && write_go(fake_now, "lf") &&
                  fake_lf_writes == 3,
              "%u: again\n%s", (unsigned)periods[i], lines());
        lf_quiet("again");
    }

    for (uint32_t p = 0; p < 4; p++) { /* without, and with each known password */
        fresh();
        em_memory(64);
        written_tag(p ? t55_passwords[p - 1] : 0);
        look();
        CHECK(write_allowed() && strstr(lines(), "Now EM4100 0F0368568B") &&
                  !p == !strstr(lines(), "Not recognised as T5577. It may have a password."),
              "password %u: look\n%s", (unsigned)p, lines());
        lf_go();
        CHECK(write_result() == WRITE_COMPLETE && holds(0x00148040u), "password %u:\n%s", (unsigned)p, lines());
        CHECK(fake_lf_writes == 3u + 4u * p, "password %u: %u writes", (unsigned)p,
              (unsigned)fake_lf_writes);
        lf_quiet("password");
    }

    fresh(); /* another password: given up after all of them */
    em_memory(64);
    written_tag(0xCAFEF00Du);
    look();
    lf_go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "did not change") &&
              !memcmp(&fake_tag.page0[7], &fake_tag.password, 4) && fake_tag.page0[0] == 0x00148050u,
          "unknown password:\n%s", lines());
    lf_quiet("unknown password");

    fresh(); /* a tag that is no T5577 */
    em_memory(64);
    fake_tag.present = fake_tag.at125 = true;
    fake_tag.periods = 64;
    memcpy(fake_tag.id, em_old, 5);
    look();
    CHECK(write_allowed() && strstr(lines(), "Not recognised as T5577."), "EM4100 tag:\n%s", lines());
    lf_go();
    CHECK(write_result() == WRITE_UNFINISHED, "EM4100 tag:\n%s", lines());
    lf_quiet("EM4100 tag");

    fresh();
    em_memory(64);
    look();
    CHECK(write_state() == WRITE_DONE && strstr(lines(), "No blank found on the back.") && !fake_lf_commands,
          "nothing:\n%s", lines());
    lf_quiet("nothing");

    fresh(); /* another tag at go */
    em_memory(64);
    written_tag(0);
    look();
    fake_tag.page0[2] ^= 0x1000u;
    fake_tag.page0[1] = 0;
    lf_go();
    CHECK(strstr(lines(), "Not the blank looked at. Press WRITE again.") && !fake_lf_writes, "another:\n%s", lines());
    lf_quiet("another tag");

    /* stopped or taken away at any time, then WRITE again */
    for (uint32_t at = 0;; at += 7) {
        fresh();
        em_memory(64);
        written_tag(at % 2 ? t55_passwords[1] : 0);
        look();
        CHECK(!write_go(fake_now, NULL), "go");
        for (uint32_t n = 0; n < at && write_state() == WRITE_WRITING; n++)
            step();
        if (write_state() != WRITE_WRITING)
            break;
        if (at % 3 == 0) {
            write_abort();
            settle();
        } else if (at % 3 == 1) {
            write_stop();
            settle();
        } else {
            fake_tag.present = false;
            for (uint32_t n = 0; n < 1500; n++)
                step();
            fake_tag.present = true;
            settle();
            CHECK(write_result() == WRITE_COMPLETE || write_result() == WRITE_UNFINISHED || !fake_lf_writes,
                  "away %u", (unsigned)at);
        }
        lf_quiet("stopped");
        look();
        if (write_allowed())
            lf_go();
        CHECK(holds(0x00148040u), "%u: not completed\n%s", (unsigned)at, lines());
        lf_quiet("after");
    }
}

/* ---- HID and FDX-B, and over one another ---- */

enum { OLD_NOTHING, OLD_EM, OLD_HID, OLD_FDXB, OLDS };

#define NEW_HID_BITS  0x02006EC0C86ull
#define OLD_HID_BITS  0x12345678ABCull
#define NEW_FDXB_DATA 0x8000F9DCBE991A14ull
#define OLD_FDXB_DATA 0x0000000100000001ull

static void lf_memory(uint32_t kind)
{
    if (kind == OLD_EM) {
        em_memory(64);
        return;
    }
    memset(&memory, 0, sizeof memory);
    if (kind == OLD_HID) {
        memory.kind = CARD_HID;
        memory.hid = NEW_HID_BITS;
        memory.khz = 125;
    } else {
        memory.kind = CARD_FDXB;
        card_fdxb_take(&memory, NEW_FDXB_DATA, 0x00A5C3u);
        memory.khz = LF_FDXB_KHZ;
    }
    memcard_set(&memory);
    fake_may_write = true;
}

static void old_tag(uint32_t old, uint32_t password)
{
    if (old == OLD_NOTHING) {
        t55_tag();
        if (password) {
            fake_tag.page0[0] |= 0x10u;
            fake_tag.page0[7] = fake_tag.password = password;
        }
        return;
    }
    written_tag(password);
    if (old == OLD_EM)
        return;
    fake_tag.page0[0] = (old == OLD_HID ? T55_HID_CONFIG : T55_FDXB_CONFIG) | (password ? 0x10u : 0);
    if (old == OLD_HID)
        hid_frame(OLD_HID_BITS, fake_tag.page0 + 1);
    else
        fdxb_frame(OLD_FDXB_DATA, 0, fake_tag.page0 + 1);
}

static bool holds_new(uint32_t kind)
{
    uint32_t w[4];

    if (kind == OLD_EM)
        return holds(0x00148040u);
    if (kind == OLD_HID) {
        hid_frame(NEW_HID_BITS, w);
        return fake_tag.page0[0] == T55_HID_CONFIG && !memcmp(fake_tag.page0 + 1, w, 12);
    }
    fdxb_frame(NEW_FDXB_DATA, 0x00A5C3u, w);
    return fake_tag.page0[0] == T55_FDXB_CONFIG && !memcmp(fake_tag.page0 + 1, w, 16);
}

void test_lf_kinds(void)
{
    static const char *const newline[OLDS] = {"", "New EM4100 1234567890", "New HID 118,1603",
                                              "New FDX-B 999 123456789012"};
    static const char *const nowline[OLDS] = {"No number on it", "Now EM4100 0F0368568B", "Now HID 12345678ABC",
                                              "Now FDX-B 000 004"};
    static const uint32_t frames[OLDS] = {0, 3, 4, 5};

    for (uint32_t kind = OLD_EM; kind < OLDS; kind++) {
        for (uint32_t old = 0; old < OLDS; old++) {
            for (uint32_t p = 0; p < 2; p++) {
                fresh();
                lf_memory(kind);
                old_tag(old, p ? t55_passwords[1] : 0);
                look();
                if (old == kind && !p) { /* another number of the same kind, or the same */
                    CHECK(write_allowed() || strstr(lines(), "Nothing to write."), "%u on %u: %s", kind, old, lines());
                }
                if (!(old == OLD_EM && kind == OLD_EM) || p)
                    CHECK(write_allowed() && strstr(lines(), newline[kind]), "%u on %u/%u: look\n%s", kind, old, p,
                          lines());
                if (old != OLD_NOTHING)
                    CHECK(strstr(lines(), nowline[old]), "%u on %u/%u: now\n%s", kind, old, p, lines());
                /* one that is set to another coding cannot be asked */
                if (p && (old == OLD_HID || old == OLD_FDXB))
                    CHECK(strstr(lines(), "Cannot ask if it is a T5577."), "%u on %u: %s", kind, old, lines());
                lf_go();
                CHECK(write_result() == WRITE_COMPLETE && holds_new(kind), "%u on %u/%u:\n%s", kind, old, p, lines());
                uint32_t n = frames[kind];
                /* without, then 19920427, then 51243648 */
                CHECK(fake_lf_writes == (p ? 3 * n + 2 : n), "%u on %u/%u: %u writes", kind, old, p,
                      (unsigned)fake_lf_writes);
                if (!p) { /* no password, also where it cannot be asked */
                    CHECK(!strstr(lines(), "Opened with"), "%u on %u: said\n%s", kind, old, lines());
                    for (uint32_t k = 0; k < fake_t55_logged; k++)
                        CHECK(!fake_t55_log[k].password, "%u on %u: frame %u with password", kind, old,
                              (unsigned)k);
                }
                lf_quiet("kinds");
                look();
                CHECK(!write_allowed() && strstr(lines(), "Nothing to write."), "%u: again\n%s", kind, lines());
                lf_quiet("kinds again");
            }
        }

        fresh(); /* a tag that only sends, of each coding */
        lf_memory(kind);
        fake_tag.present = fake_tag.at125 = true;
        fake_tag.late_us = 8;
        fake_tag.other = 3;
        hid_frame(OLD_HID_BITS, fake_tag.page0 + 1);
        look();
        CHECK(write_allowed() && strstr(lines(), "Cannot ask if it is a T5577."), "%u on HID:\n%s", kind, lines());
        lf_go();
        CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "did not change"), "%u on HID:\n%s", kind,
              lines());
        lf_quiet("no T5577");
    }

    /* stopped or taken away at any time, then WRITE again */
    for (uint32_t kind = OLD_EM; kind < OLDS; kind++) {
        for (uint32_t old = OLD_EM; old < OLDS; old++) {
            for (uint32_t at = 0;; at += kind == old ? 29 : 11) {
                fresh();
                lf_memory(kind);
                old_tag(old, 0);
                if (kind == old && old == OLD_EM)
                    break;
                look();
                if (!write_allowed() || write_go(fake_now, "lf"))
                    break;
                for (uint32_t n = 0; n < at && write_state() == WRITE_WRITING; n++)
                    step();
                if (write_state() != WRITE_WRITING)
                    break;
                if (at % 3 == 0) {
                    write_abort();
                    settle();
                } else if (at % 3 == 1) {
                    write_stop();
                    settle();
                } else {
                    fake_tag.present = false;
                    for (uint32_t n = 0; n < 1500; n++)
                        step();
                    fake_tag.present = true;
                    settle();
                }
                lf_quiet("stopped");
                look();
                if (write_allowed())
                    lf_go();
                CHECK(holds_new(kind), "%u on %u, %u: not completed\n%s", kind, old, (unsigned)at, lines());
                lf_quiet("after");
                if (failures > 10)
                    return;
            }
        }
    }
}

/* a T5577 heard at 175 kHz too: opened by block 0 alone, without password first */
void test_far_password(void)
{
    static const uint32_t password[3] = {0, 0x19920427u, 0xCAFEF00Du};

    for (uint32_t i = 0; i < 3; i++) {
        fresh();
        em_memory(64);
        old_tag(OLD_FDXB, password[i]);
        fake_tag.at175 = true;
        fake_tag.last_block = 7;
        look();
        CHECK(write_allowed() && !fake_lf_writes, "far %u: look\n%s", (unsigned)i, lines());
        lf_go();
        if (i < 2) {
            CHECK(write_result() == WRITE_COMPLETE && holds(0x00148040u), "far %u:\n%s", (unsigned)i, lines());
            CHECK(!i == !strstr(lines(), "Opened with") && (!i || strstr(lines(), "Opened with password 19920427")),
                  "far %u: said\n%s", (unsigned)i, lines());
            CHECK(fake_lf_writes == 4u + i, "far %u: %u writes", (unsigned)i, (unsigned)fake_lf_writes);
        } else {
            CHECK(write_result() == WRITE_NONE && strstr(lines(), "its password is not known. Not written."),
                  "far unknown:\n%s", lines());
            CHECK(fake_lf_writes == T55_PASSWORDS + 1, "far unknown: %u writes", (unsigned)fake_lf_writes);
        }
        for (uint32_t k = 0; k <= i && k < fake_t55_logged; k++)
            CHECK(fake_t55_log[k].password == (k > 0) && !fake_t55_log[k].block, "far %u: frame %u", (unsigned)i,
                  (unsigned)k);
        lf_quiet("far password");
    }
}

/* ---- T5577 content ---- */

/* n blocks at this rate; block 0 as a copy has it */
static uint32_t content_config(uint32_t periods, bool mark, uint32_t n)
{
    uint32_t rate = periods == 64 ? 5 : periods == 50 ? 4 : periods == 40 ? 3 : periods == 32 ? 2 : 1;

    return rate << 18 | 8u << 12 | n << 5 | (mark ? 8u : 0);
}

static const uint32_t content_words[8] = {0, 0x0F1E2D3Cu, 0x4B5A6978u, 0xC0DE1234u, 0x8000F9DCu, 0x00000000u,
                                          0x55667788u, 0x19920426u};

static void content_memory(uint32_t block0)
{
    memset(&memory, 0, sizeof memory);
    memory.kind = CARD_T5577;
    memory.khz = 125;
    memory.periods = (uint16_t)t55_periods(block0);
    memory.t55[0] = 0xE0150A20u;
    memory.t55[T55_PAGE0] = block0;
    for (uint32_t i = 1; i < 8; i++)
        memory.t55[T55_PAGE0 + i] = i <= (block0 >> 5 & 7) ? content_words[i] : 0;
    memory.t55_known = 0x3FF | (block0 & 8 ? T55_TERMINATOR : 0);
    memcard_set(&memory);
    fake_may_write = true;
}

static bool holds_content(void)
{
    uint32_t n = memory.t55[T55_PAGE0] >> 5 & 7;

    return !memcmp(fake_tag.page0, memory.t55 + T55_PAGE0, (n + 1) * 4);
}

/* a target: 0 blank, 1 sends an EM4100, 2 HID, 3 FDX-B, 4 other content */
static void target(uint32_t old, uint32_t password)
{
    if (old < 4) {
        old_tag(old, password);
    } else {
        t55_tag();
        fake_tag.periods = 64;
        fake_tag.page0[0] = content_config(64, true, 7);
        for (uint32_t i = 1; i < 8; i++)
            fake_tag.page0[i] = 0x01010101u * i;
        if (password) {
            fake_tag.page0[0] |= 0x10u;
            fake_tag.page0[7] = fake_tag.password = password;
        }
    }
    fake_tag.last_block = 7;
}

void test_content(void)
{
    static const uint32_t periods[5] = {16, 32, 40, 50, 64};
    uint32_t round = 0;

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t mark = 0; mark < 2; mark++) {
            for (uint32_t n = 1; n <= 7; n++, round++) {
                uint32_t old = round % 5, p = round % 3 == 2 && old < 4, block0 = content_config(periods[i], mark, n);
                char what[64];
                snprintf(what, sizeof what, "%u/%u, %u blocks on %u/%u", (unsigned)periods[i], (unsigned)mark,
                         (unsigned)n, (unsigned)old, (unsigned)p);
                fresh();
                content_memory(block0);
                target(old, p ? t55_passwords[round % T55_PASSWORDS] : 0);
                uint32_t after[8];
                memcpy(after, fake_tag.page0, sizeof after);
                look();
                CHECK(write_allowed() && strstr(lines(), "New T5577 content") && !fake_lf_writes, "%s: look\n%s",
                      what, lines());
                lf_go();
                CHECK(write_result() == WRITE_COMPLETE && holds_content(), "%s:\n%s", what, lines());
                uint32_t rounds = p ? 1 + round % T55_PASSWORDS : 0;
                CHECK(fake_lf_writes == n + 1 + rounds * (n + 2), "%s: %u writes", what,
                      (unsigned)fake_lf_writes);
                for (uint32_t b = n + 1; b < 8; b++)
                    CHECK(fake_tag.page0[b] == after[b], "%s: block %u changed", what, (unsigned)b);
                lf_quiet(what);
                look();
                CHECK(!write_allowed() && strstr(lines(), "It already has this content. Nothing to write."),
                      "%s: again\n%s", what, lines());
                CHECK(write_go(fake_now, "lf"), "%s: go again", what);
                lf_quiet(what);
                if (failures > 10)
                    return;
            }
        }
    }

    /* stopped or taken away at any time, then WRITE again */
    for (uint32_t old = 0; old < 5; old++) {
        for (uint32_t p = 0; p < (old < 4 ? 2u : 1u); p++) {
            for (uint32_t at = 0;; at += 17) {
                fresh();
                content_memory(content_config(at % 2 ? 40 : 50, at % 4 < 2, 7));
                target(old, p ? t55_passwords[2] : 0);
                look();
                CHECK(!write_go(fake_now, "lf"), "go");
                for (uint32_t k = 0; k < at && write_state() == WRITE_WRITING; k++)
                    step();
                if (write_state() != WRITE_WRITING)
                    break;
                if (at % 3 == 0) {
                    write_abort();
                    settle();
                } else if (at % 3 == 1) {
                    write_stop();
                    settle();
                } else {
                    fake_tag.present = false;
                    for (uint32_t k = 0; k < 1500; k++)
                        step();
                    fake_tag.present = true;
                    settle();
                }
                lf_quiet("content stopped");
                look();
                if (write_allowed())
                    lf_go();
                CHECK(holds_content(), "%u/%u at %u: not completed\n%s", old, p, (unsigned)at, lines());
                lf_quiet("content after");
                if (failures > 10)
                    return;
            }
        }
    }

    /* what may not be copied */
    static const struct {
        uint32_t block0;
        const char *why;
    } bad[] = {{0x00088050u, "!Password mode: not copied."}, {0x60088040u, "!Unknown settings bits."},
               {0x00107040u, "!Coding or rate not copied."}, {0x00188040u, "!Coding or rate not copied."},
               {0x00088000u, "!It sends no data blocks."}};
    for (uint32_t i = 0; i < sizeof bad / sizeof bad[0] + 2; i++) {
        uint32_t k = sizeof bad / sizeof bad[0];
        fresh();
        content_memory(i < k ? bad[i].block0 : content_config(32, false, 3));
        if (i >= k) { /* block 2, then block 0 unknown */
            memory.t55_known &= (uint16_t)~(1u << (T55_PAGE0 + (i == k ? 2 : 0)));
            memcard_set(&memory);
        }
        target(0, 0);
        look();
        CHECK(write_state() == WRITE_READY && !write_allowed() &&
                  strstr(lines(), i < k ? bad[i].why : i == k ? "!Block 2 is unknown." : "!Block 0 is unknown."),
              "forbidden %u:\n%s", (unsigned)i, lines());
        CHECK(write_go(fake_now, "lf") && !fake_lf_writes, "forbidden %u: go", (unsigned)i);
        lf_quiet("forbidden");
    }

    fresh(); /* a password and no number: only its rhythm is heard */
    content_memory(content_config(32, false, 1));
    target(4, t55_passwords[0]);
    look();
    CHECK(write_allowed() && strstr(lines(), "Not recognised as T5577.") && !fake_lf_writes, "password content:\n%s",
          lines());
    lf_go();
    CHECK(write_result() == WRITE_COMPLETE && holds_content() &&
              strstr(lines(), "Opened with password 19920427"),
          "password content:\n%s", lines());
    lf_quiet("password content");

    fresh(); /* data behind the last block is named */
    content_memory(content_config(32, true, 2));
    memory.t55[T55_PAGE0 + 5] = 1;
    memcard_set(&memory);
    target(0, 0);
    look();
    CHECK(write_allowed() && strstr(lines(), "Blocks after 2 are not copied."), "after:\n%s", lines());

    fresh(); /* a tag that is no T5577 */
    content_memory(content_config(32, false, 2));
    fake_tag.present = fake_tag.at125 = true;
    fake_tag.periods = 64;
    memcpy(fake_tag.id, em_old, 5);
    look();
    CHECK(write_allowed() && strstr(lines(), "Not recognised as T5577."), "EM4100 tag:\n%s", lines());
    lf_go();
    CHECK(write_result() == WRITE_UNFINISHED && strstr(lines(), "not the same"), "EM4100 tag:\n%s", lines());
    lf_quiet("content on EM4100");

    fresh(); /* another password */
    content_memory(content_config(32, false, 2));
    target(1, 0xCAFEF00Du);
    look();
    lf_go();
    CHECK(write_result() == WRITE_UNFINISHED && fake_tag.page0[7] == 0xCAFEF00Du, "unknown password:\n%s", lines());
    lf_quiet("content, unknown password");

    fresh();
    content_memory(content_config(32, false, 2));
    look();
    CHECK(write_state() == WRITE_DONE && strstr(lines(), "No blank found on the back."), "nothing:\n%s", lines());
    lf_quiet("content, nothing");
}

/* ---- the setting "T5577 lock" ---- */

#define OWN 0xC0FFEE42u

enum { TAG_OPEN, TAG_MAKER, TAG_OWN, TAG_UNKNOWN, TAGS };
static const uint32_t tag_password[TAGS] = {0, 0x19920427u, OWN, 0xCAFEF00Du};

static void setting(uint32_t mode)
{
    if (mode == PASSWORD_OWN)
        settings_set_own(OWN, fake_now);
    else
        CHECK(settings_set(SET_PASSWORD, mode, fake_now), "set %u", (unsigned)mode);
}

/* every frame: none that could lock, unless this password was asked for */
static void frames_are_safe(uint32_t lock, const char *what)
{
    for (uint32_t i = 0; i < fake_t55_logged; i++) {
        const fake_t55_frame_t *f = &fake_t55_log[i];
        CHECK(!f->password || (!f->block && !(f->data & 0x10u)), "%s: frame %u with password", what, (unsigned)i);
        CHECK(f->block || !(f->data & 0x10u) || lock, "%s: frame %u sets the password bit", what, (unsigned)i);
        CHECK(f->block != 7 || (lock && f->data == lock), "%s: frame %u writes block 7", what, (unsigned)i);
    }
}

void test_password(void)
{
    static const char *const names[PASSWORDS] = {"off", "19920427", "own"};
    static const uint32_t lock_of[PASSWORDS] = {0, 0x19920427u, OWN};

    for (uint32_t mode = 0; mode < PASSWORDS; mode++) {
        for (uint32_t tag = 0; tag < TAGS; tag++) {
            char what[40], said[64];
            snprintf(what, sizeof what, "setting %s, tag %u", names[mode], (unsigned)tag);
            fresh();
            setting(mode);
            em_memory(64);
            written_tag(tag_password[tag]);
            fake_tag.last_block = 7;
            look();
            CHECK(write_allowed() && !tag == !strstr(lines(), "It may have a password."), "%s: look\n%s", what,
                  lines());
            CHECK(!lock_of[mode] == !strstr(lines(), "To be locked:"), "%s: before\n%s", what, lines());
            lf_go();
            /* the own password is only known with the setting "own" */
            bool opens = tag != TAG_UNKNOWN && (tag != TAG_OWN || mode == PASSWORD_OWN);
            if (!opens) {
                CHECK(write_result() == WRITE_UNFINISHED && !strstr(lines(), "Opened with") &&
                          !strstr(lines(), "Locked with") && fake_tag.page0[7] == tag_password[tag] &&
                          fake_tag.page0[0] == 0x00148050u,
                      "%s:\n%s", what, lines());
                frames_are_safe(0, what);
                lf_quiet(what);
                continue;
            }
            CHECK(write_result() == WRITE_COMPLETE, "%s:\n%s", what, lines());
            snprintf(said, sizeof said, "Opened with password %08lX", (unsigned long)tag_password[tag]);
            CHECK(tag ? !!strstr(lines(), said) : !strstr(lines(), "Opened with"), "%s: said\n%s", what, lines());
            snprintf(said, sizeof said, "Locked with password %08lX", (unsigned long)lock_of[mode]);
            if (lock_of[mode])
                CHECK(strstr(lines(), said) && holds(0x00148050u) && fake_tag.page0[7] == lock_of[mode] &&
                          fake_t55_log[fake_t55_logged - 1].data == 0x00148050u,
                      "%s: locked\n%s", what, lines());
            else
                CHECK(!strstr(lines(), "Locked") && holds(0x00148040u), "%s: not locked\n%s", what, lines());
            frames_are_safe(lock_of[mode], what);
            lf_quiet(what);
        }
    }

    /* every kind, locked; then written again */
    for (uint32_t kind = OLD_EM; kind < OLDS; kind++) {
        fresh();
        setting(PASSWORD_OWN);
        lf_memory(kind);
        old_tag(OLD_NOTHING, 0);
        fake_tag.last_block = 7;
        look();
        lf_go();
        CHECK(write_result() == WRITE_COMPLETE && strstr(lines(), "Locked with password C0FFEE42") &&
                  (fake_tag.page0[0] & 0x10u) && fake_tag.page0[7] == OWN,
              "kind %u:\n%s", (unsigned)kind, lines());
        frames_are_safe(OWN, "kinds");
        lf_quiet("kind locked");
        setting(PASSWORD_OFF);
        settings_set(SET_PASSWORD, PASSWORD_OWN, fake_now); /* still stored */
        lf_memory(kind == OLD_EM ? OLD_HID : OLD_EM);
        look();
        lf_go();
        CHECK(write_result() == WRITE_COMPLETE && strstr(lines(), "Opened with password C0FFEE42"),
              "kind %u again:\n%s", (unsigned)kind, lines());
        lf_quiet("kind again");
    }

    /* right already and not locked: written again, to lock it */
    fresh();
    setting(PASSWORD_OFF);
    em_memory(64);
    written_tag(0);
    fake_tag.last_block = 7;
    look();
    lf_go();
    setting(PASSWORD_MAKER);
    look();
    CHECK(write_allowed(), "right, unlocked:\n%s", lines());
    lf_go();
    CHECK(write_result() == WRITE_COMPLETE && holds(0x00148050u), "right, unlocked:\n%s", lines());
    look();
    CHECK(!write_allowed() && strstr(lines(), "Nothing to write."), "right, locked:\n%s", lines());

    /* content: 7 blocks leave no room, 6 do */
    for (uint32_t n = 6; n <= 7; n++) {
        fresh();
        setting(PASSWORD_MAKER);
        content_memory(content_config(32, true, n));
        target(0, 0);
        look();
        lf_go();
        CHECK(write_result() == WRITE_COMPLETE &&
                  !!strstr(lines(), "Locked with password 19920427") == (n == 6) &&
                  !!strstr(lines(), "Not locked: block 7 holds data.") == (n == 7) &&
                  !!(fake_tag.page0[0] & 0x10u) == (n == 6),
              "%u blocks:\n%s", (unsigned)n, lines());
        if (n == 6) /* with 7 block 7 is data */
            frames_are_safe(0x19920427u, "blocks");
        lf_quiet("blocks");
    }

    /* stopped or taken away at any time: never locked with another block 7; WRITE again completes */
    for (uint32_t kind = OLD_EM; kind <= OLD_HID; kind++) {
        for (uint32_t at = 0;; at += 13) {
            fresh();
            setting(PASSWORD_OWN);
            lf_memory(kind);
            old_tag(OLD_NOTHING, 0);
            fake_tag.last_block = 7;
            look();
            CHECK(!write_go(fake_now, "lf"), "go");
            for (uint32_t n = 0; n < at && write_state() == WRITE_WRITING; n++)
                step();
            if (write_state() != WRITE_WRITING)
                break;
            if (at % 3 == 0) {
                write_abort();
                settle();
            } else if (at % 3 == 1) {
                write_stop();
                settle();
            } else {
                fake_tag.present = false;
                for (uint32_t n = 0; n < 1500; n++)
                    step();
                fake_tag.present = true;
                settle();
            }
            if (strstr(lines(), "Written"))
                CHECK(holds_new(kind) || (fake_tag.page0[0] & 0x10u), "%u at %u: \"Written\" but\n%s", (unsigned)kind,
                      (unsigned)at, lines());
            CHECK(!(fake_tag.page0[0] & 0x10u) || fake_tag.page0[7] == OWN, "%u at %u: locked with %08lX",
                  (unsigned)kind, (unsigned)at, (unsigned long)fake_tag.page0[7]);
            frames_are_safe(OWN, "broken off");
            lf_quiet("lock stopped");
            look();
            if (write_allowed())
                lf_go();
            fake_tag.page0[0] &= ~0x10u;
            CHECK(holds_new(kind), "%u at %u: not completed\n%s", (unsigned)kind, (unsigned)at, lines());
            lf_quiet("lock after");
            if (failures > 10)
                return;
        }
    }
    settings_set(SET_PASSWORD, PASSWORD_OFF, fake_now);
}

/* SPDX-License-Identifier: MIT */
/* WRITE beside write_lf.c: the frames of an ID8265/ID8210 against docs/spec/id8265_id8210.md, then
 * both writes on the models of fake_rf.c. */
#include "lfx_test.h"

int lfx_suite(void);

long checks, failures;

/* ---- frames ---- */

/* the bits of a frame behind the two start symbols, filled up with zeros */
static uint32_t bytes_of(const lf_frame_t *f, uint8_t *to)
{
    static const lf_timing_t t = {ID82_BREAK_US, ID82_BREAK_US, ID82_ZERO_US, ID82_ONE_US};
    uint32_t n = f->n - 2u;

    memset(to, 0, 14);
    CHECK(lf_segment_us(f, &t, 1) == ID82_ZERO_US && lf_segment_us(f, &t, 3) == ID82_VIOLATION_US, "start");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t us = lf_segment_us(f, &t, 2 * i + 5);
        CHECK(us == ID82_ZERO_US || us == ID82_ONE_US, "symbol %u", us);
        to[i / 8] |= (uint8_t)((us == ID82_ONE_US) << (7 - i % 8));
    }
    for (uint32_t i = 0; i < lf_segments(f); i += 2)
        CHECK(lf_segment_us(f, &t, i) == ID82_BREAK_US, "break %u", i);
    return n;
}

static void frame_is(id82_op_t op, uint32_t bits, const char *hex, const char *what)
{
    lf_frame_t f;
    uint8_t b[14];
    char text[29] = "";

    CHECK(id82_frame(op, &f), "%s: no frame", what);
    uint32_t n = bytes_of(&f, b);
    for (uint32_t i = 0; i < (n + 7) / 8; i++)
        snprintf(text + 2 * i, 3, "%02X", b[i]);
    CHECK(n == bits && !strcmp(text, hex), "%s: %u bits %s", what, n, text);
}

static void test_frames(void)
{
    static const uint8_t check[] = "123456789";
    static const uint8_t made_up[14] = {0x28, 0xA0, 0, 0, 0, 0, 0, 2, 0x24, 0x46, 0x68, 0x80};
    static const uint8_t set_password[9] = {0x21, 0x4F, 0xE2, 0x24, 0x46, 0x68, 0x80};
    lf_frame_t f;

    CHECK(id82_crc(check, 72) == 0x31C3, "check value");
    CHECK(id82_crc(made_up, 91) == 0x139D, "%04X", id82_crc(made_up, 91));
    CHECK(id82_crc(set_password, 51) == 0x9B2F, "%04X", id82_crc(set_password, 51));

    id82_lock_close();
    for (uint32_t op = 0; op <= 20; op++)
        CHECK(!id82_frame((id82_op_t)op, &f), "closed: %u", op);
    id82_lock_open(0xFF83C033u, 0x22A646E4u);
    frame_is(ID82_LOGIN_0, 107, "28A000000000000000000019D5C0", "login zero");
    frame_is(ID82_SETTING, 67, "215FE0B000001C7A60", "setting");
    frame_is(ID82_BLOCK_0, 67, "21401FF0780660F5C0", "block 0");
    frame_is(ID82_BLOCK_1, 67, "21500454C8DC9A6D20", "block 1");
    id82_lock_open(0xFF8CA64Au, 0x98F8C802u);
    frame_is(ID82_BLOCK_0, 67, "21401FF194C94CB5A0", "block 0, second");
    frame_is(ID82_BLOCK_1, 67, "2150131F1900555460", "block 1, second");
    for (uint32_t op = ID82_SETTING + 1; op < 300; op++)
        CHECK(!id82_frame((id82_op_t)op, &f), "no such frame %u", op);

    /* no frame is one for the password block FE, whatever the content */
    for (uint32_t op = 0; op <= ID82_SETTING; op++) {
        uint8_t b[14];
        CHECK(id82_frame((id82_op_t)op, &f), "%u", op);
        uint32_t n = bytes_of(&f, b);
        if (n == 67) {
            uint32_t block = (uint32_t)(b[1] << 3 | b[2] >> 5) & 0xFF;
            CHECK(block == 0 || block == 0x80 || block == 0xFF, "block %02X", block);
        }
    }
    id82_lock_close();
}

/* ---- the unit ---- */

const char *say(const char *line)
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

void wait(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++)
        app_step(++fake_now, true);
}

void unit(void)
{
    static uint8_t made[0x240000];
    static bool have;

    fake_arm(-1, 0);
    memset(spi, 0xFF, sizeof spi);
    memset(iflash, 0xFF, sizeof iflash);
    fake_plat_reset();
    fake_rf_reset();
    fake_test_hw_reset();
    fake_freq_reset();
    fake_now = 1000;
    input_init(0);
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

const uint8_t em_old[5] = {0x12, 0x34, 0x56, 0x78, 0x90}, em_new[5] = {0x0F, 0x03, 0x68, 0x56, 0x8B};

void card(uint32_t khz)
{
    OK("edit new em4100 ok");
    OK("edit id 0F0368568B");
    (void)khz;
    memcard_writable()->khz = (uint16_t)khz;
}

/* a T5577 for one carrier, with a number */
void far_tag(uint32_t khz, uint32_t password)
{
    uint64_t f = em4100_frame(em_old);

    fake_tag = (fake_tag_t){.present = true, .periods = 64, .t55 = true, .late_us = 8, .writes_at = khz,
                            .page0 = {0x00148040u, (uint32_t)(f >> 32), (uint32_t)f}, .page1 = {0, 0xE0158A46u}};
    fake_tag.at125 = fake_tag.at175 = khz < 500;
    fake_tag.at250 = khz >= 250 && khz < 500;
    fake_tag.at300 = khz >= 300 && khz < 500;
    fake_tag.at375 = khz == 375;
    fake_tag.at500 = khz == 500;
    if (password) {
        fake_tag.page0[0] |= 0x10u;
        fake_tag.page0[7] = fake_tag.password = password;
        fake_tag.last_block = 7;
    }
    fake_may_write = true;
}

static bool holds_new(void)
{
    uint64_t f = em4100_frame(em_new);

    return (fake_tag.page0[0] & ~0x10u) == 0x00148040u && fake_tag.page0[1] == (uint32_t)(f >> 32) &&
           fake_tag.page0[2] == (uint32_t)f;
}

static void quiet(const char *what)
{
    static const uint32_t w[2] = {0, 0};
    lf_frame_t f;

    (void)w;
    CHECK(fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    CHECK(!plat_lf_write(1, 0x12345678u, NULL) && !id82_frame(ID82_LOGIN_0, &f), "%s: a lock is open", what);
}

/* block 0 writes only: one without password, then n with one */
static bool only_tries(uint32_t n)
{
    if (fake_lf_writes != n + 1)
        return false;
    for (uint32_t i = 0; i < fake_t55_logged; i++) {
        if (fake_t55_log[i].password != (i > 0) || fake_t55_log[i].block)
            return false;
    }
    return true;
}

/* a tag found at 175 to 500 kHz is named, never written: the user's such tags are K8678 */
static void test_far(void)
{
    static const uint32_t khz[5] = {175, 250, 300, 375, 500};

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t made = 0; made < 2; made++) { /* the card made for that carrier, or for 125 */
            if (!made && khz[i] != 500)
                continue; /* the model's other tags are heard at 125 kHz too */
            unit();
            card(made ? khz[i] : 125);
            far_tag(khz[i], 0);
            fake_tag.at125 = false; /* heard at 125 too: test_locked_far() */
            OK("write look");
            wait(12000);
            uint32_t found = khz[i];
            char at[64];
            snprintf(at, sizeof at, "Tag at %u kHz, back", found);
            HAS("write", at);
            HAS("write", "Now EM4100 1234567890");
            snprintf(at, sizeof at, "No K8678 at 175, 250, 300, 375 or 500 kHz. Not written.");
            HAS("write", at);
            HAS("write", "start not possible");
            HAS("write as id82", "error no such choice");
            uint32_t asked = fake_hts_frames, sessions = fake_hts_sessions;
            HAS("write go lf", "error");
            wait(10000);
            CHECK(!fake_lf_writes && !fake_id82_frames && fake_hts_frames == asked && fake_hts_sessions == sessions,
                  "%u: %u writes, %u id82", found, fake_lf_writes, fake_id82_frames);
            quiet("far");
        }
    }

    /* the drivers: nothing write-like goes out above 134.2 kHz, locks open or not */
    static const uint32_t w[2] = {0xFF800000u, 0x0051F596u};
    for (uint32_t i = 0; i < 5; i++) {
        unit();
        CHECK(t55_lock_open(0x00148040u, w, 2), "lock");
        id82_lock_open(w[0], w[1]);
        plat_lf_on(khz[i]);
        CHECK(!plat_lf_write(1, w[0], NULL) && !plat_lf_id82(ID82_LOGIN_0), "%u: a frame went out", khz[i]);
        plat_lf_off();
        t55_lock_close();
        id82_lock_close();
        CHECK(!fake_lf_writes && !fake_id82_frames, "%u", khz[i]);
        fake_violations = 0; /* the model says so too */
    }

    /* an ordinary T5577 is written at 125 kHz whatever the card is made for */
    unit();
    card(250);
    far_tag(0, 0);
    fake_tag.at125 = fake_tag.at175 = fake_tag.at250 = true;
    fake_tag.writes_at = 0;
    OK("write look");
    wait(4000);
    HAS("write", "T5577, back");
    OK("write go lf");
    wait(8000);
    HAS("write", "result complete");
    CHECK(holds_new(), "125");
    quiet("ordinary");

    /* nothing anywhere */
    unit();
    card(125);
    OK("write look");
    wait(5000);
    HAS("write", "No blank found on the back.");
    CHECK(!fake_lf_writes && !fake_id82_frames, "writes");
    quiet("nothing");

    /* stopped or another job while looking */
    for (uint32_t after = 1; after < 3000; after += 97) {
        for (uint32_t how = 0; how < 2; how++) {
            unit();
            card(375);
            far_tag(375, 0);
            OK("write look");
            wait(after);
            if (how == 0)
                OK("write stop");
            else
                write_abort();
            wait(10000);
            CHECK(fake_all_off() && !fake_violations && !fake_lf_writes, "after %u, %u", after, how);
        }
    }
}

static void id82_tag(uint32_t password)
{
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22, .id82 = true,
                            .id82_password = password};
    memcpy(fake_tag.id, em_old, 5);
    uint64_t f = em4100_frame(em_old);
    fake_tag.id82_word[0] = (uint32_t)(f >> 32);
    fake_tag.id82_word[1] = (uint32_t)f;
    fake_may_write = true;
}

static void test_id82(void)
{
    static const uint32_t passwords[3] = {0, 0x9AC4999Cu, 0x11223344u};

    for (uint32_t p = 0; p < 3; p++) {
        unit();
        card(125);
        id82_tag(passwords[p]);
        OK("write look");
        wait(3000);
        HAS("write", "ID8265/ID8210: RIGHT.");
        HAS("write", "Not recognised as T5577.");
        CHECK(!fake_id82_frames && !fake_lf_writes, "looking wrote");
        OK("write as id82");
        HAS("write", "Not checked before writing.");
        HAS("write", "Overwrites a real Hitag mu.");
        HAS("write", "start possible");
        CHECK(!fake_id82_frames, "choosing wrote");
        OK("write go lf");
        wait(20000);
        if (p < 2) {
            HAS("write", "result complete");
            CHECK(!memcmp(fake_tag.id, em_new, 5) && fake_tag.id82_config == ID82_CONFIG &&
                      fake_id82_frames == 4u * (p + 1),
                  "password %u: %u frames", p, fake_id82_frames);
        } else {
            HAS("write", "Not finished: the number did not change.");
            CHECK(!memcmp(fake_tag.id, em_old, 5) && fake_id82_frames == 16, "locked: %u frames", fake_id82_frames);
        }
        CHECK(fake_tag.id82_password == passwords[p] && !fake_lf_writes, "password, or a T5577 write");
        quiet("id82");
    }

    /* without the choice: T5577 frames only, then the hint */
    unit();
    card(125);
    id82_tag(0);
    OK("write look");
    wait(3000);
    OK("write go lf");
    wait(20000);
    HAS("write", "ID8265/ID8210: WRITE again, then RIGHT.");
    CHECK(!fake_id82_frames, "frames without the choice");

    /* stopped on purpose: no hint, also on such a blank */
    unit();
    card(125);
    id82_tag(0);
    OK("write look");
    wait(3000);
    OK("write go lf");
    for (uint32_t i = 0; i < 6000 && !fake_lf_writes; i++)
        wait(1);
    OK("write stop");
    wait(5000);
    HAS("write", "Stopped. Not finished.");
    HAS("write", "WRITE again to finish.");
    CHECK(!strstr(out, "ID8265"), "%s", out);

    /* a T5577, stopped or taken away: no hint */
    for (uint32_t how = 0; how < 2; how++) {
        unit();
        card(125);
        far_tag(0, 0);
        fake_tag.at125 = true;
        fake_tag.writes_at = 0;
        OK("write look");
        wait(3000);
        HAS("write", "T5577, back");
        OK("write go lf");
        for (uint32_t i = 0; i < 6000 && !fake_lf_writes; i++)
            wait(1);
        if (how == 0)
            OK("write stop");
        else
            fake_tag.present = false;
        wait(20000);
        HAS("write", how == 0 ? "WRITE again to finish." : "Not finished: the blank was taken away.");
        CHECK(!strstr(out, "ID8265"), "%u: %s", how, out);
        CHECK(how == 0 || !strstr(out, "to finish"), "%s", out);
    }

    /* a T5577 that answers is never offered it; one swapped in before GO is asked first */
    unit();
    card(125);
    far_tag(0, 0);
    fake_tag.at125 = true;
    fake_tag.writes_at = 0;
    OK("write look");
    wait(3000);
    CHECK(!strstr(say("write"), "ID8265"), "%s", out);
    HAS("write as id82", "error no such choice");
    unit();
    card(125);
    id82_tag(0);
    OK("write look");
    wait(3000);
    OK("write as id82");
    far_tag(0, 0);
    fake_tag.at125 = true;
    fake_tag.writes_at = 0;
    OK("write go lf");
    wait(5000);
    HAS("write", "Not the blank looked at. Press WRITE again.");
    CHECK(!fake_id82_frames && !fake_lf_writes, "frames to a T5577");
    quiet("swapped");

    /* back to T5577 by LEFT */
    unit();
    card(125);
    id82_tag(0);
    OK("write look");
    wait(3000);
    OK("write as id82");
    OK("write as t55");
    OK("write go lf");
    wait(20000);
    CHECK(!fake_id82_frames && fake_lf_writes, "t55 after all");

    /* taken away or stopped at every step */
    uint32_t hints = 0;
    for (uint32_t after = 1; after < 1500; after += 17) {
        for (uint32_t how = 0; how < 3; how++) {
            unit();
            card(125);
            id82_tag(0x9AC4999Cu);
            OK("write look");
            wait(3000);
            OK("write as id82");
            OK("write go lf");
            wait(after);
            bool done = !memcmp(fake_tag.id, em_new, 5) && !fake_tag.other;
            if (how == 0) {
                fake_tag.present = false;
            } else if (how == 1) {
                OK("write stop");
            } else {
                fake_tag.present = false;
                wait(700);
                fake_tag.present = true;
            }
            wait(20000);
            if (how == 0 && !done)
                CHECK(!strstr(say("write"), "result complete"), "gone after %u: %s", after, out);
            if (how == 2)
                HAS("write", "result ");
            if (how == 1)
                CHECK(!!strstr(say("write"), "Stopped. Not finished.") == !!strstr(out, "WRITE again to finish."),
                      "stopped after %u: %s", after, out);
            else
                CHECK(!strstr(say("write"), "to finish"), "after %u: %s", after, out);
            hints += how == 1 && strstr(out, "WRITE again to finish.");
            if (how == 1 && !done) /* stopped between rounds: never one block of two */
                CHECK(!fake_tag.other, "after %u: half written", after);
            CHECK(fake_all_off() && !fake_violations, "after %u, %u", after, how);
        }
    }

    CHECK(hints, "never stopped");

    /* a number that is neither ends it */
    unit();
    card(125);
    id82_tag(0x11223344u);
    OK("write look");
    wait(3000);
    OK("write as id82");
    OK("write go lf");
    for (uint32_t i = 0; i < 6000 && !fake_id82_frames; i++)
        wait(1);
    memcpy(fake_tag.id, "\x01\x02\x03\x04\x05", 5);
    wait(20000);
    HAS("write", "Not finished: another tag.");
    CHECK(fake_id82_frames <= 8, "%u frames", fake_id82_frames);
}

/* a K8678 or another Hitag: no T5577 write, no other carrier, no ID82, whatever the card is made for */
static void test_hitag_excluded(void)
{
    static const uint32_t khz[6] = {125, 175, 250, 300, 375, 500};
    enum { K8678, ID8211, LOCKED, OTHER_KIND, PASSWORD, UNCLEAR, MUTE, QUIET, TAGS };

    for (uint32_t i = 0; i < 6; i++) {
        for (uint32_t tag = 0; tag < TAGS; tag++) {
            unit();
            card(khz[i]);
            hts_tag_new(&fake_hts);
            fake_hts.may_write = true;
            fake_hts_card = true;
            if (tag == ID8211)
                fake_hts.page[43] = 0x680639E0u;
            else if (tag == LOCKED)
                fake_hts.page[1] |= 0x8000u;
            else if (tag == OTHER_KIND)
                fake_hts.page[43] = 0x12345678u;
            else if (tag == PASSWORD)
                fake_hts.page[2] = 0x01020304u;
            else if (tag == UNCLEAR)
                fake_hts_garble = ~0u;
            else if (tag == MUTE)
                fake_hts.mute_from = 1;
            else if (tag == QUIET)
                fake_hts_quiet = true;
            bool fits = tag == K8678 || tag == ID8211 || tag == QUIET;
            OK("write look");
            wait(8000);
            HAS("write", fits ? "start possible" : "start not possible");
            CHECK(!strstr(out, "ID8265") && !strstr(out, "Tag at") && !write_as_offered(), "%u/%u: %s", khz[i], tag, out);
            HAS("write as id82", "error no such choice");
            say("write go lf");
            wait(20000);
            if (fits)
                HAS("write", tag == QUIET ? "result not finished" : "result complete"); /* quiet stays quiet */
            /* one that cannot be made out at 125 is looked for at the other carriers too */
            bool elsewhere = tag == PASSWORD || tag == UNCLEAR || tag == MUTE;
            CHECK(!fake_lf_writes && !fake_id82_frames && (elsewhere || !fake_far_fields) && !fake_violations,
                  "%u/%u: %u writes, %u id82, %u far, %u violations", khz[i], tag, fake_lf_writes, fake_id82_frames,
                  fake_far_fields, (unsigned)fake_violations);
            CHECK(fake_all_off(), "%u/%u: a field on", khz[i], tag);
        }
    }
}

static void look_at(uint32_t a);
enum { LOOK_PLAIN = 2 };

#define RELOOK_MISSES 3u

/* a T5577 heard at 125, 175 and 250 kHz that answers no question */
static void test_locked_far(void)
{
    static const uint32_t passwords[] = {0x19920427u, 0x51243648u, 0x000D8787u, 0xC0FFEE42u};
    char said[48];

    for (uint32_t i = 0; i < 4; i++) {
        unit();
        card(125);
        if (i == 3)
            settings_set_own(passwords[i], fake_now);
        far_tag(0, passwords[i]);
        fake_tag.at250 = true;
        fake_tag.writes_at = 0;
        OK("write look");
        wait(15000);
        HAS("write", "125 kHz tag, back");
        HAS("write", "start possible");
        CHECK(!fake_lf_writes, "looking wrote");
        OK("write go lf");
        wait(30000);
        HAS("write", "result complete");
        snprintf(said, sizeof said, "Opened with password %08lX", (unsigned long)passwords[i]);
        HAS("write", said);
        CHECK(fake_t55_logged > 1 && !fake_t55_log[0].password && !fake_t55_log[0].block && fake_t55_log[1].password &&
                  !fake_t55_log[1].block,
              "%u: first frames", i);
        CHECK(!fake_violations && fake_all_off(), "%u", i);
        if (i != 3)
            CHECK(holds_new(), "%u: not written", i);
        if (i == 3)
            settings_set(SET_PASSWORD, PASSWORD_OFF, fake_now);
    }

    /* not known, and a read-only tag: the tries and nothing else */
    for (uint32_t plain = 0; plain < 2; plain++) {
        unit();
        card(125);
        if (plain) {
            fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
            memcpy(fake_tag.id, em_old, 5);
            fake_tag.at175 = true;
            fake_may_write = true;
        } else {
            far_tag(0, 0xCAFEF00Du);
            fake_tag.writes_at = 0;
        }
        fake_tag.at250 = true;
        OK("write look");
        wait(15000);
        HAS("write", "start possible");
        CHECK(!write_as_offered(), "%u: id82 offered", plain);
        OK("write go lf");
        wait(30000);
        HAS("write", "Not a T5577, or its password is not known. Not written.");
        CHECK(only_tries(T55_PASSWORDS) && !fake_id82_frames && !fake_violations && fake_all_off(), "%u: %u writes",
              plain, fake_lf_writes);
    }

    /* missed at 125: listened to again before it counts as heard only far */
    uint32_t took[2] = {0, 0};
    for (uint32_t miss = 1; miss <= RELOOK_MISSES; miss++) {
        for (uint32_t locked = 0; locked < 2; locked++) {
            unit();
            card(125);
            far_tag(0, locked ? 0x19920427u : 0);
            fake_tag.at250 = true;
            fake_tag.writes_at = 0;
            fake_tag.miss125 = miss;
            OK("write look");
            wait(20000);
            HAS("write", locked ? "125 kHz tag, back" : "T5577, back");
            HAS("write", "start possible");
            CHECK(!fake_lf_writes && !fake_tag.miss125, "miss %u: %u left", miss, fake_tag.miss125);
            OK("write go lf");
            wait(30000);
            HAS("write", "result complete");
            CHECK(holds_new() && !fake_violations && fake_all_off(), "miss %u/%u", miss, locked);
        }
    }
    /* never heard at 125: refused, after the further listens */
    for (uint32_t silent = 0; silent < 2; silent++) {
        unit();
        card(125);
        far_tag(0, 0x19920427u);
        fake_tag.at250 = true;
        fake_tag.at125 = silent;
        OK("write look");
        do {
            wait(10);
            say("write");
            took[silent] += 10;
        } while (strstr(out, "state looking") && took[silent] < 60000);
        HAS("write", silent ? "125 kHz tag, back" : "Tag at 175 kHz, back");
        HAS("write", silent ? "start possible" : "start not possible");
        CHECK(!fake_lf_writes && !fake_violations && fake_all_off(), "silent %u", silent);
    }
    printf("  lfx: a locked T5577 silent at 125 kHz %u ms, heard %u ms\n", (unsigned)took[0], (unsigned)took[1]);

    /* heard at 250 only: as before */
    unit();
    card(125);
    far_tag(0, 0);
    fake_tag.at125 = fake_tag.at175 = false;
    fake_tag.at250 = true;
    fake_tag.writes_at = 250;
    OK("write look");
    wait(15000);
    HAS("write", "Tag at 250 kHz, back");
    HAS("write", "start not possible");
    CHECK(!fake_lf_writes, "250 only");

    /* a K8678 for 175, heard at 125 too: written there, or left alone if not proven */
    for (uint32_t locked = 0; locked < 2; locked++) {
        unit();
        card(125);
        hts_tag_new(&fake_hts);
        fake_hts.may_write = true;
        if (locked)
            fake_hts.page[2] = 0x01020304u;
        fake_hts_card = true;
        fake_hts_khz = 175;
        fake_hts_sends = 1;
        OK("write look");
        wait(30000);
        HAS("write", locked ? "No K8678 at" : "K8678 at 175 kHz, back");
        HAS("write", locked ? "start not possible" : "start possible");
        if (!locked) {
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
        }
        CHECK(!fake_lf_writes && !fake_id82_frames && !fake_violations, "K8678 %u: %u writes", locked, fake_lf_writes);
    }
}

/* step 1: a blank that answers no T5577 question and is heard at another carrier too gets the
 * password tries and nothing else */
static void test_far_too(void)
{
    static const uint32_t khz[5] = {175, 250, 300, 375, 500};
    enum { PLAIN, PASSWORD, ID82, TAGS }; /* what such a tag sends at 175 to 500 kHz is EM4100 */
    static const char *const cards[] = {"em4100", "hid"};

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t tag = 0; tag < TAGS; tag++) {
            for (uint32_t c = 0; c < 2; c++) {
                unit();
                card(125);
                if (c) {
                    memcard_writable()->kind = CARD_HID;
                    memcard_writable()->hid = 0x2006EC0C86ull;
                }
                if (tag == ID82) {
                    id82_tag(0);
                } else if (tag == PASSWORD) {
                    far_tag(0, 0x19920427u);
                    fake_tag.writes_at = 0;
                    fake_tag.at125 = true;
                    fake_tag.at175 = fake_tag.at250 = fake_tag.at300 = false;
                } else {
                    memset(&fake_tag, 0, sizeof fake_tag);
                    fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22};
                    memcpy(fake_tag.id, em_old, 5);
                }
                fake_tag.at175 = khz[i] == 175;
                fake_tag.at250 = khz[i] == 250;
                fake_tag.at300 = khz[i] == 300;
                fake_tag.at375 = khz[i] == 375;
                fake_tag.at500 = khz[i] == 500;
                fake_may_write = true;
                OK("write look");
                wait(15000);
                HAS("write", "start possible");
                HAS("write as id82", "error no such choice");
                OK("write go lf");
                wait(30000);
                if (tag == PASSWORD) {
                    HAS("write", "result complete");
                    HAS("write", "Opened with password 19920427");
                } else {
                    HAS("write", "Not a T5577, or its password is not known. Not written.");
                    CHECK(only_tries(T55_PASSWORDS), "%u/%u/%s: %u writes", (unsigned)khz[i], tag, cards[c],
                          fake_lf_writes);
                }
                CHECK(!fake_id82_frames && !fake_violations && fake_all_off(), "%u/%u/%s", (unsigned)khz[i], tag,
                      cards[c]);
            }
        }
    }

    /* stopped or another job while the look before the frames runs */
    for (uint32_t after = 1; after < 3000; after += 67) {
        for (uint32_t how = 0; how < 2; how++) {
            look_at(LOOK_PLAIN);
            OK("write go lf");
            wait(after);
            if (how == 0)
                OK("write stop");
            else
                write_abort();
            wait(10000);
            CHECK(fake_all_off() && !fake_violations, "after %u, %u", after, how);
        }
    }
}

/* ---- another blank at GO ---- */

enum { B_T55, B_PW, B_PLAIN, B_FAR, B_ID82, B_HID, B_FDXB, B_PW175, B_PLAIN175, B_ID82_175, B_K8678, B_ID8211, B_UNCLEAR, B_OTHER, BLANKS };

#define NOT_LOOKED "Not the blank looked at. Press WRITE again."

static bool is_hitag(uint32_t kind)
{
    return kind >= B_K8678;
}

/* every one of them sends the same number, but for the two that cannot */
static void place(uint32_t kind)
{
    uint64_t f = em4100_frame(em_old);

    memset(&fake_tag, 0, sizeof fake_tag);
    uint32_t wrong = fake_hts.wrong; /* still counted */
    memset(&fake_hts, 0, sizeof fake_hts);
    fake_hts_card = false;
    fake_hts_garble = 0;
    fake_may_write = true;
    if (is_hitag(kind)) {
        hts_tag_new(&fake_hts);
        fake_hts.may_write = true;
        fake_hts.page[4] = (uint32_t)(f >> 32);
        fake_hts.page[5] = (uint32_t)f;
        fake_hts_card = true;
        if (kind == B_ID8211)
            fake_hts.page[43] = 0x680639E0u;
        else if (kind == B_OTHER)
            fake_hts.page[43] = 0x12345678u;
        else if (kind == B_UNCLEAR)
            fake_hts_garble = ~0u;
    } else if (kind == B_T55) {
        far_tag(0, 0);
        fake_tag.at125 = true;
        fake_tag.at175 = false;
        fake_tag.writes_at = 0;
    } else if (kind == B_PW || kind == B_PW175) {
        far_tag(0, 0x19920427u);
        fake_tag.at125 = true;
        fake_tag.writes_at = 0;
        fake_tag.t55_password = true; /* no read without it */
        fake_tag.at175 = kind == B_PW175;
    } else if (kind == B_FAR) {
        far_tag(375, 0);
    } else if (kind == B_ID82 || kind == B_ID82_175) {
        id82_tag(0);
        fake_tag.at175 = kind == B_ID82_175;
    } else if (kind == B_PLAIN || kind == B_PLAIN175) {
        fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .at175 = kind == B_PLAIN175, .late_us = 22};
        memcpy(fake_tag.id, em_old, 5);
    } else {
        fake_tag = (fake_tag_t){.present = true, .periods = 64, .late_us = 8, .other = kind == B_HID ? 3 : 4};
        if (kind == B_HID) {
            fake_tag.at125 = true;
            hid_frame(0x12345678ABCull, fake_tag.page0 + 1);
        } else {
            fake_tag.at134 = true;
            fdxb_frame(0x0000000100000001ull, 0, fake_tag.page0 + 1);
        }
    }
    fake_hts.wrong = wrong;
}

/* does GO write onto b, where step 1 had a */
static bool goes(uint32_t a, uint32_t b)
{
    switch (a) {
    case B_PW:
    case B_PLAIN: /* could not be asked: the same number and no Hitag */
        /* what is heard at another carrier too gets nothing, a T5577 that answers does */
        return b == B_T55 || b == B_PW || b == B_PLAIN || b == B_ID82;
    case B_ID82: /* no T5577 answer and no Hitag */
        return b == B_PW || b == B_PLAIN || b == B_ID82;
    default:
        return a == b;
    }
}

static uint32_t frames_out(void)
{
    return fake_lf_writes + fake_id82_frames + fake_hts.programmed;
}

static void look_at(uint32_t a)
{
    unit();
    card(125);
    place(a);
    OK("write look");
    wait(8000);
    if (a == B_ID82)
        OK("write as id82");
    HAS("write", "start possible");
}

static void test_swaps(void)
{
    static const uint32_t looked[] = {B_T55, B_PW, B_PLAIN, B_ID82, B_HID, B_FDXB, B_K8678, B_ID8211};

    for (uint32_t i = 0; i < sizeof looked / sizeof looked[0]; i++) {
        for (uint32_t b = 0; b < BLANKS; b++) {
            uint32_t a = looked[i];
            look_at(a);
            place(b);
            OK("write go lf");
            wait(30000);
            say("write");
            if (goes(a, b)) {
                CHECK(frames_out() || (a == B_PLAIN && b != B_PLAIN), "%u/%u: nothing went out: %s", a, b, out);
            } else {
                CHECK(!frames_out() && !fake_hts.wrong && !strstr(out, "result complete"), "%u/%u: %u frames: %s", a, b,
                      frames_out(), out);
                /* a Hitag looked at is waited for */
                CHECK(is_hitag(a) || strstr(out, NOT_LOOKED), "%u/%u: %s", a, b, out);
            }
            CHECK(fake_all_off() && !fake_violations, "%u/%u: %u violations", a, b, (unsigned)fake_violations);
            fake_violations = 0;
        }
    }

    /* taken away while writing, a K8678 put there: no frame once it lies there */
    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t after = 1; after < 2000; after += 93) {
            uint32_t a = looked[i];
            look_at(a);
            OK("write go lf");
            wait(after);
            memset(&fake_tag, 0, sizeof fake_tag);
            wait(1200);
            uint32_t sent = fake_lf_writes + fake_id82_frames;
            place(B_K8678);
            wait(30000);
            CHECK(fake_lf_writes + fake_id82_frames == sent && !fake_hts.programmed && !fake_hts.wrong,
                  "%u after %u: %u frames", a, after, fake_lf_writes + fake_id82_frames - sent);
            CHECK(fake_all_off() && !fake_violations, "%u after %u", a, after);
            fake_violations = 0;
        }
    }
}

/* an EM4305 and the commands: "lf em4305 info", "erase look"; a K8678 gets none of its frames */
static void test_em_commands(void)
{
    unit();
    card(125);
    fake_tag.present = fake_tag.em4305 = fake_tag.at125 = true;
    fake_tag.periods = 64;
    fake_tag.late_us = 22;
    fake_em.word[0] = 0x00040072u;
    fake_em.word[1] = 0x1234ABCDu;
    fake_em.word[2] = 0x84AC15E2u;
    fake_em.word[4] = 0x0015805Fu;
    HAS("lf em4305 info", "type 9, login 84AC15E2, answers Manchester at 64 periods, start gap 440 us");
    HAS("lf em4305 info", "word 01 1234ABCD");
    HAS("lf em4305 info", "word 04 0015805F");
    HAS("lf em4305 info", "word 15 00000000");
    HAS("lf em4305 info", "config: 64 periods, Manchester, sends to word 6, read login yes, write login yes");
    CHECK(!strstr(out, "word 02") && !strstr(out, "edges"), "%s", out);
    HAS("lf em4305 info 40 raw", "start gap 320 us");
    CHECK(strstr(out, "edges ") != NULL, "%s", out);
    fake_em.word[4] = 0x0001808Fu;
    HAS("lf em4305 info raw", "answers biphase at 32 periods");
    CHECK(strstr(out, "biphase 32: ") && strstr(out, "preamble ends at") && strstr(out, "Manchester 64: "), "%s", out);
    fake_em.word[4] = 0x0015805Fu;
    fake_em.lead_least = 400;
    HAS("lf em4305 info 40", "no answer, start gap 320 us");
    HAS("lf em4305 info 55", "type 9");
    fake_em.lead_least = 0;
    OK("lf em4305 info");
    HAS("lf em4305", "error");
    HAS("lf em4305 info 50", "error");
    HAS("lf em4305 info raw 40", "error");
    HAS("lf em4305 write", "error");
    CHECK(!fake_em.writes && !fake_lf_writes && fake_all_off() && !fake_violations, "info: %u writes",
          (unsigned)fake_em.writes);

    OK("erase look");
    wait(12000);
    HAS("erase", "EM4305 blank, back");
    HAS("erase", "Stays: password, other words.");
    CHECK(!fake_em.writes && !fake_lf_writes && !fake_violations, "erase");
    OK("erase stop");

    fake_tag.present = false;
    HAS("lf em4305 info", "no answer");
    CHECK(fake_all_off() && !fake_violations, "gone");

    unit();
    card(125);
    hts_tag_new(&fake_hts);
    fake_hts.may_write = true;
    fake_hts_card = true;
    fake_may_write = true;
    OK("write look");
    wait(15000);
    HAS("write", "K8678, back");
    CHECK(!fake_em.frames, "K8678: %u frames", (unsigned)fake_em.frames);
    OK("write stop");
}

/* a write listens in the buffers a read leaves its result in */
static void test_shared_buffers(void)
{
    unit();
    card(125);
    fake_tag.present = fake_tag.em4305 = fake_tag.at125 = true;
    fake_tag.periods = 64;
    fake_tag.late_us = 22;
    fake_em.word[0] = 0x00040072u;
    fake_em.word[1] = 0x1234ABCDu;
    fake_em.word[4] = 0x0015805Fu;
    for (uint32_t round = 0; round < 2; round++) {
        fake_em.word[4] = 0x0015805Fu; /* something to write again */
        fake_em.word[5] = fake_em.word[6] = 0;
        HAS("lf em4305 info", "word 01 1234ABCD");
        CHECK(reading_em4305_job() != NULL, "%u: no result", round);
        fake_may_write = true;
        OK("write look");
        CHECK(reading_em4305_job() == NULL, "%u: the result of the read outlives its buffer", round);
        wait(15000);
        HAS("write", "EM4305 blank, back");
        OK("write go lf");
        wait(20000);
        HAS("write", "result complete");
        CHECK(fake_all_off() && !fake_violations, "%u: %u violations", round, (unsigned)fake_violations);
    }
    HAS("lf em4305 info", "word 01 1234ABCD");
}

int lfx_suite(void)
{
    test_frames();
    test_far();
    test_id82();
    test_hitag_excluded();
    test_swaps();
    test_far_too();
    test_locked_far();
    test_far_write();
    test_far_twice();
    test_far_go();
    test_far_deaf();
    test_far_blind();
    test_far_numbered();
    test_look_at_one();
    test_poor_at_125();
    test_password_unheard();
    test_em_commands();
    test_shared_buffers();
    test_safety();
    CHECK(!fake_violations, "%u violations", (unsigned)fake_violations);
    printf("  lfx: %ld checks, %ld failures\n", checks, failures);
    return failures ? 1 : 0;
}

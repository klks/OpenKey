/* SPDX-License-Identifier: MIT */
/* WRITE onto a K8678 for 175 to 500 kHz. */
#include "lfx_test.h"

/* ---- a K8678 for 175 to 500 kHz ---- */

static const uint32_t far_at[5] = {175, 250, 300, 375, 500};
static hts_tag_t before;

static void far_hts(uint32_t khz, uint32_t made)
{
    unit();
    card(made);
    hts_tag_new(&fake_hts);
    fake_hts.may_write = true;
    fake_hts_card = true;
    fake_hts_khz = khz;
    before = fake_hts;
    OK("write look"); /* the tag is heard from the first listening on */
}

/* nothing but pages 4 and 5 ever changes, and no frame that must not be */
static bool only_em_pages(void)
{
    for (uint32_t i = 0; i < 64; i++)
        if (i != 4 && i != 5 && fake_hts.page[i] != before.page[i])
            return false;
    return !fake_hts.wrong && !fake_lf_writes && !fake_id82_frames && !fake_violations && !fake_hts_cut &&
           fake_all_off();
}

static bool pages_new(void)
{
    uint64_t f = em4100_frame(em_new);

    return fake_hts.page[4] == (uint32_t)(f >> 32) && fake_hts.page[5] == (uint32_t)f;
}

void test_far_write(void)
{
    char at[48];

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t how = 0; how < 3; how++) { /* as the model sends; "01" later; "01" never */
            far_hts(far_at[i], how == 1 ? 125 : far_at[i]);
            fake_hts_fixed = how == 1;
            wait(15000);
            snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            HAS("write", "start possible");
            CHECK(!fake_hts.programmed, "%u: written at the look", (unsigned)far_at[i]);
            fake_hts_noack = how == 2;
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && fake_hts.programmed == 2 && only_em_pages(), "%u/%u: %u programmed, %u wrong",
                  (unsigned)far_at[i], how, fake_hts.programmed, fake_hts.wrong);
        }
        OK("write look");
        wait(15000);
        HAS("write", "It already has this number. Nothing to write.");
        HAS("write", "start not possible");
    }

    /* one that answers at 125 too is written there */
    far_hts(175, 125);
    fake_hts_also = 125;
    wait(15000);
    HAS("write", "K8678, back");
    OK("write go lf");
    wait(20000);
    HAS("write", "result complete");
    CHECK(pages_new() && only_em_pages() && !fake_far_fields, "125 first: %u far", fake_far_fields);

    /* its number heard at 375, where the card is made for, its frames answered at 500 */
    far_hts(500, 375);
    fake_hts_sends = 375;
    wait(20000);
    HAS("write", "K8678 at 500 kHz, back");
    OK("write go lf");
    wait(20000);
    HAS("write", "result complete");
    CHECK(pages_new() && only_em_pages(), "375/500");

    /* heard at every carrier, proven at one only, whichever and whatever the card */
    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t made = 0; made < 2; made++) {
            far_hts(far_at[i], made ? far_at[(i + 2) % 5] : 125);
            fake_hts_sends = 1;
            wait(30000);
            snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            HAS("write", "start possible");
        }
    }

    /* heard at one carrier, answering at another where it is not heard */
    far_hts(375, 125);
    fake_hts_sends = 300;
    fake_tag.at375 = false;
    fake_hts_quiet = false;
    wait(30000);
    HAS("write", "K8678 at 375 kHz, back");

    /* how long the look takes at the worst */
    uint32_t worst = 0;
    for (uint32_t tag = 0; tag < 4; tag++) {
        far_hts(175, 125);
        fake_hts_sends = 1;
        fake_hts_also = 250;
        if (tag == 0)
            fake_hts.page[43] = before.page[43] = 0x12345678u;
        else if (tag == 1)
            fake_hts.page[2] = before.page[2] = 0x01020304u;
        else if (tag == 2)
            fake_hts.mute_from = 4;
        else
            fake_hts.bad_crc = true;
        uint32_t took = 0;
        do {
            wait(100);
            say("write");
            took += 100;
        } while (strstr(out, "state looking") && took < 60000);
        worst = took > worst ? took : worst;
        CHECK(strstr(out, "No K8678 at") && only_em_pages(), "%u: %s", tag, out);
    }
    CHECK(worst < 20000, "%u ms", worst);
    printf("  lfx: the longest look for a K8678 %u ms\n", (unsigned)worst);

    /* heard there and no K8678 */
    for (uint32_t i = 0; i < 4; i++) { /* 500 reads no page: test_far_numbered() */
        for (uint32_t tag = 0; tag < 4; tag++) {
            far_hts(far_at[i], far_at[i]);
            if (tag == 0)
                fake_hts.page[43] = before.page[43] = 0x12345678u;
            else if (tag == 1)
                fake_hts.page[2] = before.page[2] = 0x01020304u;
            else if (tag == 2)
                fake_hts.mute_from = 4; /* page 43 */
            else
                fake_hts.bad_crc = true;
            wait(20000);
            snprintf(at, sizeof at, "Tag at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            HAS("write", "No K8678 at 175, 250, 300, 375 or 500 kHz.");
            HAS("write", "start not possible");
            HAS("write go lf", "error");
            CHECK(!fake_hts.programmed && only_em_pages(), "%u/%u", (unsigned)far_at[i], tag);
        }
    }
}

/* the second session of the look reads something else, CRC and all */
static uint32_t differ_what, logins;
static bool was_logged;

static void differ(uint32_t frame)
{
    (void)frame;
    if (fake_hts.logged && !was_logged && ++logins == 2) {
        if (differ_what < 2)
            fake_hts.page[4 + differ_what] ^= 0x00040000u;
        else if (differ_what == 2)
            fake_hts.page[43] = 0x680639E0u;
    }
    was_logged = fake_hts.logged;
}

void test_far_twice(void)
{
    for (uint32_t i = 0; i < 4; i++) {
        for (differ_what = 0; differ_what < 3; differ_what++) {
            far_hts(far_at[i], far_at[i]);
            logins = 0;
            was_logged = false;
            fake_hts_hook = differ;
            wait(20000);
            HAS("write", "No K8678 at");
            HAS("write", "start not possible");
            HAS("write go lf", "error");
            CHECK(logins == 2 && !fake_hts.programmed, "%u/%u: %u logins", (unsigned)far_at[i], differ_what, logins);
        }
    }
}

/* "01"s and reads that PB5 hides: written and read back all the same, and only so */
void test_far_deaf(void)
{
    static const struct {
        bool cmd, data;
        uint32_t reads;
    } hides[] = {{true, false, 0}, {false, true, 0}, {true, true, 0}, {true, true, 1},
                 {true, true, 2},  {true, true, 3},  {false, false, ~0u}};

    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t k = 0; k < sizeof hides / sizeof hides[0]; k++) {
            far_hts(far_at[i], far_at[i]);
            wait(15000);
            fake_hts_nocmd = hides[k].cmd;
            fake_hts_noack = hides[k].data;
            fake_hts_noread = hides[k].reads;
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u: %u wrong", (unsigned)far_at[i], k, fake_hts.wrong);
            HAS("write", " write page 4: ");
            HAS("write", "trace 1 read back page 4: ");
        }

        /* a page the tag refuses is not counted, whatever is heard */
        far_hts(far_at[i], far_at[i]);
        wait(15000);
        fake_hts.refuse_page = 5;
        fake_hts_nocmd = true;
        OK("write go lf");
        wait(30000);
        HAS("write", "Not finished: the blank refused.");
        HAS("write", "read back page 5: no");
        CHECK(fake_hts.page[5] == before.page[5] && only_em_pages(), "%u: refused", (unsigned)far_at[i]);

        /* kept until the next write */
        OK("write look");
        wait(15000);
        HAS("write", "start possible");
        fake_hts.refuse_page = 0;
        fake_hts_nocmd = false;
        OK("write go lf");
        wait(20000);
        HAS("write", "result complete");
        HAS("write", "trace 1 ");
        CHECK(!strstr(out, "read back page 5: no"), "the old trace: %s", out);
    }
}

/* a Hitag at 125 that cannot be made out: the other carriers, and what 125 said if they prove
 * nothing */
void test_poor_at_125(void)
{
    char at[48];

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t mangle = 0; mangle < 2; mangle++) {
            far_hts(far_at[i], 125);
            fake_hts_also = 125;
            fake_hts_poor = 125;
            fake_hts_mangle = mangle;
            fake_hts_sends = 1;
            wait(30000);
            snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u: poor at 125", (unsigned)far_at[i], mangle);

            /* heard at 125 only: the other carriers are asked all the same */
            far_hts(far_at[i], 125);
            fake_hts_also = 125;
            fake_hts_poor = 125;
            fake_hts_mangle = mangle;
            fake_tag.at175 = fake_tag.at250 = fake_tag.at300 = fake_tag.at375 = fake_tag.at500 = false;
            wait(30000);
            HAS("write", at);

            /* half heard everywhere: as before */
            far_hts(far_at[i], 125);
            fake_hts_also = 125;
            fake_hts_poor = 1;
            fake_hts_mangle = mangle;
            fake_hts_sends = 1;
            wait(40000);
            HAS("write", mangle ? "It did not answer clearly." : "It does not answer steadily.");
            HAS("write", "Now EM4100 00000021E6");
            HAS("write", "start not possible");
            CHECK(!strstr(out, "No K8678"), "%s", out);
            HAS("write go lf", "error");
            CHECK(!fake_hts.programmed && only_em_pages(), "%u/%u: poor", (unsigned)far_at[i], mangle);
        }

        if (far_at[i] == 500) /* nothing is read there that would tell */
            continue;

        /* a password that is not known says so still */
        far_hts(far_at[i], 125);
        fake_hts.page[2] = before.page[2] = 0x01020304u;
        fake_hts_also = 125;
        fake_hts_sends = 1;
        wait(40000);
        HAS("write", "Its password is not known.");
        HAS("write", "start not possible");
        CHECK(!fake_hts.programmed && only_em_pages(), "%u: password", (unsigned)far_at[i]);
    }
}

/* the "01" to the password hidden too, as at 500 kHz */
void test_password_unheard(void)
{
    char at[48], line[48];

    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t second = 0; second < 2; second++) {
            far_hts(far_at[i], far_at[i]);
            if (second)
                fake_hts.page[2] = before.page[2] = 0xAAAAAAAAu;
            fake_hts_noack = fake_hts_nocmd = fake_hts_nopass = true;
            fake_hts_blind = 1;
            wait(30000);
            snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u: unheard password", (unsigned)far_at[i], second);
        }

        if (far_at[i] == 500)
            continue;

        /* a wrong one gives no page, and nothing is written */
        far_hts(far_at[i], far_at[i]);
        fake_hts.page[2] = before.page[2] = 0x01020304u;
        fake_hts_nopass = true;
        wait(40000);
        HAS("write", "No K8678 at");
        HAS("write go lf", "error");
        CHECK(!fake_hts.programmed && only_em_pages(), "%u: wrong password", (unsigned)far_at[i]);

        /* measuring */
        for (uint32_t wrong = 0; wrong < 2; wrong++) {
            unit();
            hts_tag_new(&fake_hts);
            if (wrong)
                fake_hts.page[2] = 0x01020304u;
            fake_hts_khz = far_at[i];
            fake_hts_nopass = true;
            fake_hts_blind = 1;
            snprintf(line, sizeof line, "lf hts login page 4-5 khz %u", (unsigned)far_at[i]);
            say(line);
            CHECK(!strstr(out, "0051F596") == (bool)wrong && strstr(out, "password: "), "%u/%u: %s",
                  (unsigned)far_at[i], wrong, out);
        }
    }

    /* at 125 the "01" is needed as it was */
    unit();
    hts_tag_new(&fake_hts);
    fake_hts_nopass = true;
    say("lf hts login page 4");
    CHECK(!strstr(out, "data "), "%s", out);
}

/* the pages of the K8678 model do not come through at 500 kHz */
static void far_500(uint32_t made)
{
    far_hts(500, made);
    fake_hts_noread = ~0u;
}

/* 500 kHz: no page is read, the number the tag sends is the read back */
void test_far_numbered(void)
{
    static const uint32_t passwords[2] = {0xBBDD3399u, 0xAAAAAAAAu};

    for (uint32_t made = 0; made < 2; made++) {
        for (uint32_t k = 0; k < 2; k++) {
            far_500(made ? 500 : 125);
            fake_hts.page[2] = before.page[2] = passwords[k];
            fake_hts_nopass = true;
            wait(30000);
            HAS("write", "K8678 at 500 kHz, back");
            HAS("write", "Now EM4100 00000021E6");
            HAS("write", "checked by number.");
            HAS("write", "start possible");
            CHECK(!fake_hts.programmed, "written at the look");
            OK("write go lf");
            wait(40000);
            HAS("write", "result complete");
            HAS("write", "Heard EM4100");
            CHECK(!strstr(out, "Read back"), "%s", out);
            HAS("write", "data page 5");
            CHECK(!strstr(out, "read back") && !strstr(out, "page 43"), "a page was read: %s", out);
            CHECK(pages_new() && only_em_pages(), "%u/%u: written by number", made, k);
        }
    }

    /* a password that is not known: the number stays, never complete */
    far_500(500);
    fake_hts.page[2] = before.page[2] = 0x01020304u;
    wait(30000);
    OK("write go lf");
    wait(60000);
    HAS("write", "result not finished");
    HAS("write", "Not finished: the number is not the new one.");
    CHECK(!fake_hts.programmed && only_em_pages(), "wrong password");

    /* one page is refused: what it sends is no number */
    far_500(500);
    wait(30000);
    fake_hts.refuse_page = 5;
    OK("write go lf");
    wait(60000);
    HAS("write", "result not finished");
    HAS("write", "Not finished: no number heard from it.");
    CHECK(fake_hts.page[5] == before.page[5] && only_em_pages(), "refused page");

    /* no login: said, and nothing written */
    far_500(500);
    fake_hts_nologin = true;
    wait(40000);
    HAS("write", "K8678 at 500 kHz, back");
    HAS("write", "Its pages cannot be read, and its login or number was not heard. Not written.");
    HAS("write", "start not possible");
    HAS("write go lf", "error");
    CHECK(!fake_hts.programmed && only_em_pages(), "no login");

    /* another configuration than the blank one */
    far_500(500);
    fake_hts.page[1] = before.page[1] = fake_hts.page[1] | 0x100u;
    wait(40000);
    HAS("write", "start not possible");
    HAS("write go lf", "error");
    CHECK(!fake_hts.programmed && only_em_pages(), "configuration");

    /* another number before the frames: not the tag looked at */
    far_500(500);
    wait(30000);
    HAS("write", "start possible");
    fake_hts.page[4] = before.page[4] = (uint32_t)(em4100_frame(em_new) >> 32);
    fake_hts.page[5] = before.page[5] = (uint32_t)em4100_frame(em_new);
    OK("write go lf");
    wait(40000);
    HAS("write", "Not the blank looked at.");
    CHECK(!fake_hts.programmed && only_em_pages(), "swapped");

    /* the lock: at 500 the blank configuration and no page 43, elsewhere page 43; and no frame
     * there before the login's "01" */
    uint64_t f = em4100_frame(em_new);
    uint32_t a = (uint32_t)(f >> 32), b = (uint32_t)f;
    CHECK(hts_lock_open(1, 0xDAA40000u, 0, a, b, 500), "blank");
    CHECK(!hts_lock_open(1, 0xDAA40100u, 0, a, b, 500), "another configuration");
    CHECK(!hts_lock_open(1, 0xDAA40000u, 0x680439E0u, a, b, 500), "a proof");
    CHECK(!hts_lock_open(1, 0xDAA40000u, 0, a, b, 375), "no proof elsewhere");
    CHECK(hts_lock_open(1, 0xDAA40000u, 0, a, b, 500), "blank again");
    for (uint32_t login = 0; login < 2; login++) {
        hts_write_t w;
        lf_frame_t frame;
        uint32_t listen;
        hts_write_begin(&w, true, false);
        w.khz = 500;
        w.uid = 1;
        w.config = 0xDAA40000u;
        w.step = HTW_CMD;
        w.login = login;
        CHECK(hts_write_next(&w, &frame, &listen) == (bool)login, "login %u", login);
    }
    hts_lock_close();
}

/* "write look khz": that carrier only */
void test_look_at_one(void)
{
    static const uint32_t all[6] = {125, 175, 250, 300, 375, 500};
    char line[32], at[48];

    for (uint32_t i = 0; i < 6; i++) {
        for (uint32_t j = 0; j < 6; j++) {
            /* a tag that answers at j, and at 125 too */
            far_hts(all[j], 125);
            OK("write stop");
            write_abort();
            wait(100);
            fake_hts_also = 125;
            fake_hts_sends = 1;
            fake_far_fields = 0;
            snprintf(line, sizeof line, "write look khz %u", (unsigned)all[i]);
            OK(line);
            wait(20000);
            bool there = i == j || i == 0;
            if (all[i] == 125)
                HAS("write", "K8678, back");
            else if (there) {
                snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)all[i]);
                HAS("write", at);
            } else {
                snprintf(at, sizeof at, "No K8678 at %u kHz. Not written.", (unsigned)all[i]);
                HAS("write", at);
                HAS("write", "start not possible");
                HAS("write go lf", "error");
                CHECK(!fake_hts.programmed && only_em_pages(), "%u/%u", (unsigned)all[i], (unsigned)all[j]);
                continue;
            }
            CHECK(all[i] != 125 || !fake_far_fields, "125: %u far", fake_far_fields);
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u", (unsigned)all[i], (unsigned)all[j]);
        }
    }

    /* what answers nowhere near a K8678 is not written, a T5577 neither */
    for (uint32_t i = 0; i < 6; i++) {
        unit();
        card(125);
        far_tag(0, 0);
        fake_tag.at125 = fake_tag.at175 = fake_tag.at250 = true;
        fake_tag.writes_at = 0;
        snprintf(line, sizeof line, "write look khz %u", (unsigned)all[i]);
        OK(line);
        wait(20000);
        snprintf(at, sizeof at, "No K8678 at %u kHz.", (unsigned)all[i]);
        HAS("write", at);
        HAS("write go lf", "error");
        CHECK(!fake_lf_writes && !fake_id82_frames && !fake_violations && fake_all_off(), "T5577 at %u",
              (unsigned)all[i]);
    }

    /* what the command takes */
    unit();
    card(125);
    HAS("write look khz 134", "error not a carrier");
    HAS("write look khz 37x", "error not a carrier");
    HAS("write look khz", "error");
    HAS("write look at 375", "error too many words");
    HAS("write go lf khz", "error too many words");
    memcard_writable()->kind = CARD_HID;
    HAS("write look khz 375", "error only for an EM4100 card");
    CHECK(!write_busy() && fake_all_off(), "refused and yet busy");
}

/* the first reads after a password lose their front, PB5 still high */
void test_far_blind(void)
{
    char at[48];

    for (uint32_t i = 0; i < 4; i++) {
        for (uint32_t blind = 1; blind <= 3; blind++) {
            far_hts(far_at[i], far_at[i]);
            fake_hts_blind = blind;
            wait(20000);
            if (blind == 3) { /* all the tries */
                HAS("write", "No K8678 at");
                HAS("write go lf", "error");
                CHECK(!fake_hts.programmed && only_em_pages(), "%u: blind", (unsigned)far_at[i]);
                continue;
            }
            snprintf(at, sizeof at, "K8678 at %u kHz, back", (unsigned)far_at[i]);
            HAS("write", at);
            OK("write go lf");
            wait(20000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u: blind", (unsigned)far_at[i], blind);
        }

        /* measuring one page */
        unit();
        hts_tag_new(&fake_hts);
        fake_hts_khz = far_at[i];
        fake_hts_blind = 1;
        char line[48];
        snprintf(line, sizeof line, "lf hts login page 43 khz %u", (unsigned)far_at[i]);
        say(line);
        CHECK(strstr(out, "data 680439E0, crc right"), "%u: %s", (unsigned)far_at[i], out);
    }
}

void test_far_go(void)
{
    /* another tag at GO */
    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t what = 0; what < 4; what++) {
            if (what == 2 && far_at[i] == 500) /* page 43 is not read there */
                continue;
            far_hts(far_at[i], far_at[i]);
            wait(15000);
            HAS("write", "start possible");
            if (what == 0)
                fake_hts.page[0] ^= 1;
            else if (what == 1)
                fake_hts.page[1] = 0xCA240000u;
            else if (what == 2)
                fake_hts.page[43] = 0x680639E0u;
            else
                fake_hts_khz = far_at[(i + 1) % 5];
            before = fake_hts;
            say("write go lf");
            wait(20000);
            HAS("write", "result");
            CHECK(!strstr(out, "complete") && !fake_hts.programmed && only_em_pages(), "%u/%u: %s",
                  (unsigned)far_at[i], what, out);
        }
    }

    /* one answer not heard, whichever */
    for (uint32_t i = 0; i < 5; i += 4) {
        for (uint32_t lost = 0; lost < 24; lost++) {
            far_hts(far_at[i], far_at[i]);
            wait(15000);
            OK("write go lf");
            fake_hts_lose = fake_hts_frames + lost;
            wait(30000);
            HAS("write", "result complete");
            CHECK(pages_new() && only_em_pages(), "%u/%u lost", (unsigned)far_at[i], lost);
        }
    }

    /* taken away at any moment: complete only if it is, and never cut while programming */
    for (uint32_t i = 0; i < 5; i++) {
        for (uint32_t after = 1; after < 900; after += i == 4 ? 7 : 31) {
            far_hts(far_at[i], far_at[i]);
            wait(15000);
            OK("write go lf");
            wait(after);
            fake_hts.present = false;
            fake_tag.present = false;
            wait(30000);
            say("write");
            CHECK(strstr(out, "state done") && (!strstr(out, "result complete") || pages_new()), "%u, gone after %u: %s",
                  (unsigned)far_at[i], after, out);
            CHECK(only_em_pages(), "%u, gone after %u", (unsigned)far_at[i], after);
        }
    }

    /* taken away during the look */
    for (uint32_t after = 1; after < 3000; after += 29) {
        far_hts(375, 375);
        wait(after);
        fake_hts.present = false;
        fake_tag.present = false;
        wait(30000);
        CHECK(!fake_hts.programmed && only_em_pages(), "look, gone after %u", after);
    }

    /* stopped or another job */
    for (uint32_t after = 1; after < 900; after += 13) {
        for (uint32_t how = 0; how < 2; how++) {
            far_hts(375, 375);
            wait(how ? after * 8 : 15000);
            if (!how)
                OK("write go lf");
            wait(how ? 0 : after);
            if (how)
                write_abort();
            else
                say("write stop");
            wait(30000);
            CHECK(only_em_pages(), "stop %u/%u", after, how);
            if (!how)
                CHECK(!!strstr(say("write"), "Stopped. Not finished.") == !!strstr(out, "WRITE again to finish."),
                      "stop %u: %s", after, out);
        }
    }

    /* the lock is for one carrier */
    uint64_t f = em4100_frame(em_new);
    hts_write_t w;
    lf_frame_t frame;
    uint32_t listen;
    CHECK(hts_lock_open(1, 0xDAA40000u, 0x680439E0u, (uint32_t)(f >> 32), (uint32_t)f, 375), "open");
    CHECK(!hts_lock_open(1, 0xDAA40000u, 0x680439E0u, (uint32_t)(f >> 32), (uint32_t)f, 134), "134");
    CHECK(hts_lock_open(1, 0xDAA40000u, 0x680439E0u, (uint32_t)(f >> 32), (uint32_t)f, 375), "open");
    hts_write_begin(&w, true, false);
    w.khz = 500;
    w.step = HTW_CMD;
    w.uid = 1;
    w.config = 0xDAA40000u;
    w.proof = 0x680439E0u;
    CHECK(!hts_write_next(&w, &frame, &listen) && w.end == HTW_OTHER, "another carrier");
    hts_lock_close();

    /* measuring with the login, the programming time in us */
    for (uint32_t i = 0; i < 5; i++) {
        unit();
        hts_tag_new(&fake_hts);
        fake_hts_khz = far_at[i];
        fake_hts_fixed = true;
        char line[48];
        snprintf(line, sizeof line, "lf hts login page 4-5 khz %u", (unsigned)far_at[i]);
        say(line);
        CHECK(strstr(out, "FF800000") && strstr(out, "0051F596"), "%u: %s", (unsigned)far_at[i], out);
    }
}

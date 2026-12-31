/* SPDX-License-Identifier: MIT */
/* What ends a 125 kHz write from outside: never in a frame, and no stand-in block 0 left. */
#include "lfx_test.h"

#define TEMP 0x00088040u /* T55_TEMP_CONFIG */

extern int fake_reboots, fake_recoveries, fake_offs;

enum { CHIP_T55, CHIP_EM, CHIP_ID82, CHIPS };

static uint32_t frames_out(uint32_t chip)
{
    return chip == CHIP_T55 ? fake_lf_writes : chip == CHIP_EM ? fake_em.writes : fake_id82_frames;
}

/* to the first write frame, which is still going out */
static void in_a_frame(uint32_t chip)
{
    unit();
    card(125);
    if (chip == CHIP_T55) {
        far_tag(0, 0);
        fake_tag.at125 = true;
        fake_tag.writes_at = 0;
    } else if (chip == CHIP_EM) {
        fake_tag = (fake_tag_t){.present = true, .em4305 = true, .at125 = true, .at134 = true, .periods = 64,
                                .late_us = 22};
        fake_em.word[0] = 0x00040072u;
        fake_em.word[1] = 0x1234ABCDu;
        fake_em.word[4] = 0x0001805Fu;
        fake_may_write = true;
    } else {
        uint64_t f = em4100_frame(em_old);
        fake_tag = (fake_tag_t){.present = true, .periods = 64, .at125 = true, .late_us = 22, .id82 = true};
        memcpy(fake_tag.id, em_old, 5);
        fake_tag.id82_word[0] = (uint32_t)(f >> 32);
        fake_tag.id82_word[1] = (uint32_t)f;
        fake_may_write = true;
    }
    OK("write look");
    wait(4000);
    if (chip == CHIP_ID82)
        OK("write as id82");
    OK("write go lf");
    for (uint32_t i = 0; i < 20000 && !frames_out(chip); i++)
        wait(1);
    CHECK(frames_out(chip) == 1 && write_busy(), "chip %u: %u frames", chip, frames_out(chip));
}

static void test_triggers(void)
{
    static const char *const names[] = {"off", "reboot", "recovery", "power key", "card changed", "lf em", "phone add",
                                        "setup", "another job"};

    for (uint32_t chip = 0; chip < CHIPS; chip++) {
        for (uint32_t how = 0; how < sizeof names / sizeof names[0]; how++) {
            in_a_frame(chip);
            int off = fake_offs, boot = fake_reboots, rec = fake_recoveries;
            if (how == 0)
                OK("off");
            else if (how == 1)
                OK("reboot");
            else if (how == 2)
                OK("recovery");
            else if (how == 3)
                app_later(ACTION_OFF);
            else if (how == 4)
                memcard_set(memcard());
            else if (how == 5)
                HAS("lf em 125", "error busy");
            else if (how == 6)
                HAS("phone add", "error busy");
            else if (how == 7)
                HAS("setup ok", "error");
            else
                reading_stop();
            wait(10000);
            CHECK(!fake_violations && fake_all_off() && !write_busy(), "chip %u, %s: %u violations", chip, names[how],
                  (unsigned)fake_violations);
            CHECK(fake_offs - off == (how == 0 || how == 3) && fake_reboots - boot == (how == 1) &&
                      fake_recoveries - rec == (how == 2),
                  "chip %u, %s: not ended so", chip, names[how]);
            if (how >= 5)
                HAS("write", "result complete");
            else if (chip == CHIP_ID82 && how < 4) /* never between its frames */
                CHECK(fake_id82_frames == 4, "%s: %u id82 frames", names[how], fake_id82_frames);
            else
                CHECK(frames_out(chip) == (chip == CHIP_ID82 ? 4u : 1u), "chip %u, %s: %u frames", chip, names[how],
                      frames_out(chip));
        }
    }
}

/* ---- the lock under HID, where block 0 is a stand-in ---- */

#define HID_BITS 0x2006EC0C86ull

static void locking(void)
{
    static card_t c;

    unit();
    memset(&c, 0, sizeof c);
    c.kind = CARD_HID;
    c.khz = 125;
    c.hid = HID_BITS;
    memcard_set(&c);
    CHECK(settings_set(SET_PASSWORD, PASSWORD_MAKER, fake_now), "setting");
    far_tag(0, 0);
    fake_tag.at125 = true;
    fake_tag.writes_at = 0;
    fake_tag.last_block = 7;
    OK("write look");
    wait(4000);
    OK("write go lf");
}

static bool last_is(uint32_t block, uint32_t data)
{
    return fake_t55_logged && fake_t55_log[fake_t55_logged - 1].block == block &&
           fake_t55_log[fake_t55_logged - 1].data == data;
}

static void until_stand_in(void)
{
    for (uint32_t i = 0; i < 30000 && !last_is(0, TEMP); i++)
        wait(1);
    CHECK(last_is(0, TEMP) && write_busy(), "no stand-in");
}

static bool holds_hid(void)
{
    uint32_t w[HID_WORDS];

    hid_frame(HID_BITS, w);
    return fake_tag.page0[0] == T55_HID_CONFIG && !memcmp(fake_tag.page0 + 1, w, sizeof w);
}

static void ended(const char *what, const char *why)
{
    wait(30000);
    HAS("write", why);
    CHECK(!write_busy() && fake_all_off() && !fake_violations, "%s: %u violations", what, (unsigned)fake_violations);
    if (strstr(say("write"), "Written"))
        CHECK(holds_hid(), "%s: \"Written\", block 0 %08X", what, (unsigned)fake_tag.page0[0]);
}

static void again(const char *what)
{
    OK("write look");
    wait(4000);
    OK("write go lf");
    wait(30000);
    HAS("write", "result complete");
    CHECK((fake_tag.page0[0] & ~0x10u) == T55_HID_CONFIG, "%s: not repaired", what);
}

static void test_lock_failures(void)
{
    /* taken away for good */
    locking();
    until_stand_in();
    wait(40);
    fake_tag.present = false;
    ended("gone", "Not finished. WRITE again repairs it.");
    fake_tag.present = true;
    again("gone");

    /* taken away, back when the undoing is tried */
    locking();
    until_stand_in();
    wait(40);
    fake_tag.present = false;
    wait(5300);
    fake_tag.present = true;
    ended("back", "result ");
    CHECK((fake_tag.page0[0] & ~0x10u) == T55_HID_CONFIG, "back: %08X", (unsigned)fake_tag.page0[0]);

    /* block 7 is not read back */
    locking();
    for (uint32_t i = 0; i < 30000 && write_busy(); i++) {
        wait(1);
        if (fake_tag.page0[7] == 0x19920427u)
            fake_tag.page0[7] = 0x5A5A5A5Au;
    }
    ended("block 7", "Written, but not locked.");

    /* the password bit does not take: three times */
    locking();
    uint32_t tries = 0;
    for (uint32_t i = 0; i < 30000 && write_busy(); i++) {
        wait(1);
        if (fake_tag.page0[0] & 0x10u) {
            fake_tag.page0[0] = TEMP;
            tries++;
        }
    }
    CHECK(tries == 3, "%u tries", tries);
    ended("password bit", "Written, but not locked.");

    /* ended from outside while block 0 is the stand-in */
    static const char *const names[] = {"write stop", "off", "card changed"};
    for (uint32_t how = 0; how < 3; how++) {
        locking();
        until_stand_in();
        int off = fake_offs;
        if (how == 0)
            OK("write stop");
        else if (how == 1)
            OK("off");
        else
        {
            static card_t other;
            memset(&other, 0, sizeof other);
            other.kind = CARD_EM4100;
            other.khz = 125;
            other.periods = 64;
            memcard_set(&other);
        }
        wait(30000);
        CHECK(holds_hid() && !fake_violations && fake_all_off() && !write_busy(), "%s: %08X, %u violations", names[how],
              (unsigned)fake_tag.page0[0], (unsigned)fake_violations);
        CHECK(fake_offs - off == (how == 1), "%s", names[how]);
        if (how != 1)
            HAS("write", "Written, but not locked.");
    }
    settings_set(SET_PASSWORD, PASSWORD_OFF, fake_now);
}

void test_safety(void)
{
    test_triggers();
    test_lock_failures();
}

/* SPDX-License-Identifier: MIT */
/* UI: ERASE, WRITE and the clone guide. */
#include "ui_test.h"

/* ---- WRITE ---- */

/* reads the card that lies there, then leaves a factory blank in its place */
static void read_then_blank(uint32_t block0)
{
    static const uint8_t uid[4] = {0x11, 0x22, 0x33, 0x44};

    fake_classic(16, 0, 4);
    memcpy(fake_card.uid, uid, 4);
    memcpy(fake_card.data, uid, 4);
    fake_card.data[4] = 0x11 ^ 0x22 ^ 0x33 ^ 0x44;
    open_page("card");
    press("READ");
    run_ms(30000);
    CHECK(!reading_active() && shows("11 22 33 44"), "read: %s", out);
    fake_classic(16, 0, 4);
    memset(fake_card.data, 0, 16);
    memcpy(fake_card.data, fake_card.uid, 4);
    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] ^= fake_card.uid[i];
    fake_card.block0 = (uint8_t)block0;
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
}

/* a file that arrives mid-write waits for its end */
static void update_mid_write(void)
{
    unit(true, true, 3900);
    open_page("home");
    read_then_blank(FAKE_ALWAYS);
    press("WRITE");
    run_ms(30000);
    press("OK");
    run_ms(100);
    CHECK(write_busy() && page_is("write"), "writing: %s", out);
    send_file("new_m", 1000);
    CHECK(update_state() == UPDATE_READY, "no file");
    if (write_busy()) {
        CHECK(page_is("write"), "left mid-write: %s", out);
        CHECK(app_update_confirm() && !fake_reboots, "confirmed mid-write");
    }
    run_ms(120000); /* an unanswered question ends by itself */
    CHECK(!write_busy() && page_is("update"), "after: busy %d, state %u, page %s", write_busy(), write_state(), ui_page());
}

/* "Seal this blank?": asked twice, and nothing by itself */
static void seal_pages(void)
{
    static const uint8_t ufuid[16] = {0x7A, 0xFF, 0, 0, 0, 0, 0, 0, 0xBA, 0xFA, 0, 0, 0, 0, 0, 0x08};

    unit(true, true, 3900);
    open_page("home");
    read_then_blank(FAKE_NEVER);
    fake_card.magic = true;
    memcpy(fake_card.config, ufuid, 16);
    press("WRITE");
    run_ms(30000);
    press("WRITE");
    run_ms(30000);
    press("OK");
    run_ms(60000);
    CHECK(shows("Copy complete.") && shows("OK seal"), "offered: %s", out);
    fake_may_seal = true;
    press("OK");
    CHECK(shows("This cannot be undone") && shows("OK seal"), "asks: %s", out);
    shot("write_seal_ask");
    press("OK"); /* at once */
    run_ms(2000);
    CHECK(!fake_seals && shows("This cannot be undone"), "double press: %s", out);
    press("BACK");
    CHECK(!shows("This cannot be undone") && page_is("write") && !fake_seals, "left: %s", out);
    press("OK");
    run_ms(1100);
    press("DOWN"); /* any other key only closes it */
    run_ms(100);
    CHECK(!shows("This cannot be undone") && !fake_seals, "closed: %s", out);
    CHECK(strstr(say("write"), "seal possible"), "status: %s", out);
    CHECK(strstr(say("write seal 11223344"), "cannot be undone") && !fake_seals, "without ok: %s", out);
    CHECK(strstr(say("write seal 11223345 ok"), "not the UID") && !fake_seals, "UID: %s", out);
    press("OK");
    run_ms(1100);
    press("OK");
    run_ms(60000);
    CHECK(fake_seals == 1 && shows("Sealed. It answers no wake-up.") && !shows("OK seal") && fake_all_off() &&
              !fake_violations,
          "sealed: %s", out);
    shot("write_sealed");
    CHECK(strstr(say("write seal 11223344 ok"), "error") && fake_seals == 1, "twice: %s", out);
}

void test_erase_pages(void)
{
    unit(true, true, 3900);
    open_page("home");
    open_page("erase");
    CHECK(shows("Lay the card on and press OK.") && shows("OK look") && fake_all_off(), "idle: %s", out);
    shot("erase_idle");

    fake_classic(16, 0, 4);
    memset(fake_card.data + 64, 0x5A, 16);
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] = 0xFE;
    press("OK");
    run_ms(30000);
    CHECK(shows("Mifare 1K, back") && shows("Stays: block 0") && shows("OK erase") && !fake_writes && fake_all_off(),
          "look: %s", out);
    shot("erase_ready");
    press("OK");
    CHECK(shows("Everything on this card is") && shows("cannot be undone.") && !fake_writes, "sure: %s", out);
    shot("erase_sure");
    press("OK"); /* at once */
    CHECK(shows("cannot be undone.") && !fake_writes, "double press: %s", out);
    run_ms(600);
    press("OK");
    run_ms(60000);
    CHECK(shows("Erased.") && shows("blocks read back empty.") && fake_writes && !fake_violations && fake_all_off(),
          "done: %s", out);
    shot("erase_done");
    uint32_t writes = fake_writes;
    press("BACK");
    CHECK(page_is("home"), "back: %s", out);

    /* BACK on the last question: nothing written */
    memset(fake_card.data + 64, 0x5A, 16);
    open_page("erase");
    press("OK");
    run_ms(30000);
    press("OK");
    press("BACK");
    CHECK(page_is("home") && fake_writes == writes, "left: %s", out);

    /* two chips */
    fake_tag.present = fake_tag.at125 = fake_tag.at134 = fake_tag.t55 = true;
    fake_tag.periods = 32;
    fake_tag.page0[0] = 0x000880E8u;
    fake_tag.page0[1] = 0x11111111u;
    fake_tag.page1[1] = 0xE0158A46u;
    fake_tag.page1[2] = 0x9C32D2A7u;
    fake_tag.last_block = 7;
    open_page("erase");
    press("OK");
    run_ms(30000);
    CHECK(shows("Two chips: 13.56 MHz") && shows("Mifare 1K, back") && shows("OK erase"), "two: %s", out);
    shot("erase_two_hf");
    press("RIGHT");
    CHECK(shows("Two chips: 125 kHz") && shows("T5577, back") && shows("OK erase"), "two, lf: %s", out);
    shot("erase_two_lf");
    press("OK");
    CHECK(shows("Everything on the 125 kHz") && shows("chip is deleted."), "sure: %s", out);
    shot("erase_two_sure");
    press("BACK");
    CHECK(page_is("home") && fake_writes == writes && !fake_lf_writes, "left: %s", out);

    /* LEFT, then OK twice: the 125 kHz chip */
    fake_may_write = true;
    open_page("erase");
    press("OK");
    run_ms(30000);
    press("LEFT");
    press("OK");
    run_ms(600);
    press("OK");
    run_ms(60000);
    CHECK(shows("Erased.") && shows("Blocks 0 to 7 read back equal.") && fake_lf_writes == 8 && fake_writes == writes,
          "lf erased: %s", out);
    press("BACK");
    fake_tag.present = false;
}

void test_write_pages(void)
{
    update_mid_write();
    seal_pages();
    unit(true, true, 3900);
    read_then_blank(FAKE_ONCE);
    press("WRITE");
    CHECK(page_is("write"), "page: %s", out);
    run_ms(30000);
    CHECK(shows("Mifare 1K, back") && shows("UID 04 A1 B2 C3") && shows("UID and data") && shows("OK write") &&
              !fake_writes && fake_all_off(),
          "look: %s", out);
    shot("write_blank");
    press("OK");
    for (int i = 0; i < 4000 && write_state() == WRITE_WRITING; i++) {
        run_ms(10);
        if (i == 30) {
            CHECK(shows("Leave the blank.") && shows("BACK stop"), "writing: %s", out);
            shot("write_busy");
        }
    }
    run_ms(200);
    CHECK(write_state() == WRITE_ASKING && shows("Change the UID to") && shows("11 22 33 44?") && !fake_block0_writes,
          "asks: %s", out);
    shot("write_uid");
    run_ms(600);
    press("OK");
    run_ms(30000);
    CHECK(shows("Copy complete.") && shows("64 of 64 blocks equal, same UID.") && fake_block0_writes == 1 &&
              fake_all_off() && !fake_violations,
          "done: %s", out);
    shot("write_done");
    press("BACK");
    CHECK(page_is("card"), "back: %s", out);

    /* the original itself: a second OK; BACK writes nothing */
    uint32_t writes = fake_writes;
    press("WRITE");
    run_ms(30000);
    CHECK(shows("Is this the original?"), "original: %s", out);
    press("OK");
    CHECK(shows("Press OK again to write.") && write_state() == WRITE_READY && fake_writes == writes, "once: %s", out);
    shot("write_original");
    press("BACK");
    CHECK(page_is("card") && write_state() == WRITE_IDLE && fake_writes == writes, "left: %s", out);

    /* forbidden, in red; no OK */
    unit(true, true, 3900);
    read_then_blank(FAKE_NEVER);
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};
    fake_sector(3, other, NULL, other);
    press("WRITE");
    run_ms(30000);
    CHECK(shows("Sector 3 cannot be opened.") && !shows("OK write"), "forbidden: %s", out);
    shot("write_forbidden");
    press("OK");
    run_ms(2000);
    CHECK(write_state() == WRITE_READY && !fake_writes, "started: %s", out);

    /* a long plan comes in parts, what forbids stays */
    unit(true, true, 3900);
    read_then_blank(FAKE_NEVER);
    card_t *m = memcard_writable();
    memset(m->known + 2 * 8, 0, 2); /* block 8 */
    static const uint8_t final_access[3] = {0xF7, 0x8F, 0x00};
    memcpy(m->data + 16 * 23 + 6, final_access, 3);
    m->data[16 * 31 + 8] ^= 1; /* sector 7: they contradict themselves */
    memcard_edited();
    fake_sector(3, other, NULL, other);
    press("WRITE");
    run_ms(30000);
    CHECK(shows("DOWN more") && shows("Sector 3 cannot be opened."), "long: %s", out);
    shot("write_long_1");
    press("DOWN");
    CHECK(shows("cannot be changed again") && shows("Sector 3 cannot be opened."), "second part: %s", out);
    shot("write_long_2");
    press("UP");
    CHECK(shows("Mifare 1K, back"), "first part: %s", out);

    /* the commands; a key press or command for something else ends it and closes the lock */
    unit(true, true, 3900);
    read_then_blank(FAKE_NEVER);
    CHECK(strstr(say("write go 04A1B2C3"), "error write look first"), "%s", out);
    CHECK(ok_answer(say("write look")), "%s", out);
    run_ms(30000);
    CHECK(page_is("write") && strstr(say("write"), "state ready") && strstr(out, "blank 04A1B2C3") &&
              strstr(out, "start possible") && !fake_writes,
          "%s", out);
    CHECK(strstr(say("write go 04A1B2C4"), "error") && strstr(say("write uid 11223344"), "error"), "%s", out);
    CHECK(ok_answer(say("write go 04a1b2c3")), "%s", out);
    CHECK(strstr(say("detect"), "error busy") && strstr(say("write look"), "error busy"), "%s", out);
    run_ms(30000);
    CHECK(strstr(say("write"), "state asking") && strstr(out, "Change the UID to 11 22 33 44?"), "%s", out);
    CHECK(ok_answer(say("write uid no")), "%s", out);
    run_ms(30000);
    CHECK(strstr(say("write"), "result data only") && !fake_block0_writes && !fake_violations, "%s", out);

    /* on battery and low: not started */
    unit(true, false, 3900);
    read_then_blank(FAKE_NEVER);
    CHECK(ok_answer(say("write look")), "%s", out);
    run_ms(30000);
    fake_mv = 3300;
    wait_s(70);
    CHECK(strstr(say("write go 04A1B2C3"), "error the battery is low") && !fake_writes, "%s", out);

    /* a UL-5: the question after the data, OK takes the card's UID */
    unit(true, true, 3900);
    fake_ntag(NT_UL21, 0);
    open_page("card");
    press("READ");
    run_ms(30000);
    CHECK(!reading_active() && shows("04 11 22 33 44 55 66"), "read: %s", out);
    fake_changeable(NT_MIKRON, FAKE_UL5, 0);
    memcpy(fake_nt_page(36), "\0\0\0\xBD", 4);
    memcpy(fake_nt_page(37), "\4\0\0\xFF", 4);
    memset(fake_nt_page(38), 0, 4);
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    press("WRITE");
    run_ms(30000);
    CHECK(shows("UL-5") && shows("OK write"), "look: %s", out);
    press("OK");
    run_ms(30000);
    CHECK(write_state() == WRITE_ASKING && shows("04 11 22 33 44 55 66?") && shows("only once.") && !fake_nt.uid_writes,
          "asks: %s", out);
    shot("write_uid_once");
    press("OK");
    run_ms(30000);
    CHECK(shows("Copy complete.") && fake_nt.uid_writes == 3 && fake_all_off() && !fake_violations, "done: %s", out);
}

/* ---- the clone guide ---- */

/* the line is the one expected, in two lines that fit, above the card's text */
static void guide(uint32_t step, const char *want)
{
    char line[96], state[48];

    lv_obj_t *l = find(lv_screen_active(), want);
    CHECK(l && !strcmp(lv_label_get_text(l), want), "guide \"%s\": %s", want, say("texts"));
    snprintf(state, sizeof state, "guide step %u page %s\r\n", (unsigned)step, ui_page());
    CHECK(strstr(say("clone"), state), "step %u: %s", (unsigned)step, out);
    if (!l)
        return;
    uint32_t lines = 0;
    for (const char *p = want; *p; lines++) {
        size_t n = strcspn(p, "\n");
        lv_point_t size;
        snprintf(line, sizeof line, "%.*s", (int)n, p);
        lv_text_get_size(&size, line, &font_14, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        CHECK(size.x <= 224, "too wide, %d: %s", (int)size.x, line);
        p += n + (p[n] == '\n');
    }
    lv_area_t a;
    lv_obj_update_layout(lv_screen_active());
    lv_obj_get_coords(l, &a);
    CHECK(lines == 2 && a.y1 >= 24 && a.y2 < 66, "%u lines, %d..%d", (unsigned)lines, (int)a.y1, (int)a.y2);
}

static bool no_guide(void)
{
    return !shows("of 4") && !shows("Another copy") && strstr(say("clone"), "guide off");
}

#define G_LAY    "1 of 4: lay the original on\nand press DETECT."
#define G_HAVE   "1 of 4: press DETECT, or WRITE\nto copy the card in memory."
#define G_LOOK   "1 of 4: looking.\nLeave the original on."
#define G_FOUND  "2 of 4: Mifare 1K\nfound: press READ."
#define G_BUSY   "2 of 4: reading.\nLeave the original on."
#define G_BLANK  "4 of 4: lay the blank on\nand press WRITE."
#define G_OK     "4 of 4: check what is below,\nthen press OK to write."
#define G_NOT    "4 of 4: not onto this one.\nChange it and press WRITE."
#define G_ASK    "4 of 4: answer the question:\nOK or BACK."
#define G_MORE   "Another copy: next blank on,\npress WRITE. BACK ends."
#define G_READ   "3 of 4: read. EDIT to change,\nor blank on and press WRITE."

static void idle(void)
{
    for (int i = 0; i < 30000 && reading_active(); i++)
        run_ms(10);
    run_ms(200);
}

static void clone_read(uint32_t sectors)
{
    fake_classic(sectors, 0, 4);
    press("READ");
    for (int i = 0; i < 6000 && reading_active(); i++)
        run_ms(10);
    run_ms(200);
}

/* the blank in place of the card */
static void blank_on(uint32_t block0)
{
    fake_classic(16, 0, 4);
    memset(fake_card.data, 0, 16);
    memcpy(fake_card.data, fake_card.uid, 4);
    for (uint32_t i = 0; i < 4; i++)
        fake_card.data[4] ^= fake_card.uid[i];
    fake_card.block0 = (uint8_t)block0;
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
}

static void run_write(void)
{
    for (int i = 0; i < 6000 && write_state() == WRITE_WRITING; i++)
        run_ms(10);
    run_ms(200);
}

static void other_uid(void)
{
    static const uint8_t uid[4] = {0x11, 0x22, 0x33, 0x44};

    fake_classic(16, 0, 4);
    memcpy(fake_card.uid, uid, 4);
    memcpy(fake_card.data, uid, 4);
    fake_card.data[4] = 0x11 ^ 0x22 ^ 0x33 ^ 0x44;
}

void test_clone_pages(void)
{
    /* the tile, the key, and no guide from "Read card" */
    unit(true, true, 3900);
    CHECK(no_guide(), "at the start: %s", out);
    press("OK"); /* Read card */
    CHECK(page_is("card") && no_guide(), "read card: %s", say("texts"));
    press("BACK");
    press("RIGHT");
    press("OK");
    CHECK(page_is("card"), "tile: %s", ui_page());
    guide(1, G_LAY);
    shot("clone_1");
    press("WRITE");
    CHECK(page_is("card") && shows("no card in memory"), "nothing to write: %s", out);
    press("BACK");
    CHECK(page_is("home") && focused_tile() == 1 && no_guide(), "BACK ends: %s", ui_page());
    press("WRITE");
    CHECK(page_is("card"), "key: %s", ui_page());
    guide(1, G_LAY);
    press("BACK");
    press("LEFT");
    press("OK");
    CHECK(page_is("card") && no_guide(), "read card afterwards: %s", say("texts"));

    /* a whole copy, a UID asked about and taken, then a second one with no */
    unit(true, true, 3900);
    open_page("clone");
    other_uid();
    press("DETECT");
    CHECK(page_is("detect") && reading_active(), "looking: %s", ui_page());
    guide(1, G_LOOK);
    press("BACK"); /* cancels, and stays */
    idle();
    guide(1, G_LAY);
    press("DETECT");
    idle();
    CHECK(page_is("detect"), "found: %s", ui_page());
    guide(2, G_FOUND);
    shot("clone_found");
    press("BACK");
    CHECK(page_is("card"), "to the card page: %s", ui_page());
    guide(2, G_FOUND);
    shot("clone_2");
    press("BACK"); /* one step */
    guide(1, G_LAY);
    press("DETECT");
    idle();
    press("READ"); /* on the list */
    CHECK(page_is("card") && reading_active(), "reading: %s", ui_page());
    guide(2, G_BUSY);
    idle();
    guide(3, G_READ);
    CHECK(shows("UID 11 22 33 44") && shows("Keys known"), "the data stays: %s", out);
    shot("clone_3");
    press("EDIT");
    CHECK(page_is("edit"), "edit: %s", ui_page());
    press("BACK");
    guide(3, G_READ);
    blank_on(FAKE_ONCE);
    press("WRITE");
    CHECK(page_is("write"), "write: %s", ui_page());
    guide(4, "4 of 4: looking at the blank.\nLeave it there.");
    run_ms(30000);
    CHECK(!fake_writes, "nothing before OK");
    guide(4, G_OK);
    shot("clone_4");
    press("BACK"); /* to the card page, the guide on */
    CHECK(page_is("card") && !fake_writes, "BACK: %s", ui_page());
    guide(3, G_READ);
    press("WRITE");
    run_ms(30000);
    press("OK");
    CHECK(write_state() == WRITE_WRITING, "writing");
    guide(4, "4 of 4: writing.\nLeave the blank on.");
    run_write();
    CHECK(write_state() == WRITE_ASKING && !fake_block0_writes, "asks: %s", say("texts"));
    guide(4, G_ASK);
    shot("clone_ask");
    run_ms(5000);
    CHECK(write_state() == WRITE_ASKING && !fake_block0_writes, "not answered by itself");
    press("OK");
    run_ms(30000);
    CHECK(fake_block0_writes == 1 && shows("Copy complete."), "done: %s", out);
    guide(4, G_MORE);
    shot("clone_done");
    blank_on(FAKE_ONCE);
    press("WRITE");
    run_ms(30000);
    guide(4, G_OK);
    press("OK");
    run_write();
    guide(4, G_ASK);
    press("BACK"); /* no */
    run_ms(30000);
    CHECK(fake_block0_writes == 1 && write_result() == WRITE_DATA_ONLY, "kept: %s", say("texts"));
    guide(4, G_MORE);
    press("BACK");
    guide(3, G_READ);
    press("BACK"); /* back a step each: found, nothing, the menu */
    guide(2, G_FOUND);
    press("BACK");
    guide(1, G_HAVE);
    press("BACK");
    CHECK(page_is("home") && no_guide(), "ended: %s", ui_page());

    /* a card already in memory; the original as the blank still asks twice */
    press("WRITE");
    guide(1, G_HAVE);
    shot("clone_have");
    other_uid();
    fake_may_write = true;
    press("WRITE");
    CHECK(page_is("write"), "copy from memory: %s", say("texts"));
    run_ms(30000);
    guide(4, G_OK);
    press("OK");
    CHECK(shows("Press OK again to write.") && write_state() == WRITE_READY, "once: %s", out);
    press("BACK");
    guide(1, G_HAVE);
    press("EDIT");
    CHECK(page_is("edit"), "edit: %s", ui_page());
    press("BACK");
    guide(1, G_HAVE);

    /* READ at the first step skips the detect; back goes to the first */
    unit(true, true, 3900);
    open_page("clone");
    other_uid();
    press("READ");
    CHECK(reading_active(), "reading");
    guide(2, G_BUSY);
    idle();
    guide(3, G_READ);
    press("BACK");
    guide(1, G_HAVE);

    /* two cards: one is picked */
    unit(true, true, 3900);
    open_page("clone");
    other_uid();
    fake_others[0] = (fake_other_t){.present = true, .uid = {9, 8, 7, 6}, .uid_len = 4, .atqa = {4, 0}, .sak = 8};
    press("DETECT");
    idle();
    guide(2, "2 of 4: 2 found. Mark one\nand press READ.");
    press("BACK");
    guide(2, "2 of 4: 2 found: press READ,\nor DETECT to pick one.");
    press("BACK");
    guide(1, G_LAY);
    fake_others[0].present = false;

    /* a detect from before the guide does not count, and one that finds nothing */
    unit(true, true, 3900);
    other_uid();
    press("DETECT"); /* on the menu */
    idle();
    CHECK(page_is("detect") && no_guide(), "no guide: %s", say("texts"));
    press("BACK");
    press("BACK");
    open_page("clone");
    guide(1, G_LAY);
    fake_card.present = false;
    press("DETECT");
    idle();
    guide(1, G_LAY);
    CHECK(page_is("detect"), "nothing: %s", ui_page());

    /* forbidden on the write page */
    unit(true, true, 3900);
    open_page("clone");
    other_uid();
    press("READ");
    idle();
    blank_on(FAKE_NEVER);
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};
    fake_sector(3, other, NULL, other);
    press("WRITE");
    run_ms(30000);
    CHECK(shows("Sector 3 cannot be opened."), "red: %s", out);
    guide(4, G_NOT);
    shot("clone_forbidden");
    press("OK");
    run_ms(1000);
    CHECK(!fake_writes && write_state() == WRITE_READY, "nothing written");
    fake_card.present = false;
    press("WRITE");
    run_ms(30000);
    CHECK(write_state() == WRITE_DONE && write_result() == WRITE_NONE, "no blank: %s", say("texts"));
    guide(4, G_BLANK);

    /* an incomplete read, and the longest summaries */
    unit(true, true, 3900);
    open_page("clone");
    fake_classic(16, 0, 4);
    fake_sector(2, other, NULL, other);
    fake_sector(3, other, NULL, other);
    press("READ");
    for (int i = 0; i < 12000 && reading_active(); i++)
        run_ms(10);
    run_ms(200);
    guide(3, "3 of 4: 2 sectors missing.\nREAD again, or WRITE a blank.");
    shot("clone_missing");
    clone_read(40);
    guide(3, G_READ);
    fake_classic(40, 0, 4);
    for (uint32_t i = 0; i < 40; i++)
        fake_sector(i, other, NULL, other);
    press("READ");
    for (int i = 0; i < 30000 && reading_active(); i++)
        run_ms(10);
    run_ms(200);
    guide(3, "3 of 4: 40 sectors missing.\nREAD again, or WRITE a blank.");

    /* a changed card: the question stands alone */
    press("EDIT");
    press("OK");
    press("UP");
    press("OK");
    press("BACK");
    CHECK(page_is("card") && memcard_changed(), "changed: %s", say("texts"));
    press("READ");
    CHECK(shows("Read another one?") && !shows("of 4"), "asks: %s", out);
    press("BACK");
    CHECK(shows("40 sectors missing"), "kept: %s", say("texts"));
}

/* ---- onto a phone or wristband ---- */

/* what lies there after step 2: the UID, factory keys, block 0 its own */
static void phone_there(void)
{
    static const uint8_t uid[4] = {0x11, 0x22, 0x33, 0x44};

    fake_classic(16, 0, 4);
    memcpy(fake_card.uid, uid, 4);
    memcpy(fake_card.data, uid, 4);
    fake_card.data[4] = 0x11 ^ 0x22 ^ 0x33 ^ 0x44;
    fake_card.block0 = FAKE_NEVER;
    fake_may_write = true;
    memset(fake_plan, 0xFF, sizeof fake_plan);
    fake_plan[0] = 0xFE;
}

void test_phone_pages(void)
{
    unit(true, true, 3900);
    open_page("home");
    read_then_blank(FAKE_ALWAYS);
    press("OK");
    CHECK(page_is("card_menu") && shows("To phone/wristband"), "menu: %s", out);
    press("DOWN");
    press("DOWN");
    press("OK");
    CHECK(page_is("phone") && shows("three steps") && shows("Not tried with any phone.") && shows("OK start"), "%s", out);
    shot("phone");
    press("BACK");
    CHECK(page_is("card"), "back: %s", out);

    /* step 1 */
    open_page("phone");
    press("OK");
    CHECK(page_is("phone_card") && shows("Lay a spare changeable card") && fake_all_off(), "%s", out);
    shot("phone_card");
    press("BACK");
    CHECK(page_is("phone"), "back: %s", out);
    press("OK");
    press("OK");
    press("BACK"); /* while looking */
    CHECK(page_is("phone") && fake_all_off() && !fake_writes, "%s", out);
    press("OK");
    press("OK");
    run_ms(30000);
    CHECK(shows("Will be wiped") && shows("OK write") && !fake_writes, "ready: %s", out);
    shot("phone_card_ready");
    press("OK");
    run_ms(30000);
    CHECK(shows("Change the UID to") && shows("OK change UID"), "ask: %s", out);
    shot("phone_card_ask");
    press("OK");
    run_ms(30000);
    CHECK(shows("The card is ready.") && shows("OK next") && !fake_violations && fake_all_off(), "done: %s", out);
    shot("phone_card_done");

    /* step 2 */
    press("OK");
    CHECK(page_is("phone_add") && shows("wallet") && shows("standard") && shows("depends on the phone."), "%s", out);
    shot("phone_add");
    press("BACK");
    CHECK(page_is("phone_card") && shows("Lay a spare changeable card"), "back: %s", out);
    open_page("phone_add");
    press("OK");

    /* step 3 */
    CHECK(page_is("phone_write") && shows("Phone: screen on"), "%s", out);
    shot("phone_write");
    press("BACK");
    CHECK(page_is("phone_add"), "back: %s", out);
    press("OK");
    phone_there();
    uint32_t writes = fake_writes, b0 = fake_block0_writes;
    press("OK");
    run_ms(30000);
    CHECK(shows("63 blocks to write") && shows("OK write") && fake_writes == writes, "ready: %s", out);
    shot("phone_write_ready");
    press("OK");
    CHECK(shows("If this is the original card") && shows("OK again writes.") && fake_writes == writes, "sure: %s", out);
    shot("phone_write_sure");
    press("BACK");
    CHECK(page_is("phone_add") && fake_writes == writes && fake_all_off(), "%s", out);
    press("OK");
    press("OK");
    run_ms(30000);
    press("OK");
    press("OK"); /* at once */
    CHECK(shows("OK again writes.") && fake_writes == writes, "double press: %s", out);
    run_ms(600);
    press("OK");
    press("BACK"); /* while writing: stops */
    run_ms(30000);
    CHECK(page_is("phone_write") && shows("Stopped") && shows("OK look again"), "stopped: %s", out);
    press("OK");
    run_ms(30000);
    press("OK");
    run_ms(600);
    press("OK");
    run_ms(60000);
    CHECK(shows("Written.") && shows("63 of 63") && shows("OK done"), "done: %s", out);
    CHECK(fake_block0_writes == b0 && !fake_violations && fake_all_off(), "block 0");
    shot("phone_write_done");
    press("OK");
    CHECK(page_is("card"), "%s", out);

    /* a phone whose keys have changed */
    static const uint8_t other[6] = {1, 2, 3, 4, 5, 7};
    phone_there();
    fake_sector(5, other, NULL, other);
    writes = fake_writes;
    open_page("phone_write");
    press("OK");
    run_ms(30000);
    CHECK(shows("Sector 5 refused the keys.") && shows("Nothing was changed.") && !shows("OK write"), "%s", out);
    shot("phone_write_refused");
    press("OK");
    CHECK(fake_writes == writes, "written");
    press("BACK");

    /* by command */
    CHECK(ok_answer(say("phone start")) && page_is("phone"), "%s", out);
    CHECK(strstr(say("phone"), "card can be copied"), "%s", out);
    phone_there();
    CHECK(ok_answer(say("phone write")) && page_is("phone_write"), "%s", out);
    run_ms(30000);
    CHECK(strstr(say("write"), "63 blocks to write"), "%s", out);
    CHECK(!ok_answer(say("write go 11223344")) && strstr(out, "data from memory back"), "%s", out);
    CHECK(ok_answer(say("write go 11223344")), "%s", out);
    run_ms(60000);
    CHECK(strstr(say("write"), "result complete"), "%s", out);
    CHECK(ok_answer(say("phone add")) && page_is("phone_add"), "%s", out);
    CHECK(!ok_answer(say("phone nothing")), "%s", out);
    CHECK(ok_answer(say("phone card")) && page_is("phone_card"), "%s", out);
    CHECK(ok_answer(say("write stop")) && fake_all_off(), "%s", out);

    /* a card that cannot */
    open_page("card");
    press("EDIT");
    open_page("home");
    unit(true, true, 3900);
    open_page("phone");
    CHECK(shows("Only Mifare Classic") && !shows("OK start"), "%s", out);
    shot("phone_no");
    press("OK");
    CHECK(page_is("phone"), "%s", out);
}

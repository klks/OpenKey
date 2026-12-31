/* SPDX-License-Identifier: MIT */
/* UI: acting as a tag, HID and FDX-B. */
#include "ui_test.h"

#include "capture.h"
#include "capture_save.h"
#include "crypto1.h"
#include "fake_rf_int.h"
#include "sim_save.h"

/* ---- acting as a tag ---- */

static void one_login(uint8_t block)
{
    uint8_t nt[4];

    CHECK(capture_after_select((const uint8_t[]){0x60, block}, 2, nt) == CAPTURE_NONCE, "a login");
    capture_reader_answer((const uint8_t[CAPTURE_ANSWER]){1, 2, 3, 4, 5, 6, 7, 8});
}

static void capturing(void)
{
    press("OK");
    run_ms(100);
    CHECK(sim_busy() && capture_active() && shows("Hold the unit to the reader."), "%s", out);
}

static bool in_captured(const char *part)
{
    static char text[512];
    static FIL f;
    UINT n = 0;
    bool ok = volume_mount() && f_open(&f, CAPTURE_FILE, FA_READ) == FR_OK && f_read(&f, text, sizeof text - 1, &n) == FR_OK;

    text[n] = 0;
    volume_unmount();
    return ok && strstr(text, part);
}

/* Capture keys: it ends by itself, or its page is left */
static void test_capture_page(void)
{
    unit(true, false, 3900);
    fake_card_mode = true;
    open_page("capture");
    run_ms(100);
    capturing();
    one_login(0x04);
    wait_s(306); /* and the save */
    CHECK(!sim_busy() && !shows("Hold the unit") && shows("Ended after 5 minutes.") && shows("1 logins.") &&
              shows("Saved logs/captured.txt") && shows("OK start"),
          "5 minutes: %s", out);
    shot("capture_ended");

    capturing();
    CHECK(!shows("Ended after"), "%s", out);
    one_login(0x08);
    open_page("about");
    CHECK(!sim_busy() && !capture_active(), "leaving the page ends it");
    run_ms(6000);
    CHECK(!capture_save_busy() && in_captured("DEADBEEF 08 A "), "and saves");
    open_page("capture");
    CHECK(shows("Act as a card") && shows("1 logins.") && shows("Saved logs/captured.txt"), "%s", out);

    fake_chip_missing[0] = true;
    press("OK");
    run_ms(300);
    CHECK(!capture_active() && shows("! The reader does not answer.") && shows("OK start"), "no chip: %s", out);
    shot("capture_no_chip");
    fake_chip_missing[0] = false;
    fake_card_mode = false;
    press("OK");
    run_ms(300);
    CHECK(!capture_active() && shows("! Needs a reader chip with card mode."), "no card mode: %s", out);
    fake_card_mode = true;

    /* an update arrives: saved once it is there, or given up */
    unit(true, true, 3900);
    fake_card_mode = true;
    open_page("capture");
    run_ms(100);
    capturing();
    one_login(0x04);
    send_file("new_m", 2);
    run_ms(5000);
    CHECK(page_is("update") && !capture_active() && capture_save_busy() && app_medium_present(), "waits for the update: %s", ui_page());
    wait_s(20);
    CHECK(!capture_save_busy() && capture_save_text() && !strcmp(TX(capture_save_text()), "Saved " CAPTURE_FILE), "then saved");

    unit(false, false, 3900);
    fake_card_mode = true;
    open_page("capture");
    run_ms(100);
    capturing();
    one_login(0x04);
    press("BACK");
    CHECK(page_is("capture") && shows("1 logins.") && shows("Not saved: no drive"), "no drive: %s", out);
}

static void sim_off(const char *what)
{
    CHECK(!sim_busy() && !fake_sim.on && fake_all_off(), "still sending after %s", what);
}

/* a reader of the simulated card 01 02 03 04 with the keys FF.. ; its parity bits are not looked at */
static uint32_t to_sim(const uint8_t *data, uint32_t n, uint8_t bits, bool crc)
{
    fake_cm_sent_n = 0;
    fake_cm_frame(now_us() + 150, data, n, bits, crc);
    for (uint32_t i = 0; i < 25; i++)
        fake_cm_run(100);
    while (fake_cm_sending())
        fake_cm_run(100);
    return fake_cm_sent_n ? fake_cm_sent[0].n : 0;
}

static uint32_t secretly(crypto1_t *c, const uint8_t *data, uint32_t n)
{
    uint8_t f[18];

    for (uint32_t i = 0; i < n; i++)
        f[i] = data[i] ^ crypto1_byte(c, 0, false);
    return to_sim(f, n, 0, false);
}

static bool acked(crypto1_t *c)
{
    uint8_t v = 0;

    for (uint32_t i = 0; i < 4; i++)
        v |= (uint8_t)(((uint32_t)fake_cm_air[0] >> i & 1u) ^ crypto1_bit(c, 0, false)) << i;
    return v == 0xA;
}

static bool reader_writes(uint32_t block, uint8_t fill)
{
    static const uint8_t uid[] = {1, 2, 3, 4}, key[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t f[18] = {0x93, 0x70, 1, 2, 3, 4, 4};
    crypto1_t c;

    if (!to_sim((const uint8_t[]){0x52}, 1, 7, false) || !to_sim((const uint8_t[]){0x93, 0x20}, 2, 0, false) || !to_sim(f, 7, 0, true) ||
        to_sim((const uint8_t[]){0x60, (uint8_t)block}, 2, 0, true) != 4)
        return false;
    uint32_t nt = 0;
    for (uint32_t i = 0; i < 4; i++)
        nt = nt << 8 | fake_cm_air[i];
    crypto1_init(&c, key);
    for (uint32_t i = 0; i < 4; i++)
        crypto1_byte(&c, (uint8_t)(uid[i] ^ nt >> (24 - 8 * i)), false);
    uint32_t ar = prng_next(nt, 64);
    for (uint32_t i = 0; i < 8; i++)
        f[i] = i < 4 ? (uint8_t)(i ^ crypto1_byte(&c, (uint8_t)i, false)) : (uint8_t)(ar >> (56 - 8 * i) ^ crypto1_byte(&c, 0, false));
    if (!to_sim(f, 8, 0, false))
        return false;
    for (uint32_t i = 0; i < 4; i++)
        crypto1_byte(&c, 0, false);
    f[0] = 0xA0, f[1] = (uint8_t)block;
    for (uint32_t n = 2; n <= 16; n += 14) {
        if (n == 16)
            memset(f, fill, n);
        uint16_t crc = iso_crc_a(f, n);
        f[n] = (uint8_t)crc, f[n + 1] = (uint8_t)(crc >> 8);
        if (!secretly(&c, f, n + 2) || !acked(&c))
            return false;
    }
    return true;
}

void test_sim_pages(void)
{
    unit(true, false, 3900);
    open_page("home");
    press("SIMULATE");
    CHECK(page_is("simulate") && shows("Read a card first"), "%s", out);
    shot("simulate_none");
    press("OK");
    press("RIGHT");
    CHECK(!fake_sim.starts, "started without a card");
    press("EDIT");
    CHECK(page_is("edit") && shows("New card") && shows("FDX-B"), "%s", out);
    say("edit new em4100");
    say("edit id 1234567890");
    say("open card");
    run_ms(200);
    press("SIMULATE");
    CHECK(page_is("simulate") && shows("ID 12 34 56 78 90") && shows("Decimal 0878082192") && shows("< 125 kHz >") &&
              shows("64 periods per bit") && shows("OK start"), "%s", out);
    shot("simulate_em");
    wait_s(20);
    CHECK(!fake_sim.starts, "started by itself");
    press("RIGHT");
    CHECK(shows("< 175 kHz >"), "%s", out);
    press("LEFT");
    press("LEFT");
    CHECK(shows("< 500 kHz >"), "around: %s", out);
    press("RIGHT");

    press("OK");
    CHECK(sim_busy() && fake_sim.on && shows("Sending") && shows("12 34 56 78 90") && shows("0:00") &&
              shows("OK stop") && !shows("EDIT"), "%s", out);
    press("EDIT");
    CHECK(page_is("simulate") && sim_busy(), "EDIT while sending");
    wait_s(65);
    CHECK(shows("1:05"), "time: %s", out);
    shot("simulate_sending");
    press("RIGHT");
    CHECK(!sim_busy() && shows("< 175 kHz >"), "a carrier key stops first: %s", out);
    sim_off("RIGHT");
    press("SIMULATE");
    CHECK(sim_busy() && fake_sim.khz == 175, "SIMULATE starts: %u", (unsigned)fake_sim.khz);
    press("SIMULATE");
    sim_off("SIMULATE again");
    press("OK");
    press("BACK");
    CHECK(page_is("simulate"), "BACK stops first");
    sim_off("BACK");
    press("BACK");
    CHECK(page_is("card"), "then leaves: %s", ui_page());

    open_page("home");
    press("SIMULATE");
    press("OK");
    CHECK(sim_busy(), "start");
    open_page("about");
    sim_off("another page by command");
    open_page("simulate");
    CHECK(!sim_busy() && shows("OK start"), "nothing on opening: %s", out);
    press("BACK");
    CHECK(page_is("about") || page_is("home"), "BACK: %s", ui_page());

    /* neither dims nor switches off, and ends by itself */
    open_page("simulate");
    press("OK");
    wait_s(290);
    CHECK(sim_busy() && !fake_offs && !strstr(say("info"), "screen dim"), "dimmed or ended: %s", out);
    wait_s(15);
    CHECK(shows("Ended after 5 minutes.") && shows("OK start"), "%s", out);
    sim_off("5 minutes");
    shot("simulate_ended");
    press("OK");
    CHECK(sim_busy() && !shows("Ended"), "again: %s", out);
    press("OK");

    /* every error by command */
    press("OK");
    say("off");
    run_ms(20);
    sim_off("switching off");

    unit(true, true, 3900);
    say("edit new em4100");
    say("edit periods 16");
    open_page("simulate");
    press("RIGHT");
    press("OK");
    CHECK(shows("Too fast for this carrier.") && !fake_sim.starts, "%s", out);
    shot("simulate_fast");

    unit(true, true, 3900);
    say("edit new nsc");
    say("edit id 1234567890");
    open_page("simulate");
    CHECK(shows("NSC") && shows("ID 12 34 56 78 90") && shows("13.56 MHz") && shows("Not tested on a real reader."),
          "%s", out);
    shot("simulate_nsc");
    press("LEFT");
    press("OK");
    run_ms(100);
    CHECK(sim_busy() && fake_sim.on && fake_sim.nsc && shows("Sending NSC") && shows("Not tested"), "%s", out);
    shot("simulate_nsc_sending");
    press("BACK");
    CHECK(page_is("simulate"), "BACK stops first");
    sim_off("BACK, NSC");

    fake_chip_missing[0] = true;
    press("OK");
    run_ms(100);
    CHECK(!sim_busy() && !fake_sim.on && shows("The reader does not answer."), "%s", out);
    fake_chip_missing[0] = false;

    unit(true, true, 3900);
    say("edit new 1k");
    open_page("simulate");
    CHECK(shows("Needs a reader chip with card mode."), "%s", out);
    shot("simulate_13");

    /* reader 1 with card mode: found when the page opens */
    unit(true, true, 3900);
    fake_card_mode = true;
    say("edit new 1k");
    open_page("simulate");
    CHECK(shows("Mifare Classic 1K") && shows("UID 01 02 03 04") && shows("ATQA 04 00  SAK 08") && shows("13.56 MHz") &&
              shows("a reader may write.") && !shows("sectors known") && !shows("Up to the selection") && shows("OK start"),
          "%s", out);
    CHECK(fake_all_off(), "the look at the chip left it on");
    shot("simulate_14a");
    static const struct { uint8_t type, lost; const char *name, *sectors, *shot; } mfc[] = {
        {MFC_1K, 2, "Mifare Classic 1K", "14 of 16 sectors known.", "simulate_1k_part"},
        {MFC_4K, 3, "Mifare Classic 4K", "37 of 40 sectors known.", "simulate_4k"},
        {MFC_18, 1, "Mifare Classic 1K, 18 sectors", "17 of 18 sectors known.", "simulate_18"}};
    for (uint32_t i = 0; i < sizeof mfc / sizeof mfc[0]; i++) {
        card_t *k = memcard_writable();
        k->type = mfc[i].type;
        memset(k->known, 0xFF, sizeof k->known);
        for (uint32_t s = 0; s < mfc[i].lost; s++) /* a byte of these sectors */
            k->known[(5 + 4 * s) * 2] = 0xFE;
        memcard_edited();
        run_ms(100);
        CHECK(shows(mfc[i].name) && shows("a reader may write.") && shows(mfc[i].sectors), "%s", out);
        shot(mfc[i].shot);
    }
    say("edit new 1k ok");
    memset(memcard_writable()->found, 0, sizeof memcard()->found); /* no key */
    memcard_edited();
    open_page("simulate");
    CHECK(shows("Mifare Classic 1K") && shows("Up to the selection only.") && !shows("Sectors") && !shows("sectors"), "%s", out);
    shot("simulate_1k_no_key");
    say("edit new 1k ok");
    open_page("simulate");
    press("OK");
    run_ms(50);
    CHECK(sim_card_mode() && fake_cm_ticking(), "not answering");
    static const uint8_t sel[] = {0x93, 0x70, 0x01, 0x02, 0x03, 0x04, 0x04};
    uint64_t at = (uint64_t)fake_now * 1000u;
    fake_cm_frame(at + 100, (const uint8_t[]){0x52}, 1, 7, false);
    fake_cm_frame(at + 600, (const uint8_t[]){0x93, 0x20}, 2, 0, false);
    fake_cm_frame(at + 1500, sel, sizeof sel, 0, true);
    fake_cm_run(3000);
    wait_s(12);
    CHECK(shows("Sending Mifare Classic 1K") && shows("01 02 03 04") && shows("0:12") && shows("Selected: 1") &&
              shows("Logins: 0") && shows("Reads: 0") && shows("OK stop"),
          "%s", out);
    shot("simulate_14a_sending");
    CHECK(reader_writes(4, 0x11) && reader_writes(5, 0x22) && reader_writes(4, 0x33), "a reader writes");
    run_ms(600);
    CHECK(shows("Written: 3") && shows("Logins: 3") && !shows("aved") && sim_busy(), "%s", out);
    run_ms(6000);
    CHECK(shows("Written: 3  Saved:") && shows("1K 01020304 sim") && sim_busy(), "%s", out);
    shot("simulate_written");
    CHECK(reader_writes(5, 0x23), "a reader writes");
    press("BACK");
    CHECK(page_is("simulate") && !sim_busy() && !fake_cm_ticking() && fake_all_off(), "BACK stops first");
    CHECK(shows("Reader changed 2 blocks.") && !shows("Sectors served"), "%s", out);
    memcard_writable()->data[80 + 15] -= 1; /* 22 */
    run_ms(6000);
    CHECK(shows("Reader changed 2 blocks.") && shows("Saved:") && shows("1K 01020304 sim") && !shows("Not saved"), "%s", out);
    CHECK(memcard()->data[64] == 0x33 && memcard()->data[80 + 15] == 0x22, "the card in memory");
    shot("simulate_changed");
    press("OK");
    run_ms(50);
    CHECK(sim_busy() && !shows("Reader changed"), "again: %s", out);
    CHECK(reader_writes(6, 1), "a reader writes");
    wait_s(301);
    CHECK(!sim_busy() && shows("Ended after 5 minutes.") && shows("Reader changed 1 block."), "%s", out);
    shot("simulate_changed_ended");

    /* a wide name, cut; the page left right after a WRITE; the original again: a newer copy */
    CHECK(!cards_save("WWWWMMMMWWWWMMMMWWWWMMMM"), "save");
    run_ms(6000);
    CHECK(!cards_error() && !cards_busy(), "saved");
    open_page("simulate");
    press("OK");
    run_ms(50);
    CHECK(reader_writes(6, 2), "a reader writes");
    open_page("saved");
    CHECK(!sim_busy() && sim_save_last(), "leaving the page saves");
    run_ms(6000);
    CHECK(cards_file() && !strcmp(TX(cards_file()), "WWWWMMMMWWWWMMMMWWWW sim.nfc") && !cards_unsaved() && shows("sim"), "%s", out);
    open_page("simulate");
    wait_s(1);
    CHECK(!shows("copy exists"), "from the copy: %s", out);
    press("OK");
    run_ms(50);
    CHECK(reader_writes(6, 3), "a reader writes");
    run_ms(6000);
    CHECK(shows("Saved:") && shows("WWWWMMMMWWWWMMMMWWWW sim"), "%s", out);
    shot("simulate_saved_wide");
    press("OK");
    CHECK(!cards_load("WWWWMMMMWWWWMMMMWWWWMMMM.nfc"), "load");
    run_ms(6000);
    CHECK(shows("A newer copy exists:") && shows("WWWWMMMMWWWWMMMMWWWW sim") && shows("OK start") && !cards_busy(), "%s", out);
    shot("simulate_newer");
    press("OK");
    run_ms(50);
    CHECK(sim_busy() && !shows("newer copy"), "it does not stop a start: %s", out);
    press("OK");
    wait_s(1);
    CHECK(shows("A newer copy exists:"), "%s", out);

    /* by command from this page: leaving it does not end the capture */
    CHECK(ok_answer(say("capture start")), "%s", out);
    run_ms(50);
    CHECK(page_is("capture") && capture_active() && sim_busy() && fake_cm_ticking(), "capture: %s", ui_page());
    CHECK(ok_answer(say("capture stop")), "%s", out);
    CHECK(!sim_busy() && !capture_active(), "capture stops");
    open_page("simulate");
    CHECK(ok_answer(say("simulate start")), "%s", out);
    run_ms(50);
    CHECK(strstr(say("capture start"), "error busy") && page_is("simulate") && sim_busy() && !capture_active(), "refused: %s", out);
    CHECK(ok_answer(say("simulate stop")), "%s", out);
    open_page("home");
    say("edit new 1k ok");
    CHECK(!cards_suggest(), "suggest");
    run_ms(3000);
    CHECK(cards_op() == CARDS_SUGGEST && !cards_busy(), "looked with the page closed");

    /* it cannot be saved */
    unit(false, false, 3900);
    fake_card_mode = true;
    say("edit new 1k");
    open_page("simulate");
    press("OK");
    run_ms(50);
    CHECK(reader_writes(4, 0x11), "a reader writes");
    wait_s(2);
    CHECK(shows("Written: 1  Not saved:") && shows("no drive.") && sim_busy(), "%s", out);
    shot("simulate_not_saved");
    press("BACK");
    CHECK(shows("Reader changed 1 block.") && shows("Not saved:") && shows("no drive."), "%s", out);
    unit(true, true, 3900);
    fake_card_mode = true;
    say("edit new 1k");
    open_page("simulate");
    run_ms(100);

    /* a 7-byte UID takes no spaces */
    memcard_writable()->id.uid_len = 7;
    memcpy(memcard_writable()->id.uid, (const uint8_t[]){0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, 7);
    press("OK");
    run_ms(50);
    CHECK(shows("04112233445566"), "%s", out);
    press("OK");

    /* an NTAG213: its pages are served */
    unit(true, true, 3900);
    fake_card_mode = true;
    say("edit new 1k");
    card_t *c = memcard_writable();
    c->kind = CARD_ULTRALIGHT;
    c->id.uid_len = 7;
    memcpy(c->id.uid, (const uint8_t[]){0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}, 7);
    c->id.atqa[0] = 0x44;
    c->id.sak = 0;
    c->nt.type = NT_213;
    c->nt.pages = 45;
    memset(c->known, 0, sizeof c->known);
    for (uint32_t i = 0; i < 43 * 4; i++) /* all but password and PACK */
        c->known[i / 8] |= (uint8_t)(1u << (i % 8));
    memcard_new();
    open_page("simulate");
    CHECK(shows("NTAG213") && shows("ATQA 44 00  SAK 00") && shows("Pages served,") && shows("a reader may write.") && !shows("read only") &&
              shows("43 of 45 pages known.") && !shows("Up to the selection only.") && shows("Antenna on the back."),
          "%s", out);
    shot("simulate_nt");
    press("OK");
    run_ms(50);
    static const uint8_t sel1[] = {0x93, 0x70, 0x88, 0x04, 0x11, 0x22, 0xBF}, sel2[] = {0x95, 0x70, 0x33, 0x44, 0x55, 0x66, 0x44};
    at = (uint64_t)fake_now * 1000u;
    fake_cm_frame(at + 100, (const uint8_t[]){0x52}, 1, 7, false);
    fake_cm_frame(at + 600, (const uint8_t[]){0x93, 0x20}, 2, 0, false);
    fake_cm_frame(at + 1500, sel1, sizeof sel1, 0, true);
    fake_cm_frame(at + 2200, (const uint8_t[]){0x95, 0x20}, 2, 0, false);
    fake_cm_frame(at + 3100, sel2, sizeof sel2, 0, true);
    fake_cm_frame(at + 4000, (const uint8_t[]){0x30, 0x04}, 2, 0, true);
    fake_cm_frame(at + 8000, (const uint8_t[]){0x3A, 0x00, 0x2C}, 3, 0, true);
    fake_cm_run(40000);
    wait_s(12);
    CHECK(shows("Sending NTAG213") && shows("04112233445566") && shows("0:12") && shows("Selected: 1") &&
              shows("Reads: 2") && shows("OK stop"),
          "%s", out);
    shot("simulate_nt_sending");
    press("BACK");
    press("OK");
    wait_s(301);
    CHECK(!sim_busy() && shows("Ended after 5 minutes.") && shows("43 of 45 pages known."), "%s", out);
    shot("simulate_nt_ended");
    memset(c->known, 0xFF, 45 * 4 / 8 + 1);
    memcard_edited();
    run_ms(100);
    CHECK(shows("a reader may write.") && !shows("pages known"), "all known: %s", out);
    memset(c->data + 8, 0, 8); /* no lock bits */
    memset(c->data + 160, 0, 4);
    c->data[41 * 4 + 3] = 0xFF; /* no password */
    memcard_edited();
    press("OK");
    run_ms(50);
    CHECK(shows("Written: 0") && !shows("aved"), "%s", out);
    at = (uint64_t)fake_now * 1000u;
    fake_cm_frame(at + 100, (const uint8_t[]){0x52}, 1, 7, false);
    fake_cm_frame(at + 600, (const uint8_t[]){0x93, 0x20}, 2, 0, false);
    fake_cm_frame(at + 1500, sel1, sizeof sel1, 0, true);
    fake_cm_frame(at + 2200, (const uint8_t[]){0x95, 0x20}, 2, 0, false);
    fake_cm_frame(at + 3100, sel2, sizeof sel2, 0, true);
    fake_cm_frame(at + 4000, (const uint8_t[]){0xA2, 0x04, 1, 2, 3, 4}, 6, 0, true);
    fake_cm_frame(at + 6000, (const uint8_t[]){0xA2, 0x05, 5, 6, 7, 8}, 6, 0, true);
    fake_cm_frame(at + 8000, (const uint8_t[]){0x30, 0x04}, 2, 0, true);
    fake_cm_run(12000);
    run_ms(100);
    CHECK(shows("Selected: 1") && shows("Reads: 1") && shows("Written: 2") && sim_busy(), "%s", out);
    run_ms(8000);
    CHECK(shows("Written: 2  Saved:") && shows(" sim") && !shows("Not saved") && sim_busy(), "%s", out);
    CHECK(!memcmp(c->data + 16, "\1\2\3\4\5\6\7\10", 8), "the card in memory");
    shot("simulate_nt_written");
    press("BACK");
    CHECK(shows("Reader changed 2 pages.") && shows("Saved:"), "%s", out);
    shot("simulate_nt_changed");
    c->nt.type = NT_FEIJU213; /* rules for writing not known */
    memcard_edited();
    run_ms(100);
    CHECK(shows("Pages served, read only.") && !shows("may write"), "%s", out);
    shot("simulate_nt_read_only");
    press("OK");
    run_ms(50);
    CHECK(shows("Reads: 0") && !shows("Written"), "%s", out);
    press("BACK");

    /* FeliCa: only its IDm, then with blocks */
    for (int way = 0; way < 4; way++) {
        bool lite = way & 1, blocks = way & 2;
        unit(true, true, 3900);
        fake_card_mode = true;
        memcard_begin(CARD_FELICA);
    c = memcard_writable();
        c->id.uid_len = FEL_ID;
        memcpy(c->id.uid, (const uint8_t[]){0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}, FEL_ID);
        memcpy(c->fel.idm, c->id.uid, FEL_ID);
        memcpy(c->fel.pmm, (const uint8_t[]){0x01, 0x20, 0x08, 0x0A, 0x00, 0x43, 0x43, 0x00}, FEL_ID);
        c->fel.ic = lite ? FEL_IC_LITE_S : 0x20;
        c->fel.systems = lite ? 1 : 4;
        memcpy(c->fel.sys, lite ? (const uint16_t[4]){0x88B4} : (const uint16_t[4]){0x0003, 0xFE00, 0x8008, 0x12FC},
               sizeof c->fel.sys);
        if (blocks) {
            c->fel.services = 2;
            card_fel_set(c, 0, &(card_fel_service_t){.code = 0x0009, .flags = FEL_SV_OPEN});
            card_fel_set(c, 1, &(card_fel_service_t){.code = 0x000B, .blocks = 1, .flags = FEL_SV_OPEN});
            card_put(c, 0, (const uint8_t *)"sixteen bytes...", 16);
        }
        memcard_new();
        open_page("simulate");
        CHECK(shows(lite ? "FeliCa Lite-S" : "FeliCa") && shows("IDm 0114223344556677") && shows("PMm 0120080A00434300") &&
                  shows(lite ? "System 88B4" : "System 0003 FE00 8008 ..") && shows("13.56 MHz") &&
                  shows("IDm only, no blocks.") == !blocks && shows("Blocks served, read only.") == blocks && !shows("Up to the selection") && shows("Antenna on the back."),
              "%s", out);
        shot(blocks ? lite ? "simulate_felica_lite_blocks" : "simulate_felica_blocks"
                    : lite ? "simulate_felica_lite" : "simulate_felica");
        press("OK");
        run_ms(50);
        fake_cm_felica((uint64_t)fake_now * 1000u + 700, (const uint8_t[]){6, 0, 0xFF, 0xFF, 1, 0}, 6, true);
        fake_cm_run(10000);
        fake_cm_felica((uint64_t)fake_now * 1000u + 700, (const uint8_t[]){16, 6, 0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                                                             1, 0x0B, 0, 1, 0x80, 0}, 16, true);
        fake_cm_run(10000);
        wait_s(12);
        CHECK(shows("Reads: 1") == blocks && shows("Reads") == blocks, "%s", out);
        CHECK(sim_card_mode() && shows("Sending FeliCa") && shows("01142233") && shows("44556677") && shows("0:12") &&
                  shows("Polled: 1") && !shows("Selected") && shows("OK stop"),
              "%s", out);
        shot(blocks ? lite ? "simulate_felica_lite_reads" : "simulate_felica_reads"
                    : lite ? "simulate_felica_lite_sending" : "simulate_felica_sending");
        press("BACK");
        CHECK(page_is("simulate") && !sim_busy() && !fake_cm_ticking() && fake_all_off(), "BACK stops first");
    }
    /* a reader may write: a Standard card with a service 1009, a Lite-S by its MC */
    for (int lite = 0; lite < 2; lite++) {
        static const uint8_t numbers[8] = {0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
        unit(true, true, 3900);
        fake_card_mode = true;
        memcard_begin(CARD_FELICA);
        c = memcard_writable();
        c->id.uid_len = FEL_ID;
        memcpy(c->id.uid, numbers, FEL_ID);
        memcpy(c->fel.idm, numbers, FEL_ID);
        memcpy(c->fel.pmm, numbers, FEL_ID);
        c->fel.ic = lite ? FEL_IC_LITE_S : FEL_IC_OTHER;
        c->fel.systems = 1;
        c->fel.sys[0] = lite ? 0x88B4 : 0x0003;
        memcpy(c->fel.sys_idm[0], numbers, FEL_ID);
        c->fel.services = 2;
        card_fel_set(c, 0, &(card_fel_service_t){.code = lite ? 0x0009 : 0x1009, .blocks = lite ? 0 : 1, .flags = FEL_SV_OPEN});
        card_fel_set(c, 1, &(card_fel_service_t){.code = lite ? 0x000B : 0x100B, .first = lite ? 0 : 1, .blocks = lite ? 2 : 1, .flags = FEL_SV_OPEN});
        card_put(c, 0, (const uint8_t *)"sixteen bytes...", 16);
        card_put(c, lite ? 0x880 : 16, lite ? (const uint8_t *)"\xFF\xFF\xFF\0\xFF\0\0\0\0\0\0\0\0\0\0" : (const uint8_t *)"sixteen bytes...", 16);
        memcard_new();
        open_page("simulate");
        CHECK(shows("Blocks served,") && shows("a reader may write.") && !shows("read only") && shows("Antenna on the back."), "%s", out);
        shot(lite ? "simulate_felica_lite_write" : "simulate_felica_write");
        press("OK");
        run_ms(50);
        CHECK(shows("Written: 0") && !shows("aved"), "%s", out);
        uint8_t w[32] = {32, 8, 0x01, 0x14, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 1, 0x09, lite ? 0x00 : 0x10, 1, 0x80, 0, 'n', 'e', 'w'};
        fake_cm_felica((uint64_t)fake_now * 1000u + 700, w, sizeof w, true);
        fake_cm_run(10000);
        run_ms(100);
        CHECK(shows("Polled: 0") && shows("Reads: 0") && shows("Written: 1") && sim_busy(), "%s", out);
        run_ms(8000);
        CHECK(shows("Written: 1  Saved:") && shows(" sim") && !shows("Not saved") && sim_busy(), "%s", out);
        CHECK(!memcmp(c->data, w + 16, 16) && (lite || !memcmp(c->data + 16, w + 16, 16)), "the card in memory");
        shot(lite ? "simulate_felica_lite_written" : "simulate_felica_written");
        press("BACK");
        CHECK(shows("Reader changed 1 block.") && shows("Saved:"), "%s", out);
        shot(lite ? "simulate_felica_lite_changed" : "simulate_felica_changed");
        press("BACK");
        memcard_new(); /* in no file now */
        open_page("simulate");
        run_ms(4000);
        CHECK(shows("a reader may write.") && shows("A copy exists:") && shows(" sim"), "%s", out);
        shot(lite ? "simulate_felica_lite_copy" : "simulate_felica_copy");
    }
    unit(true, true, 3900); /* no card mode */
    memcard_begin(CARD_FELICA);
    c = memcard_writable();
    c->fel.ic = 0x20;
    memcard_new();
    open_page("simulate");
    run_ms(200);
    CHECK(shows("Needs a reader chip with card mode."), "%s", out);
    shot("simulate_felica_none");
    press("OK");
    CHECK(!sim_busy(), "started without card mode");

    /* NSC by card mode */
    unit(true, true, 3900);
    fake_card_mode = true;
    say("edit new nsc");
    say("edit id 58008566DB");
    open_page("simulate");
    CHECK(shows("NSC") && shows("Antenna on the back.") && !shows("Not tested"), "%s", out);
    press("OK");
    run_ms(100);
    fake_cm_run(5000);
    CHECK(sim_card_mode() && shows("Sending NSC") && shows("58 00 85 66 DB") && !shows("Not tested"), "%s", out);
    shot("simulate_nsc_card");
    open_page("about");
    CHECK(!sim_busy() && !fake_cm_ticking() && fake_all_off(), "leaving the page stops it");

    /* FDX-B: typed by keys */
    unit(true, true, 3900);
    open_page("edit");
    press("DOWN");
    press("DOWN");
    press("DOWN");
    press("DOWN");
    press("OK");
    CHECK(shows("Country") && shows("000000000000") && shows("Animal"), "%s", out);
    press("OK");
    press("UP");
    press("OK");
    press("DOWN");
    press("OK");
    press("LEFT");
    press("UP");
    press("OK");
    press("DOWN");
    press("OK");
    CHECK(shows("[n]o"), "animal: %s", out);
    press("UP");
    CHECK(shows("[y]es"), "animal: %s", out);
    shot("edit_animal");
    press("OK");
    CHECK(page_is("edit") && shows("100") && shows("000000000001") && shows("yes"), "%s", out);
    shot("edit_fdxb");
    press("BACK");
    CHECK(page_is("card") && shows("FDX-B") && shows("Country 100") && shows("Number 000000000001"), "%s", out);
    shot("card_fdxb");
    press("OK");
    CHECK(page_is("card_menu") && shows("Save"), "menu: %s", out);
    shot("card_menu_fdxb");
    press("BACK");
    say("edit country 999");
    say("edit number 123456789012");
    open_page("simulate");
    CHECK(shows("Country 999") && shows("Number 123456789012") && shows("134.2 kHz") && !shows("<"), "%s", out);
    shot("simulate_fdxb");
    press("RIGHT");
    press("OK");
    CHECK(sim_busy() && fake_sim.khz == 134 && shows("999") && shows("123456789012") && shows("134.2 kHz"),
          "%s", out);
    shot("simulate_fdxb_sending");
    press("BACK");
    sim_off("BACK");
    test_capture_page();
}

void times(const char *key, int n)
{
    while (n-- > 0)
        press(key);
}

/* HID and FDX-B on the pages, by keys and with a tag */
void test_lf_pages(void)
{
    uint32_t w[4];

    unit(true, true, 3900);
    open_page("card");
    press("EDIT");
    press("DOWN");
    press("DOWN");
    press("DOWN");
    press("OK");
    CHECK(page_is("edit") && shows("Bits") && shows("02004000001") && shows("Facility") && shows("Number"), "%s", out);
    press("DOWN"); /* facility */
    press("OK");
    CHECK(page_is("edit_value"), "%s", out);
    shot("edit_facility");
    press("BACK");
    say("edit facility 255");
    say("edit number 65535");
    shot("edit_hid");
    press("UP");
    press("OK");
    CHECK(page_is("edit_value"), "%s", out);
    shot("edit_hid_bits");
    press("BACK");
    press("BACK");
    CHECK(page_is("card") && shows("HID") && shows("255") && shows("65535"), "%s", out);
    shot("card_hid");
    press("OK");
    CHECK(page_is("card_menu") && shows("Save"), "menu: %s", out);
    press("BACK");

    say("edit hid FFFFFFFFFFF");
    open_page("card");
    CHECK(shows("FFFFFFFFFFF") && !shows("Facility"), "%s", out);
    shot("card_hid_other");
    open_page("edit");
    CHECK(shows("FFFFFFFFFFF") && !shows("Facility"), "%s", out);
    shot("edit_hid_other");

    open_page("simulate");
    CHECK(shows("FFFFFFFFFFF") && shows("125 kHz") && !shows("<"), "%s", out);
    say("edit hid 02006EC0C86");
    open_page("simulate");
    CHECK(shows("118") && shows("1603"), "%s", out);
    shot("simulate_hid");
    press("OK");
    CHECK(sim_busy() && fake_sim.khz == 125, "%s", out);
    shot("simulate_hid_sending");
    press("BACK");

    /* read off a tag, listed, chosen and written */
    fake_tag = (fake_tag_t){.present = true, .periods = 64, .late_us = 8, .jitter_us = 3, .at125 = true,
                            .at134 = true, .t55 = true};
    hid_frame(0x02006EC0C86ull, w);
    fake_tag.page0[0] = T55_HID_CONFIG;
    memcpy(fake_tag.page0 + 1, w, 12);
    open_page("card");
    press("DETECT");
    run_ms(4000);
    CHECK(shows("HID") && shows("118,1603"), "found: %s", out);
    shot("found_hid");
    open_page("card");
    press("READ");
    run_ms(600);
    press("OK"); /* the edited card is not saved */
    run_ms(4000);
    CHECK(shows("HID") && shows("1603"), "read: %s", out);
    shot("card_hid_read");
    press("WRITE");
    run_ms(4000);
    shot("write_hid");
    CHECK(page_is("write") && shows("HID 118,1603"), "write: %s", out);

    fdxb_frame(0x8000F9DCBE991A14ull, 0xC0FFEE, w);
    fake_tag.page0[0] = T55_FDXB_CONFIG;
    memcpy(fake_tag.page0 + 1, w, 16);
    open_page("card");
    press("DETECT");
    run_ms(4000);
    CHECK(shows("999 123456789012"), "found: %s", out);
    shot("found_fdxb");
    open_page("card");
    press("READ");
    run_ms(4000);
    CHECK(shows("Country 999") && shows("Application: C0FFEE"), "read: %s", out);
    shot("card_fdxb_read");
    press("WRITE");
    run_ms(4000);
    shot("write_fdxb");
    CHECK(page_is("write") && shows("FDX-B 999 123456789012"), "write: %s", out);
}

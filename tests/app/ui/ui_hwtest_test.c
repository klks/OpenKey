/* SPDX-License-Identifier: MIT */
/* UI: hardware test and frequency. */
#include "ui_test.h"

#include "assets.h"
#include "hwreport.h"

/* ---- hardware test ---- */

static void tests_end(void)
{
    for (int i = 0; i < 2000 && hwtest_busy(); i++)
        run_ms(10);
    run_ms(200);
    CHECK(!hwtest_busy() && fake_test_hw_idle(), "not put back");
}

static void down(int n)
{
    while (n--)
        press("DOWN");
}

static uint32_t pixel(int x, int y)
{
    lv_refr_now(NULL);
    return fake_panel[y][x];
}

void test_hwtest_pages(void)
{
    static const char *const keys[] = {"UP",    "DOWN",     "LEFT",  "RIGHT",  "OK",    "DETECT", "C",
                                       "READ",  "SIMULATE", "WRITE", "OTHER",  "EDIT",  "BACK"};
    unit(true, true, 3900);
    open_page("settings");
    down(11);
    CHECK(shows("* Hardware test"), "%s", out);
    press("OK");
    CHECK(page_is("test") && shows("* Test all") && shows("Processor: -") && shows("Reader front: -"),
          "list: %s", out);
    shot("test");
    memset(iflash + (OK_APP_BASE - OK_FLASH_BASE) + OK_HDR_OFFSET, 0xFF, sizeof(ok_image_header_t));
    down(1);
    press("OK");
    tests_end();
    CHECK(shows("* Processor: Failed") && shows("no image header"), "no image in the fake: %s", out);
    down(1);
    press("OK");
    tests_end();
    CHECK(shows("* SPI flash: OK"), "%s", out);
    down(3);
    CHECK(shows("* LF carrier: -"), "%s", out);
    shot("test_carrier_row");
    fake_u8_missing();
    press("OK");
    tests_end();
    CHECK(shows("* LF carrier: Not found") && shows("no U8: try the tag test"), "%s", out);
    shot("test_not_found");
    fake_test_hw_reset();

    /* BACK while one runs */
    open_page("home");
    open_page("test");
    fake_wifi_ms = -1;
    fake_wifi_needs_enable = true;
    CHECK(ok_answer(say("test wifi")), "%s", out);
    run_ms(800);
    CHECK(hwtest_busy() && shows("Running...") && shows("WiFi module: ..."), "%s", out);
    shot("test_running");
    press("BACK");
    CHECK(!hwtest_busy() && fake_test_hw_idle() && page_is("home"), "cancelled: %s", ui_page());

    /* all, then the ones with a person are offered one by one */
    unit(true, false, 3900);
    open_page("test");
    press("OK");
    tests_end();
    CHECK(shows("OK test, RIGHT skip") && shows("* Keys: -"), "offered: %s", out);
    shot("test_offer");
    press("OK");
    CHECK(page_is("test_keys") && shows("0 of 13") && shows("Red button: not included"), "%s", out);
    shot("test_keys");
    for (int i = 0; i < 13; i++) {
        press(keys[i]);
        if (i == 5)
            shot("test_keys_some");
        if (i < 12) {
            char want[32];
            snprintf(want, sizeof want, "%d of 13", i + 1);
            CHECK(shows(want), "%s: %s", keys[i], out);
        }
    }
    CHECK(shows("All keys seen"), "%s", out);
    run_ms(1800);
    CHECK(page_is("test") && hwtest_result(T_KEYS) == R_OK && shows("* Screen: -") && shows("OK test, RIGHT skip"),
          "keys done: %s", out);
    press("RIGHT");
    CHECK(shows("* Buzzer: -"), "skipped: %s", out);
    press("RIGHT");
    CHECK(shows("* Card, back: -"), "%s", out);
    press("BACK");
    CHECK(page_is("test") && !shows("RIGHT skip"), "no more offers: %s", out);
    press("BACK");

    /* leaving the key test early */
    unit(true, true, 3900);
    open_page("test");
    CHECK(ok_answer(say("test keys")), "%s", out);
    run_ms(150);
    press("UP");
    say("key BACK 1500");
    run_ms(1700);
    CHECK(page_is("test_keys"), "not held long enough");
    say("key BACK 2500");
    run_ms(2700);
    CHECK(page_is("test") && hwtest_result(T_KEYS) == R_FAILED, "held: %s", ui_page());

    /* the screen */
    unit(true, true, 3900);
    CHECK(ok_answer(say("test screen")), "%s", out);
    run_ms(150);
    static const struct {
        const char *name;
        uint32_t colour;
    } colours[] = {{"Red", 0xF800}, {"Green", 0x07E0}, {"Blue", 0x001F}, {"White", 0xFFFF}, {"Black", 0x0000}};
    for (int i = 0; i < 5; i++) {
        CHECK(shows(colours[i].name) && pixel(2, 2) == colours[i].colour && pixel(120, 160) == colours[i].colour &&
                  pixel(237, 317) == colours[i].colour,
              "%s: %04x %s", colours[i].name, (unsigned)pixel(2, 2), out);
        char name[32];
        snprintf(name, sizeof name, "test_screen_%d", i);
        shot(name);
        press("OK");
    }
    CHECK(shows("Grey scale") && pixel(5, 5) == 0 && pixel(5, 315) > 0xE000, "grey: %04x", (unsigned)pixel(5, 315));
    shot("test_screen_grey");
    CHECK(ui_test_brightness(70) == 70, "the setting until the brightness step");
    press("OK");
    CHECK(shows("Brightness"), "%s", out);
    uint32_t least = 100, most = 0;
    for (int i = 0; i < 60; i++) {
        run_ms(100);
        uint32_t b = ui_test_brightness(70);
        least = b < least ? b : least;
        most = b > most ? b : most;
    }
    CHECK(least == 10 && most == 100, "%u..%u", least, most);
    shot("test_screen_brightness");
    press("OK");
    CHECK(shows("Was everything right?") && shows("LEFT no") && ui_test_brightness(70) == 70, "%s", out);
    shot("test_screen_ask");
    press("LEFT");
    CHECK(page_is("test") && hwtest_result(T_SCREEN) == R_FAILED, "no: %s", ui_page());
    open_page("test_screen");
    for (int i = 0; i < 7; i++)
        press("OK");
    press("OK");
    CHECK(page_is("test") && hwtest_result(T_SCREEN) == R_OK, "yes: %s", ui_page());

    /* the buzzer, heard also with the sound off */
    unit(true, true, 3900);
    say("set sound off");
    uint32_t starts = fake_starts;
    CHECK(ok_answer(say("test sound")), "%s", out);
    run_ms(700);
    CHECK(shows("Playing 1 of 4: key"), "%s", out);
    shot("test_sound_playing");
    press("OK");
    CHECK(page_is("test_sound"), "no answer before all were played");
    run_ms(4000);
    CHECK(fake_starts == starts + 4 && shows("Did you hear all four"), "%u: %s", fake_starts - starts, out);
    shot("test_sound_ask");
    press("UP");
    run_ms(4000);
    CHECK(fake_starts == starts + 8, "again: %u", fake_starts - starts);
    press("OK");
    CHECK(page_is("test") && hwtest_result(T_SOUND) == R_OK && fake_starts == starts + 8, "yes, and silent");
    open_page("home");
    open_page("test");
    press("DOWN");
    CHECK(fake_starts == starts + 8, "off: no key clicks");

    /* cards */
    unit(true, true, 3900);
    CHECK(ok_answer(say("open test_card")), "%s", out);
    run_ms(150);
    CHECK(shows("Card, back") && shows("Hold a Mifare card") && shows("press READ"), "%s", out);
    shot("test_card");
    fake_classic(16, 0, 4);
    press("READ");
    CHECK(shows("Detecting..."), "%s", out);
    shot("test_card_running");
    tests_end();
    CHECK(shows("Answered 20 of 20."), "%s", out);
    shot("test_card_ok");
    fake_card.present = false;
    press("READ");
    tests_end();
    CHECK(shows("Failed: 0 of 20"), "%s", out);
    shot("test_card_failed");
    fake_card.present = true;
    press("READ");
    press("BACK");
    CHECK(page_is("test") && !hwtest_busy() && fake_test_hw_idle() && hwtest_result(T_CARD_BACK) == R_FAILED,
          "cancelled: the old result stays");
    CHECK(ok_answer(say("test tag")) && page_is("test_card"), "%s", out);
    run_ms(100);
    CHECK(shows("Tag, 125 kHz"), "%s", out);
    tests_end();
    CHECK(shows("Failed: 0 of 5"), "%s", out);

    /* the report, from the last row */
    unit(true, true, 3900);
    open_page("test");
    press("UP");
    CHECK(shows("* Save report"), "%s", out);
    press("OK");
    /* no test starts while it saves */
    CHECK(report_busy(), "saving");
    press("DOWN");
    press("OK");
    CHECK(!hwtest_busy() && shows("busy"), "all: %s", out);
    press("UP");
    press("UP");
    press("OK");
    CHECK(!hwtest_busy() && page_is("test") && shows("busy"), "tag: %s", out);
    press("DOWN");
    run_ms(8000);
    CHECK(shows("Saved logs/test.txt"), "%s", out);
    shot("test_saved");

    /* leaving by command stops a test */
    open_page("test");
    say("test wifi");
    fake_wifi_ms = -1;
    open_page("about");
    CHECK(!hwtest_busy() && fake_test_hw_idle(), "stopped");
    CHECK(!fake_violations, "%u violations", fake_violations);
    uint32_t used, peak, size;
    ui_heap(&used, &peak, &size);
    CHECK(peak < HEAP_MOST, "peak %u", peak);
    printf("  heap with the test pages: %u now, peak %u of %u\n", used, peak, size);
}

/* logs/test.txt without the pack: the answers of the screen and buzzer tests as written */
void test_hwtest_log_no_pack(void)
{
    static char log[2048];
    static FIL f;
    UINT n = 0;

    unit(true, true, 3900);
    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    power_on();
    CHECK(!assets_ok(), "no pack");
    CHECK(ok_answer(say("test screen")), "%s", out);
    run_ms(150);
    for (int i = 0; i < 7; i++)
        press("OK");
    press("LEFT");
    CHECK(page_is("test") && hwtest_result(T_SCREEN) == R_FAILED, "screen: %s", ui_page());
    CHECK(ok_answer(say("test sound")), "%s", out);
    run_ms(5000);
    press("LEFT");
    CHECK(page_is("test") && hwtest_result(T_SOUND) == R_FAILED, "sound: %s", ui_page());
    press("UP");
    press("OK");
    run_ms(8000);
    bool read = volume_mount() && f_open(&f, "logs/test.txt", FA_READ) == FR_OK &&
                f_read(&f, log, sizeof log - 1, &n) == FR_OK;
    log[n] = 0;
    volume_unmount();
    CHECK(read && strstr(log, ": Failed, not right\r\n") && strstr(log, ": Failed, not heard\r\n") && !strchr(log, '~'),
          "log: %s", log);
}

/* ---- frequency ---- */

static void freq_off(const char *what)
{
    CHECK(!freq_busy() && fake_freq_idle() && fake_all_off() && !fake_freq_violations && !fake_violations,
          "%s: not put back", what);
}

void test_freq_page(void)
{
    unit(true, false, 3900);
    open_page("home");
    press("DOWN");
    press("DOWN");
    press("RIGHT");
    press("OK");
    CHECK(page_is("frequency") && shows("Hold the back of the unit") && shows("OK start    BACK"), "%s", out);
    CHECK(!freq_busy() && fake_freq_idle(), "opening measures nothing");
    shot("freq_start");
    press("OK");
    CHECK(freq_busy() && shows("No field") && shows("Not noticed") && shows("OK stop"), "%s", out);
    shot("freq_none");
    fake_freq_hz = 125000;
    run_ms(1500);
    CHECK(shows("125.0 kHz") && shows("Usual for 125 kHz tags") && shows("Level 96 %"), "%s", out);
    shot("freq_125");
    fake_hf_field = true;
    run_ms(500);
    CHECK(shows("125.0 kHz") && shows("Reader is calling cards"), "%s", out);
    shot("freq_both");
    static const struct {
        uint32_t hz;
        const char *value, *use;
    } at[] = {{124000, "124.0 kHz", "Usual for"},  {126040, "126.0 kHz", "Usual for"},
              {123900, "123.9 kHz", "Unusual"},    {133000, "133.0 kHz", "Animal tags"},
              {135500, "135.5 kHz", "Animal tags"}, {175000, "175.0 kHz", "Unusual frequency"}};
    for (uint32_t i = 0; i < sizeof at / sizeof at[0]; i++) {
        fake_freq_hz = at[i].hz;
        run_ms(1500);
        CHECK(shows(at[i].value) && shows(at[i].use), "%u: %s", at[i].hz, out);
    }
    fake_freq_level[0] = 700;
    run_ms(500);
    CHECK(shows("Level 100 %"), "%s", out);
    fake_freq_hz = 0;
    fake_hf_field = false;
    run_ms(1500);
    CHECK(shows("  last\r\n  175.0 kHz") && shows("Level 0 %") && shows("Not noticed"), "%s", out);
    shot("freq_last");

    /* BACK stops and stays, then leaves */
    press("BACK");
    CHECK(page_is("frequency") && shows("  last\r\n  175.0 kHz") && shows("OK start"), "%s", out);
    freq_off("BACK");
    press("DETECT");
    CHECK(freq_busy() && shows("No field"), "a new start forgets: %s", out);
    press("DETECT");
    freq_off("DETECT");
    press("BACK");
    CHECK(page_is("home"), "%s", ui_page());

    /* 13.56 MHz only, and no U8 */
    open_page("frequency");
    fake_hf_field = true;
    press("OK");
    run_ms(500);
    CHECK(shows("13.56 MHz") && shows("No field") == false && shows("Reader is calling"), "%s", out);
    shot("freq_hf");
    fake_hf_field = false;
    run_ms(1500);
    CHECK(shows("  last\r\n  13.56 MHz") && shows("Not noticed"), "%s", out);
    press("OK");
    fake_freq_u8 = false;
    fake_hf_field = true;
    press("OK");
    run_ms(1500);
    CHECK(shows("125 kHz needs the U8 circuit.") && shows("Reader is calling") && !shows("Level"), "%s", out);
    shot("freq_no_u8");

    /* another page ends it */
    open_page("about");
    freq_off("another page");
    open_page("frequency");
    CHECK(shows("OK starts"), "starts afresh: %s", out);

    /* an arriving update takes the screen */
    fake_freq_u8 = true;
    CHECK(ok_answer(say("freq start")) && page_is("frequency") && freq_busy(), "%s", out);
    run_ms(200);
    say("freq stop");
    run_ms(150);
    freq_off("command");

    /* neither dimmed nor switched off while measuring */
    say("set off 60");
    say("set dim 15");
    CHECK(ok_answer(say("freq start")), "%s", out);
    fake_freq_hz = 125000;
    wait_s(200);
    CHECK(freq_busy() && !screen_dim() && app_pending() == ACTION_NONE, "awake");
    say("freq stop");
    CHECK(ok_answer(say("freq start")), "%s", out);
    open_page("home");
    freq_off("home");
    uint32_t used, peak, size;
    ui_heap(&used, &peak, &size);
    CHECK(peak < HEAP_MOST, "peak %u", peak);
    printf("  heap with the frequency page: %u now, peak %u of %u\n", used, peak, size);
}


/* every glyph is there, the widest number fits, and a new number draws only itself */
void test_big_number(void)
{
    for (const char *c = " .0123456789kMHz"; *c; c++) {
        lv_font_glyph_dsc_t g;
        CHECK(lv_font_get_glyph_dsc(&font_big, &g, (uint32_t)*c, 0) && !g.is_placeholder, "no glyph '%c'", *c);
    }
    int32_t widest = 0;
    for (uint32_t k = 500; k <= 6000; k++) {
        char s[16];
        lv_point_t size;
        snprintf(s, sizeof s, "%u.%u kHz", (unsigned)(k / 10), (unsigned)(k % 10));
        lv_text_get_size(&size, s, &font_big, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        widest = size.x > widest ? size.x : widest;
    }
    CHECK(widest <= (int32_t)UI_WIDTH - 16 && widest > 200, "widest %d px", (int)widest);

    unit(true, false, 3900);
    open_page("frequency");
    fake_freq_hz = 444400;
    press("OK");
    run_ms(1500);
    CHECK(shows("444.4 kHz"), "%s", out);
    shot("freq_widest");
    for (int y = 76; y < 76 + 44; y++) {
        for (int x = 0; x < 8; x++)
            CHECK(pixel(x, y) == pixel(0, 60) && pixel(239 - x, y) == pixel(0, 60), "margin at %d,%d", x, y);
    }
    fake_freq_hz = 448000; /* the same words, level and bar */
    run_ms(100);
    fake_flushes = 0;
    run_ms(1500);
    uint32_t other = 0;
    for (uint32_t i = 0; i < fake_flushes && i < FLUSHES; i++)
        other += !inside(&fake_flushed[i], 0, 76 - 10, 240, lv_font_get_line_height(&font_big) + 20);
    CHECK(shows("448.0 kHz") && fake_flushes && !other, "%u of %u areas outside the number", other, fake_flushes);
    press("OK");
}

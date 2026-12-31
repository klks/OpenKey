/* SPDX-License-Identifier: MIT */
/* UI: settings, the list, sounds, screen times, battery. */
#include "ui_test.h"

/* ---- settings page ---- */

static void down_to(int row)
{
    for (int i = 0; i < row; i++)
        press("DOWN");
}

/* the label that starts so is on the screen with three lines, none wrapped */
static bool three_lines_under(lv_obj_t *o, const char *start)
{
    if (lv_obj_check_type(o, &lv_label_class) && !strncmp(lv_label_get_text(o), start, strlen(start))) {
        lv_obj_update_layout(o);
        return lv_obj_get_height(o) == 3 * lv_font_get_line_height(&font_16);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (three_lines_under(lv_obj_get_child(o, (int32_t)i), start))
            return true;
    return false;
}

static bool three_lines(const char *start)
{
    return three_lines_under(lv_screen_active(), start);
}

void test_settings_page(void)
{
    unit(true, true, 3900);
    open_page("settings");
    CHECK(shows("* Brightness: 100 %") && shows("Dim after: 30 s") && shows("Switch off after: 2 min") &&
              shows("Sound: all") && shows("Battery: LiPo (X6)") && shows("T5577 lock: off") &&
              shows("Own password: not set") && shows("Key memory: on"),
          "rows: %s", out);
    shot("settings");

    press("RIGHT");
    CHECK(settings_get(SET_BRIGHTNESS) == 100, "stops at the top");
    press("OK");
    CHECK(settings_get(SET_BRIGHTNESS) == 10 && shows("Brightness: 10 %"), "OK wraps: %s", out);
    press("LEFT");
    CHECK(settings_get(SET_BRIGHTNESS) == 10, "stops at the bottom");
    press("RIGHT");
    press("OK");
    CHECK(settings_get(SET_BRIGHTNESS) == 30, "steps of 10");
    say("set brightness 55");
    run_ms(150);
    CHECK(shows("Brightness: 55 %"), "by command");
    press("LEFT");
    CHECK(settings_get(SET_BRIGHTNESS) == 50, "from between two steps");

    press("DOWN");
    static const char *const dim[] = {"1 min", "2 min", "never"};
    for (int i = 0; i < 3; i++) {
        press("RIGHT");
        CHECK(shows(dim[i]), "dim %s: %s", dim[i], out);
    }
    press("RIGHT");
    CHECK(settings_get(SET_DIM) == 0, "stops at never");
    press("OK");
    CHECK(settings_get(SET_DIM) == 15 && shows("Dim after: 15 s"), "OK wraps to 15 s");
    press("LEFT");
    CHECK(settings_get(SET_DIM) == 15, "stops at 15 s");

    press("DOWN");
    press("OK");
    CHECK(settings_get(SET_OFF) == 300 && shows("Switch off after: 5 min"), "off: %s", out);

    press("DOWN");
    press("RIGHT");
    CHECK(shows("Sound: no key clicks"), "sound: %s", out);
    shot("settings_sound");
    press("RIGHT");
    CHECK(settings_get(SET_SOUND) == SOUND_SET_OFF && shows("Sound: off"), "off: %s", out);
    press("RIGHT");
    CHECK(settings_get(SET_SOUND) == SOUND_SET_OFF, "stops at off");
    press("OK");
    CHECK(settings_get(SET_SOUND) == SOUND_SET_ALL, "OK wraps");

    press("DOWN");
    press("RIGHT");
    CHECK(shows("Battery: 4x AA (X100)"), "aa: %s", out);
    shot("settings_aa");
    press("RIGHT");
    CHECK(settings_get(SET_BATTERY) == 1, "stops at the end");
    press("OK");
    CHECK(settings_get(SET_BATTERY) == 0, "OK wraps");

    press("DOWN");
    CHECK(shows("T5577 lock: off") && shows("Own password: not set"), "password: %s", out);
    press("RIGHT");
    CHECK(shows("T5577 lock: 19920427"), "maker's: %s", out);
    press("RIGHT");
    CHECK(settings_get(SET_PASSWORD) == PASSWORD_MAKER, "no own password to choose");
    press("OK");
    CHECK(settings_get(SET_PASSWORD) == PASSWORD_OFF, "OK wraps past own");

    press("DOWN");
    press("OK");
    CHECK(page_is("password") && shows("Own password") && shows("WRITE locks tags with it.") && three_lines("With T5577 lock"), "entry: %s %s", ui_page(), out);
    press("UP"); /* 1 */
    press("RIGHT");
    press("DOWN"); /* F */
    shot("password");
    press("BACK");
    CHECK(page_is("settings") && shows("Own password: not set"), "BACK changes nothing: %s", out);
    press("OK");
    press("UP");
    press("RIGHT");
    press("DOWN");
    press("OK");
    CHECK(page_is("settings") && shows("Own password: set") && shows("T5577 lock: own"), "own: %s", out);
    say("set password off");
    say("set password own");
    CHECK(settings_get(SET_PASSWORD) == PASSWORD_OWN, "by command");
    say("set own 0012abCD");
    run_ms(1500);
    power_on();
    uint32_t own;
    CHECK(settings_own(&own) && own == 0x0012ABCDu && settings_get(SET_PASSWORD) == PASSWORD_OWN,
          "after a restart: %08lX", (unsigned long)own);
    say("set own 123");
    CHECK(settings_own(&own) && own == 0x0012ABCDu, "a short one is refused");
    settings_set(SET_PASSWORD, PASSWORD_OFF, fake_now);
    open_page("settings");
    down_to(SET_PASSWORD + 1); /* "Own password" */

    press("DOWN");
    press("RIGHT");
    CHECK(settings_get(SET_KEYMEM) == 0 && shows("Key memory: off"), "memory off: %s", out);
    press("RIGHT");
    CHECK(settings_get(SET_KEYMEM) == 0, "stops at off");
    press("OK");
    CHECK(settings_get(SET_KEYMEM) == 1, "OK wraps");

    press("DOWN");
    press("OK");
    CHECK(page_is("forget_keys"), "row forget_keys: %s", ui_page());
    press("BACK");

    press("DOWN");
    CHECK(shows("* M+ lock: nothing"), "M+ lock: %s", out);
    press("RIGHT");
    CHECK(settings_get(SET_MLOCK) == MLOCK_OWN && shows("M+ lock: own keys"), "own: %s", out);
    press("RIGHT");
    press("RIGHT");
    CHECK(settings_get(SET_MLOCK) == MLOCK_ALL && shows("M+ lock: all"), "stops at all: %s", out);
    shot("settings_mlock");
    press("OK");
    CHECK(settings_get(SET_MLOCK) == MLOCK_NONE, "OK wraps");

    static const char *const behind[] = {"wifi", "test", "update", "format", "recovery", "about"};
    for (int i = 0; i < 6; i++) {
        press("DOWN");
        press("LEFT");
        CHECK(page_is("settings"), "LEFT opens nothing");
        press("OK");
        CHECK(page_is(behind[i]), "row %s: %s", behind[i], ui_page());
        press("BACK");
        CHECK(page_is("settings"), "back from %s: %s", behind[i], ui_page());
    }
    press("DOWN");
    CHECK(shows("* Brightness"), "DOWN wraps");
    press("UP");
    CHECK(shows("* About"), "UP wraps");
    press("BACK");
    CHECK(page_is("home"), "BACK leaves");

    /* forgetting asks first */
    uint32_t before_ask, after_ask;
    bool played;
    sound_last(&before_ask, &played);
    open_page("forget_keys");
    run_ms(200);
    const char *name = sound_last(&after_ask, &played);
    CHECK(shows("Forget the remembered keys?") && shows("OK forget") && after_ask > before_ask && !strcmp(name, "ask"),
          "asks: %s", out);
    shot("forget_keys");
    press("OK"); /* at once */
    run_ms(100);
    CHECK(shows("Forget the remembered keys?"), "double press: %s", out);
    run_ms(600);
    press("OK");
    run_ms(3000);
    CHECK(shows("Forgotten."), "done: %s", out);
    press("BACK");
    CHECK(page_is("home"), "back: %s", ui_page());

    /* stored, and before switching off at once */
    unit(true, true, 3900);
    open_page("settings");
    press("LEFT");
    long before = spi_writes;
    run_ms(500);
    CHECK(spi_writes == before, "not at once");
    run_ms(700);
    CHECK(spi_writes == before + 1, "after a second: %ld", spi_writes - before);
    press("LEFT");
    say("off");
    run_ms(500);
    CHECK(fake_offs == 1 && spi_writes == before + 2, "before off: %d %ld", fake_offs, spi_writes - before);
    power_on();
    CHECK(settings_get(SET_BRIGHTNESS) == 80, "after a restart: %u", (unsigned)settings_get(SET_BRIGHTNESS));
}

/* no settings row cuts a text, whatever its value */
static void test_settings_fit(void)
{
    static const char *const values[] = {
        "set password 19920427", "set own 00000000", "set sound results", "set battery aa", "set brightness 100",
        "set dim 120", "set off 600", "set mlock own", "set password off"};

    unit(true, true, 6200);
    open_page("settings");
    wait_s(12); /* "LiPo (X6) check" */
    for (int v = -1; v < (int)(sizeof values / sizeof *values); v++) {
        if (v >= 0)
            say(values[v]);
        run_ms(150);
        for (int i = 0; i < 16; i++) {
            press("DOWN");
            list_rows_t r = list_boxes();
            CHECK(r.rows == UI_LIST_ROWS && !r.overlaps && !r.cut, "%s: %u rows, %u overlap, %u cut: %s",
                  v < 0 ? "defaults" : values[v], r.rows, r.overlaps, r.cut, out);
        }
        if (v == 1) {
            CHECK(shows("Own password: set") && !shows("00000000"), "no digits in the list: %s", out);
            for (int i = 0; i < 6; i++)
                press("DOWN");
            shot("settings_own_focused");
            press("DOWN");
            shot("settings_own");
            for (int i = 0; i < 9; i++)
                press("DOWN");
        }
    }
}

/* ---- the list on its own ---- */

static uint32_t list_rows, list_asked;
static ui_list_pos_t list_pos;

static uint32_t count_rows(void)
{
    return list_rows;
}

static void one_row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    list_asked++;
    snprintf(text, text_size, "Card number %u", (unsigned)i + 1);
    if (i % 3 == 0)
        snprintf(value, value_size, "1K");
}

static const ui_list_t test_list = {.count = count_rows, .row = one_row, .pos = &list_pos};

static uint32_t drawn_heap(void)
{
    uint32_t used, peak, size;

    ui_heap(&used, &peak, &size);
    return used;
}

static char list_text[2048];

static void collect(const char *line)
{
    size_t n = strlen(list_text);

    snprintf(list_text + n, sizeof list_text - n, "%s\n", line);
}

static const char *list_texts(void)
{
    list_text[0] = 0;
    ui_list_texts(collect);
    return list_text;
}

static void list_key(ok_key_t k)
{
    ui_list_move(&test_list, k);
    ui_list_show("Saved cards", &test_list);
    lv_refr_now(NULL);
}

/* what the last key asked the buzzer for */
static const char *sounded(const char *key)
{
    uint32_t before, after;
    bool played;

    run_ms(500);
    sound_last(&before, &played);
    press(key);
    const char *name = sound_last(&after, &played);
    return after == before ? "" : name;
}

void test_sounds(void)
{
    unit(true, true, 3900);
    CHECK(!strcmp(sounded("DOWN"), "key"), "a key that moves");
    CHECK(!strcmp(sounded("C"), ""), "a key that does nothing");
    CHECK(!strcmp(sounded("POWER"), ""), "a short press of the red button");
    CHECK(!strcmp(sounded("BACK"), ""), "BACK on the menu");
    CHECK(!strcmp(sounded("OTHER"), "key") && page_is("settings"), "a direct key");
    CHECK(!strcmp(sounded("LEFT"), "key"), "brightness down");
    CHECK(!strcmp(sounded("RIGHT"), "key"), "and up");
    CHECK(!strcmp(sounded("RIGHT"), ""), "at the end: nothing");
    CHECK(!strcmp(sounded("BACK"), "key"), "back");

    /* silent keys with the setting, and the waking key */
    say("set sound results");
    run_ms(500);
    uint32_t starts = fake_starts;
    press("DOWN");
    CHECK(fake_starts == starts, "no key clicks");
    say("set sound all");
    unit(true, false, 3900);
    wait_s(40);
    CHECK(screen_dim(), "dim");
    CHECK(!strcmp(sounded("DOWN"), "") && !screen_dim(), "the waking key is silent");
    CHECK(!strcmp(sounded("DOWN"), "key"), "the next one is not");

    /* the pages that ask */
    unit(false, true, 3900);
    uint32_t n;
    bool played;
    const char *name = sound_last(&n, &played);
    CHECK(page_is("setup") && name && !strcmp(name, "ask") && played, "first start asks: %s", name ? name : "-");
    unit(true, true, 3900);
    open_page("settings");
    for (int i = 0; i < 12; i++)
        press("DOWN");
    CHECK(shows("* Update"), "%s", out);
    press("DOWN");
    CHECK(!strcmp(sounded("OK"), "ask") && page_is("format"), "format asks: %s", ui_page());
}

static void long_row(uint32_t i, char *text, size_t text_size, char *value, size_t value_size)
{
    snprintf(text, text_size, "A name much too long for one row %u", (unsigned)i);
    snprintf(value, value_size, "%s", i ? "00000000" : "a value too long as well");
}

void test_list_part(void)
{
    test_settings_fit();
    static const uint32_t sizes[] = {7, 500};
    uint32_t children[2], heap[2];

    for (int round = 0; round < 2; round++) {
        uint32_t n = sizes[round];
        unit(true, true, 3900);
        lv_obj_t *s = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(s, lv_color_hex(0x101418), 0);
        lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
        lv_obj_t *old = lv_screen_active();
        lv_screen_load(s);
        lv_obj_delete(old); /* the app's: the heap holds one screen */
        list_rows = n;
        list_pos = (ui_list_pos_t){0, 0};
        ui_list_build(s);
        list_asked = 0;
        ui_list_show("Saved cards", &test_list);
        lv_refr_now(NULL);
        CHECK(list_asked == (n < UI_LIST_ROWS ? n : UI_LIST_ROWS), "%u rows: %u asked", n, list_asked);
        children[round] = lv_obj_get_child_count(s);
        heap[round] = drawn_heap();
        CHECK(strstr(list_texts(), "* Card number 1: 1K"), "first: %s", list_text);
        bool mark = fake_panel[60][230] == 0xEDA9;
        CHECK(mark == (n > UI_LIST_ROWS), "%u rows: scroll mark %d", n, mark);
        if (n == 7)
            shot("list_7");

        /* within the screen only the two rows are drawn */
        fake_flushes = 0;
        list_key(K_DOWN);
        uint32_t other = 0;
        for (uint32_t i = 0; i < fake_flushes && i < FLUSHES; i++)
            other += !inside(&fake_flushed[i], 8, 58, 224, 30) && !inside(&fake_flushed[i], 8, 90, 224, 30);
        CHECK(fake_flushes && !other, "%u rows: %u other areas drawn", n, other);
        list_key(K_UP);

        list_key(K_UP);
        char want[40];
        snprintf(want, sizeof want, "* Card number %u", n);
        CHECK(strstr(list_texts(), want) && list_pos.focus == n - 1, "UP wraps: %s", list_text);
        if (n == 500)
            shot("list_500_end");
        list_key(K_DOWN);
        CHECK(list_pos.focus == 0 && list_pos.top == 0, "DOWN wraps");
        for (uint32_t i = 1; i <= n; i++) {
            list_key(K_DOWN);
            uint32_t f = i % n;
            CHECK(list_pos.focus == f && list_pos.top <= f && f < list_pos.top + UI_LIST_ROWS, "row %u: top %u",
                  i, list_pos.top);
            snprintf(want, sizeof want, "* Card number %u%s", (unsigned)f + 1, f % 3 == 0 ? ": 1K" : "\n");
            CHECK(strstr(list_texts(), want), "row %u: %s", i, list_text);
            if (n == 500 && i == 250)
                shot("list_500_middle");
        }
        /* a few bytes for longer texts */
        CHECK(drawn_heap() <= heap[round] + 256, "%u rows: heap %u -> %u", n, heap[round], drawn_heap());

        /* rows go away */
        list_pos.focus = n - 1;
        ui_list_show("Saved cards", &test_list);
        list_rows = 3;
        ui_list_show("Saved cards", &test_list);
        CHECK(list_pos.focus == 2 && list_pos.top == 0 && strstr(list_texts(), "* Card number 3"), "shorter: %s",
              list_text);
        list_rows = 0;
        ui_list_show("Saved cards", &test_list);
        lv_refr_now(NULL);
        CHECK(!strstr(list_texts(), "Card number"), "empty: %s", list_text);
    }
    /* too long: cut, never over each other */
    static const ui_list_t long_list = {.count = count_rows, .row = long_row, .pos = &list_pos};
    list_rows = 3;
    ui_list_show("Saved cards", &long_list);
    list_rows_t r = list_boxes();
    CHECK(r.rows == 3 && !r.overlaps && r.cut == 3, "long: %u rows, %u overlap, %u cut", r.rows, r.overlaps, r.cut);
    shot("list_long");
    CHECK(children[0] == children[1], "widgets for 7 and 500 rows: %u %u", children[0], children[1]);
    printf("  list: %u widgets, heap %u with 7 rows, %u with 500\n", children[0], heap[0], heap[1]);
}

/* ---- screen times ---- */

void test_screen_times(void)
{
    /* also across the end of the time counter */
    static const uint32_t starts[] = {1000, 0xFFFFFFFFu - 40000u, 0x7FFFFFFFu - 40000u};

    for (int round = 0; round < 3; round++) {
        unit(true, false, 3900);
        fake_now = starts[round];
        power_on();
        wait_s(29);
        CHECK(!screen_dim() && screen_percent(100) == 100, "%d: dim too early", round);
        static const char *const reading[] = {"info", "texts", "shot", "pages", "page", "help", "mem", "set",
                                              "update", "nonsense", "open nowhere", "set dim 7"};
        for (int i = 0; i < 12; i++)
            say(reading[i]);
        wait_s(2);
        CHECK(screen_dim() && screen_percent(100) == 10 && screen_percent(10) == 10, "%d: dim at 30 s", round);
        CHECK(strstr(say("info"), "screen dim"), "info: %s", out);
        press("DOWN");
        CHECK(!screen_dim() && focused_tile() == 0, "the waking key does nothing else: %d", focused_tile());
        CHECK(strstr(say("info"), "screen on"), "info: %s", out);
        press("DOWN");
        CHECK(focused_tile() == 2, "the next one does");
        wait_s(31);
        press("OK");
        CHECK(!screen_dim() && page_is("home"), "waking OK opens nothing");
        wait_s(31);
        say("open about");
        CHECK(!screen_dim() && page_is("about"), "a command that changes something wakes");
        wait_s(119);
        CHECK(!fake_offs && app_pending() == ACTION_NONE, "%d: off too early", round);
        wait_s(2);
        CHECK(fake_offs == 1 && page_is("power"), "%d: off at 2 min: %d", round, fake_offs);
        CHECK(screen_dim(), "%d: it does not light up again to switch off", round);
        wait_s(10);
        CHECK(fake_offs == 1, "once");
    }

    unit(true, false, 3900);
    wait_s(100);
    say("set dim 15"); /* a change counts from here */
    wait_s(14);
    CHECK(!screen_dim(), "counted from the command");
    wait_s(2);
    CHECK(screen_dim(), "15 s");
    say("key BACK");
    wait_s(119);
    CHECK(!fake_offs, "counted from the key");
    wait_s(2);
    CHECK(fake_offs == 1, "off");

    unit(true, false, 3900);
    say("set dim 0");
    say("set off 0");
    wait_s(1200);
    CHECK(!screen_dim() && !fake_offs, "never");

    unit(true, true, 3900);
    wait_s(700);
    CHECK(!screen_dim() && !fake_offs, "not on USB");
    fake_usb = false;
    wait_s(29);
    CHECK(!screen_dim(), "the time starts when the cable goes");
    wait_s(2);
    CHECK(screen_dim(), "then it dims");
    fake_usb = true;
    wait_s(1);
    CHECK(!screen_dim(), "a cable wakes");

    /* a file arrives, then waits for OK */
    unit(true, false, 3900);
    wait_s(40);
    CHECK(screen_dim(), "dim");
    send_file("new_m", 2);
    run_ms(100);
    CHECK(!screen_dim(), "a file wakes");
    send_file("new_m", 1000);
    wait_s(29);
    CHECK(!screen_dim() && update_state() == UPDATE_READY, "the time starts when the file is there");
    wait_s(2);
    CHECK(screen_dim() && !fake_offs, "a waiting file does not keep the screen lit");
    wait_s(90);
    CHECK(fake_offs == 1, "nor the unit on: %d", fake_offs);

    /* a job */
    unit(false, false, 3900);
    CHECK(!app_setup(), "setup");
    say("set dim 15");
    say("set off 60");
    uint32_t t = fake_now;
    while (job_running() != JOB_NONE && fake_now - t < 1000000) {
        fake_now += 500; /* slow: the job outlasts the times */
        app_step(fake_now, true);
        CHECK(!screen_dim() && app_pending() == ACTION_NONE, "during a job after %u ms", fake_now - t);
    }
    CHECK(fake_now - t > 60000, "the job took %u ms", fake_now - t);
    wait_s(16);
    CHECK(screen_dim() && !fake_offs, "the time starts when the job ends");

    /* holding the red button still switches off a dimmed unit */
    unit(true, false, 3900);
    wait_s(40);
    say("key POWER 1500");
    run_ms(2000);
    CHECK(fake_offs == 1, "held: %d", fake_offs);
}

/* ---- battery ---- */

void test_battery(void)
{
    static const struct {
        const char *type;
        uint32_t low, empty, update;
        const char *low_text;
    } kinds[] = {{"lipo", 3500, 3300, 3600, "Low 3.49 V"}, {"aa", 4100, 3700, 4400, "Low 4.09 V"}};

    for (int i = 0; i < 2; i++) {
        char line[32];
        snprintf(line, sizeof line, "set battery %s", kinds[i].type);

        unit(true, false, kinds[i].low);
        say(line);
        wait_s(15);
        CHECK(!shows("Low") && !fake_offs, "%s at the low limit: %s", kinds[i].type, out);
        fake_mv = kinds[i].low - 10;
        wait_s(15);
        CHECK(shows(kinds[i].low_text) && !fake_offs, "%s below: %s", kinds[i].type, out);
        if (!i)
            shot("home_low");
        fake_mv = kinds[i].empty;
        say("set off 0");
        wait_s(15);
        CHECK(!fake_offs && app_pending() == ACTION_NONE, "%s at the empty limit", kinds[i].type);

        fake_mv = kinds[i].empty - 100;
        uint32_t t = fake_now;
        while (app_pending() == ACTION_NONE && fake_now - t < 30000)
            wait_s(1);
        CHECK(app_battery_empty() && page_is("power") && shows("Battery empty"), "%s empty: %s", kinds[i].type, out);
        if (!i)
            shot("power_empty");
        say("reboot");
        press("BACK");
        CHECK(page_is("power"), "nothing comes in between");
        wait_s(1);
        CHECK(!fake_offs, "read for a while");
        wait_s(3);
        CHECK(fake_offs == 1 && !fake_reboots, "then off: %d %d", fake_offs, fake_reboots);

        /* the update limit */
        unit(true, false, kinds[i].update - 1);
        say(line);
        send_file("new_m", 1000);
        CHECK(update_state() == UPDATE_READY, "ready");
        CHECK(app_update_confirm() && ok_state_read().state == OK_STATE_NONE, "%s update below", kinds[i].type);
        fake_mv = kinds[i].update;
        CHECK(!app_update_confirm(), "%s update at the limit", kinds[i].type);
    }

    /* the mean over 10 s */
    unit(true, false, 3900);
    wait_s(12);
    fake_mv = 3000;
    wait_s(2);
    CHECK(!fake_offs && app_pending() == ACTION_NONE, "a short dip");
    fake_mv = 3900;
    wait_s(12);
    CHECK(!fake_offs, "and over");
    fake_mv = 3000;
    wait_s(8);
    CHECK(app_pending() == ACTION_NONE || fake_offs == 0, "not before the mean is below");

    static const uint32_t wrong[] = {0, 1, 1000, 2499};
    for (int i = 0; i < 4; i++) {
        unit(true, false, wrong[i]);
        say("set off 0");
        wait_s(30);
        CHECK(!fake_offs && app_pending() == ACTION_NONE && !shows("Low"), "reading %u: %s", wrong[i], out);
    }
    unit(true, true, 3000);
    wait_s(30);
    CHECK(!fake_offs && !shows("Low"), "on USB: %s", out);
    fake_usb = false;
    wait_s(9);
    CHECK(!fake_offs && app_pending() == ACTION_NONE, "10 s after the cable");
    wait_s(6);
    CHECK(fake_offs == 1, "then off");

    /* the wrong type never switches off at once; each change starts the 10 s again */
    unit(true, false, 3650);
    wait_s(20);
    say("set battery aa");
    wait_s(8);
    CHECK(!fake_offs && app_pending() == ACTION_NONE, "not at once");
    say("set battery lipo");
    wait_s(8);
    say("set battery aa");
    wait_s(8);
    CHECK(!fake_offs && app_pending() == ACTION_NONE, "started again");
    say("set battery lipo");
    wait_s(30);
    CHECK(!fake_offs, "back in time");
    say("set battery aa");
    wait_s(16);
    CHECK(fake_offs == 1, "3.65 V is empty for four cells: %d", fake_offs);

    /* more than a lithium cell has, and nobody has chosen: four AA cells, stored */
    unit(true, false, 6200);
    wait_s(8);
    CHECK(settings_get(SET_BATTERY) == 0, "not before the mean");
    wait_s(6);
    CHECK(settings_get(SET_BATTERY) == 1 && !fake_offs, "taken as AA");
    settings_init();
    CHECK(settings_get(SET_BATTERY) == 1 && settings_battery_chosen(), "stored");

    /* another setting stored first leaves the kind open */
    unit(true, true, 6200);
    say("set brightness 50");
    wait_s(3);
    settings_init();
    CHECK(!settings_battery_chosen(), "still open");
    fake_usb = false;
    wait_s(14);
    CHECK(settings_get(SET_BATTERY) == 1, "then AA");

    /* a chosen kind stays, also the default one */
    unit(true, false, 6200);
    say("set battery lipo");
    wait_s(3);
    settings_init();
    CHECK(settings_battery_chosen(), "the choice is stored");
    open_page("settings");
    wait_s(12);
    CHECK(shows("Battery: LiPo (X6) check"), "check: %s", out);
    for (int i = 0; i < 3; i++)
        press("DOWN");
    shot("settings_check");
    say("set battery aa");
    wait_s(12);
    CHECK(shows("Battery: 4x AA (X100)") && !shows("check") && !shows("Low") && shows("6.20 V") && !fake_offs,
          "fresh cells: %s", out);
    unit(true, false, 4500);
    open_page("settings");
    wait_s(12);
    CHECK(!shows("check"), "4.5 V: %s", out);
}

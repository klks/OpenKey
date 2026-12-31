/* SPDX-License-Identifier: MIT */
/* UI: menu, the page table, first start, updates. */
#include "ui_test.h"

#include "assets.h"

/* ---- pages and menu ---- */

static const char *const tiles[] = {"Read card", "Clone card", "Saved cards", "Simulate",
                                    "Capture keys", "Frequency", "Erase card", "Settings"};
static const char *const tile_page[] = {"card", "card", "saved", "simulate",
                                        "capture", "frequency", "erase", "settings"};

int focused_tile(void)
{
    const char *texts = say("texts");

    for (int i = 0; i < 8; i++) {
        char line[32];
        snprintf(line, sizeof line, "* %s\r\n", tiles[i]);
        if (strstr(texts, line))
            return i;
    }
    return -1;
}

bool inside(const rect_t *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    return (int32_t)r->x >= x && (int32_t)r->y >= y && (int32_t)(r->x + r->w) <= x + w &&
           (int32_t)(r->y + r->h) <= y + h;
}

static bool in_tile(const rect_t *r, int i)
{
    return inside(r, 8 + 115 * (i % 2), 26 + 73 * (i / 2), 109, 67);
}

void test_menu(void)
{
    static const char *const keys[] = {"UP", "DOWN", "LEFT", "RIGHT"};

    unit(true, true, 3900);
    CHECK(page_is("home") && focused_tile() == 0, "starts on the menu: %s %d", ui_page(), focused_tile());
    for (int i = 0; i < 8; i++)
        CHECK(shows(tiles[i]), "tile %s", tiles[i]);
    CHECK(!shows("Version") && !shows("Drive"), "no version and no drive text");
    shot("home");

    /* every move from every tile, and what is drawn for it */
    for (int from = 0; from < 8; from++) {
        for (int k = 0; k < 4; k++) {
            unit(true, true, 3900);
            for (int i = 0; i < from / 2; i++)
                press("DOWN");
            if (from % 2)
                press("RIGHT");
            CHECK(focused_tile() == from, "at %d", from);
            int row = from / 2, col = from % 2;
            if (k == 0)
                row = (row + 3) % 4;
            else if (k == 1)
                row = (row + 1) % 4;
            else
                col ^= 1;
            int to = row * 2 + col;
            fake_flushes = 0;
            press(keys[k]);
            CHECK(focused_tile() == to, "%d %s: %d", from, keys[k], focused_tile());
            uint32_t a = 0, b = 0, other = 0;
            for (uint32_t i = 0; i < fake_flushes && i < FLUSHES; i++) {
                if (in_tile(&fake_flushed[i], from))
                    a++;
                else if (in_tile(&fake_flushed[i], to))
                    b++;
                else
                    other++;
            }
            CHECK(a && b && !other, "%d %s: drawn %u old, %u new, %u elsewhere", from, keys[k], a, b, other);
        }
    }

    unit(true, true, 3900);
    for (int i = 0; i < 8; i++) {
        press("OK");
        CHECK(page_is(tile_page[i]), "OK on %s: %s", tiles[i], ui_page());
        press("BACK");
        CHECK(page_is("home") && focused_tile() == i, "back on %s: %s %d", tiles[i], ui_page(), focused_tile());
        press(i % 2 ? "DOWN" : "RIGHT");
        if (i % 2)
            press("LEFT");
    }

    static const struct {
        const char *key, *page;
    } direct[] = {{"READ", "card"}, {"WRITE", "card"}, {"SIMULATE", "simulate"}, {"DETECT", "detect"},
                  {"EDIT", "saved"}, {"OTHER", "settings"}};
    unit(true, true, 3900);
    press("DOWN");
    for (int i = 0; i < 6; i++) {
        press(direct[i].key);
        CHECK(page_is(direct[i].page), "key %s: %s", direct[i].key, ui_page());
        if (i == 0 || i == 3) {
            CHECK(reading_active(), "%s starts a pass", direct[i].key);
            press("BACK"); /* cancels, and stays */
            CHECK(!reading_active() && page_is(direct[i].page), "cancel: %s", ui_page());
        }
        if (i == 3)
            press("BACK"); /* to the card page */
        press("BACK");
        CHECK(page_is("home") && focused_tile() == 2, "the focus stays: %d", focused_tile());
    }
    press("C");
    CHECK(page_is("home"), "C does nothing");

    open_page("capture");
    CHECK(shows("Capture keys") && shows("Act as a card and record a reader") && shows("OK start"),
          "capture: %s", out);
    shot("capture");
}

/* the logo, or the label with the text in it */
lv_obj_t *find(lv_obj_t *o, const char *text)
{
    if (!lv_obj_is_hidden(o)) {
        if (!text && lv_obj_check_type(o, &lv_image_class) && lv_image_get_src(o) == &logo_about)
            return o;
        if (text && lv_obj_check_type(o, &lv_label_class) && strstr(lv_label_get_text(o), text))
            return o;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        lv_obj_t *got = find(lv_obj_get_child(o, (int32_t)i), text);
        if (got)
            return got;
    }
    return NULL;
}

static void check_logo(void)
{
    lv_obj_t *s = lv_screen_active();
    lv_obj_t *logo = find(s, NULL), *title = find(s, "About"), *text = find(s, "OpenKey "), *hint = find(s, "BACK");

    CHECK(logo && title && text && hint, "logo and text");
    if (!logo || !title || !text || !hint)
        return;
    lv_area_t l, t, b, h;
    lv_obj_update_layout(s);
    lv_obj_get_coords(logo, &l);
    lv_obj_get_coords(title, &t);
    lv_obj_get_coords(text, &b);
    lv_obj_get_coords(hint, &h);
    CHECK(l.x2 - l.x1 + 1 == LOGO_W && l.y2 - l.y1 + 1 == LOGO_H && l.x1 == (240 - LOGO_W) / 2, "size %d %d", l.x1,
          l.y1);
    CHECK(l.y1 > t.y2 && b.y1 > l.y2 && h.y1 > b.y2 && h.y2 < 320, "overlap: %d %d %d %d %d %d", t.y2, l.y1, l.y2,
          b.y1, b.y2, h.y1);
}

void test_pages(void)
{
    unit(true, true, 3900);
    uint32_t n = ui_pages();
    CHECK(n == 39, "%u pages", n);
    static const char *const want[] = {"home", "card", "card_menu", "detect", "edit", "edit_value", "edit_access",
                                       "card_keys", "clone", "saved", "card_name", "card_delete", "simulate", "capture",
                                       "frequency", "erase", "settings", "test", "test_keys", "test_screen",
                                       "test_sound", "test_card", "setup", "update", "format", "recovery", "about",
                                       "power", "write", "password", "forget_keys",
                                       "phone", "phone_card", "phone_add", "phone_write",
                                       "wifi", "wifi_scan", "wifi_join", "wifi_info"};
    say("pages");
    for (uint32_t i = 0; i < 39; i++) {
        char line[40];
        snprintf(line, sizeof line, "%s ", want[i]);
        CHECK(strstr(say("pages"), line), "pages lists %s", want[i]);
    }
    for (uint32_t from = 0; from < 2; from++) {
        const char *parent = from ? "settings" : "home";
        for (uint32_t i = 0; i < n; i++) {
            open_page(parent);
            open_page(ui_page_id(i));
            bool clone = !strcmp(ui_page_id(i), "clone"); /* the card page with a guide; BACK to the menu */
            const char *shown = clone ? "card" : ui_page_id(i);
            CHECK(!strncmp(say("page"), shown, strlen(shown)), "page after open %s: %s",
                  ui_page_id(i), out);
            CHECK(ok_answer(say("texts")) && strstr(out, "OPENKEY") && strstr(out, "USB") && strlen(out) > 30,
                  "texts on %s: %s", ui_page_id(i), out);
            if (!strcmp(ui_page_id(i), "home"))
                continue;
            /* the card pages lead back step by step */
            static const struct {
                const char *page, *to[4];
            } steps[] = {{"card_menu", {"card"}},          {"detect", {"card"}},       {"edit", {"card"}},
                         {"edit_value", {"edit", "card"}}, {"edit_access", {"edit", "card"}},
                         {"card_keys", {"card"}},     {"phone", {"card"}},      {"phone_card", {"phone", "card"}},
                         {"phone_add", {"phone_card", "phone", "card"}},
                         {"phone_write", {"phone_add", "phone_card", "phone", "card"}},
                         {"wifi_scan", {"wifi"}},     {"wifi_join", {"wifi_scan", "wifi"}},
                         {"wifi_info", {"wifi"}}};
            const char *id = ui_page_id(i);
            for (uint32_t k = 0; k < sizeof steps / sizeof steps[0]; k++) {
                if (strcmp(id, steps[k].page) != 0)
                    continue;
                for (uint32_t t = 0; t < 4 && steps[k].to[t]; t++) {
                    press("BACK");
                    CHECK(page_is(steps[k].to[t]), "BACK towards the card from %s: %s", id, ui_page());
                }
            }
            if (!strcmp(ui_page_id(i), "test_keys")) {
                press("BACK");
                CHECK(page_is("test_keys"), "BACK is a key of the key test");
                say("key BACK 2300");
                run_ms(2400);
            } else {
                press("BACK");
            }
            if (!strncmp(ui_page_id(i), "test_", 5)) {
                CHECK(page_is("test"), "BACK on %s: %s", ui_page_id(i), ui_page());
                press("BACK");
            }
            bool to_menu = !strcmp(ui_page_id(i), "settings") || clone;
            if (!strcmp(ui_page_id(i), "password")) /* a page of the settings */
                CHECK(page_is("settings"), "BACK on password: %s", ui_page());
            else
                CHECK(page_is(to_menu ? "home" : parent), "BACK on %s from %s: %s",
                  ui_page_id(i), parent, ui_page());
        }
    }

    /* the command's screenshot is what is in the panel */
    open_page("home");
    say("shot");
    CHECK(!strncmp(out, "240 320 rgb565\r\n", 16) && ok_answer(out), "shot");

    open_page("about");
    CHECK(shows("OpenKey 0.1.0") && shows("Board OpenKey-F401-v1") && shows("MB free"), "about: %s", out);
    shot("about");
    check_logo();
    open_page("format");
    CHECK(!find(lv_screen_active(), NULL), "no logo on the next page");
    CHECK(shows("All files") && shows("OK format"), "format: %s", out);
    shot("format");
    open_page("update");
    CHECK(shows("No update yet."), "update: %s", out);
    shot("update_none");
    open_page("format");
    press("OK"); /* a double press from the settings */
    CHECK(job_running() == JOB_NONE && shows("OK format"), "double press: %s", out);
    open_page("recovery");
    press("OK");
    CHECK(shows("OK restart") && app_pending() == ACTION_NONE, "double press: %s", out);
    open_page("recovery");
    CHECK(shows("OK restart") && !fake_recoveries, "recovery asks first: %s", out);
    shot("recovery");
    wait_s(3);
    CHECK(!fake_recoveries && page_is("recovery"), "nothing without OK");
    press("OK");
    CHECK(shows("Restarting."), "restarting: %s", out);
    press("BACK");
    CHECK(page_is("recovery"), "no way back once it restarts");
    run_ms(500);
    CHECK(fake_recoveries == 1, "recovery: %d", fake_recoveries);

    /* the commands restart directly; the menu says so */
    unit(true, true, 3900);
    say("reboot");
    run_ms(20);
    CHECK(page_is("power") && shows("Restarting."), "reboot from the menu: %s %s", ui_page(), out);
    run_ms(500);
    CHECK(fake_reboots == 1, "reboot");

    unit(true, true, 3900);
    say("off");
    run_ms(20);
    CHECK(page_is("power") && shows("Switching off."), "off: %s", out);
    shot("power_off");
}

void test_first_start(void)
{
    unit(false, true, 3900);
    CHECK(page_is("setup") && shows("OK erase"), "setup first: %s", ui_page());
    shot("setup");
    press("BACK");
    CHECK(page_is("home"), "BACK leads to the menu: %s", ui_page());
    open_page("settings");
    for (int i = 0; i < 13; i++)
        press("DOWN");
    CHECK(shows("Set up drive") && !shows("Format drive"), "settings without a layout: %s", out);
    press("OK");
    CHECK(page_is("setup"), "set up from the settings: %s", ui_page());
    press("BACK");
    CHECK(page_is("settings"), "and back: %s", ui_page());

    /* values set before the drive exists are stored once it does */
    long before = spi_writes;
    say("set brightness 40");
    say("set battery aa");
    run_ms(2000);
    CHECK(spi_writes == before, "written without a layout");
    open_page("setup");
    press("OK"); /* at once */
    CHECK(job_running() == JOB_NONE && page_is("setup"), "double press: %s", out);
    run_ms(600);
    press("OK");
    CHECK(job_running() == JOB_SETUP && shows("Erasing."), "erasing: %s", out);
    shot("setup_run");
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        run_ms(10);
    run_ms(1500);
    CHECK(app_layout() && page_is("home"), "done: %s", ui_page());
    open_page("settings");
    CHECK(shows("Format drive"), "settings with a layout: %s", out); /* the focus is still there */
    power_on();
    CHECK(settings_get(SET_BRIGHTNESS) == 40 && settings_get(SET_BATTERY) == 1, "kept over the setup: %u %u",
          (unsigned)settings_get(SET_BRIGHTNESS), (unsigned)settings_get(SET_BATTERY));
}

/* a fresh unit has no pack yet: setup, its errors and format are readable all the same */
void test_first_start_no_pack(void)
{
    unit(false, true, 3900);
    memset(spi + OK_ASSETS_OFF, 0xFF, OK_ASSETS_SIZE);
    power_on();
    CHECK(!assets_ok() && page_is("setup"), "setup without the pack: %s", ui_page());
    CHECK(shows("First start") && shows("Everything saved by the old firmware will be erased.") &&
          shows("Cards, settings and passwords cannot be brought back.") && shows("OK erase    BACK not now") &&
          !shows("~"), "%s", out);
    shot("setup_no_pack");
    CHECK(strstr(say("setup"), "needs ok: it erases") != NULL, "%s", out);
    press("BACK");
    open_page("settings");
    for (int i = 0; i < 13; i++)
        press("DOWN");
    CHECK(shows("Set up drive"), "settings: %s", out);

    fail_erase = 0;
    fail_more = true;
    open_page("setup");
    run_ms(600);
    press("OK");
    CHECK(job_running() == JOB_SETUP && shows("Erasing. This takes up to") && shows("Keep the unit switched on.") &&
          !shows("~"), "erasing: %s", out);
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        run_ms(10);
    run_ms(300);
    CHECK(job_error() && shows("Failed: ") && shows("OK try again    BACK") && !shows("~"), "failed: %s", out);
    fail_erase = -1;
    fail_more = false;
    run_ms(600);
    press("OK");
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        run_ms(10);
    run_ms(1500);
    CHECK(app_layout() && !job_error() && page_is("home"), "set up: %s", ui_page());
    CHECK(strstr(say("setup ok"), "already set up") != NULL, "%s", out);
    open_page("format");
    CHECK(shows("Format drive") && shows("All files on the OPENKEY drive will be erased.") &&
          shows("OK format    BACK cancel") && !shows("~"), "format: %s", out);
    run_ms(600);
    press("OK");
    for (int i = 0; i < 100000 && job_running() != JOB_NONE; i++)
        run_ms(10);
    CHECK(!job_error(), "formatted");
}

void test_update_pages(void)
{
    unit(true, true, 3900);
    send_file("new_m", 2);
    run_ms(200);
    CHECK(page_is("update") && shows("Receiving"), "receiving: %s %s", ui_page(), out);
    shot("update_receiving");
    send_file("new_m", 1000);
    run_ms(200);
    CHECK(shows("New:  1.1.0") && shows("OK install"), "ready: %s", out);
    shot("update_ready");
    press("BACK");
    CHECK(page_is("home") && update_state() == UPDATE_IDLE, "cancel: %s", ui_page());

    fake_usb = false;
    fake_mv = 3500;
    send_file("new_m", 1000);
    run_ms(200);
    press("OK"); /* the file has just arrived */
    CHECK(!shows("Not installed"), "at once: %s", out);
    run_ms(600);
    press("OK");
    CHECK(shows("Not installed: battery too low."), "low: %s", out);
    shot("update_refused");
}

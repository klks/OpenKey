/* SPDX-License-Identifier: MIT */
/* UI: the WiFi pages and the password entry. */
#include "ui_test.h"

#include "fake_wifi.h"
#include "wifi.h"

static bool released(void) { return !fake_wifi_pa14() && !fake_wifi_port(); }

static void times_(const char *key, int n)
{
    while (n--)
        press(key);
}

/* from the menu, with a module */
static void start(void)
{
    unit(true, true, 3900);
    fake_wm_start();
}

static void on_scan_list(void)
{
    open_page("wifi_scan");
    run_ms(8000);
}

static void test_module_page(void)
{
    unit(true, true, 3900);
    fake_wm_start();
    fake_wm.fitted = false;
    open_page("settings");
    while (!shows("* WiFi"))
        press("DOWN");
    CHECK(released(), "PA14 free in the settings");
    press("OK");
    CHECK(page_is("wifi") && shows("Looking for the module..."), "%s", out);
    CHECK(fake_wifi_pa14(), "held on the page");
    run_ms(3500);
    CHECK(shows("No WiFi module.") && shows("UPGRADES.md, section 3") && shows("OK try again"), "%s", out);
    CHECK(released(), "released: there is none");
    shot("wifi_none");
    press("OK");
    CHECK(shows("Looking for the module..."), "again: %s", out);
    press("BACK");
    CHECK(page_is("settings") && released() && !wifi_data(), "%s", ui_page());

    start();
    open_page("wifi");
    run_ms(5000);
    CHECK(shows("Module found.") && shows("AT release/V4.18_P2.19.1") && shows("Firmware V4.18_P1.4.4-e15d67b") &&
              shows("Network: none") && shows("OK networks"),
          "%s", out);
    shot("wifi");
    wait_s(120);
    CHECK(fake_wifi_pa14(), "a page keeps the session");
    open_page("home");
    run_ms(100);
    CHECK(released() && !fake_wm.radio, "radio off and released on leaving");
    CHECK(fake_wm_sent("AT+WJAP?\nAT+WAUTOCONN?\nAT+WMODE=0,0\n"), "%s", fake_wm.log);
}

static void test_scan_page(void)
{
    start();
    open_page("wifi_scan");
    run_ms(500);
    CHECK(shows("Looking for networks..."), "%s", out);
    run_ms(9000);
    CHECK(shows("* Loud: -35") && shows("Home: lock -40") && shows("Cafe, upstairs: -60"), "%s", out);
    shot("wifi_scan");
    times_("DOWN", 19);
    CHECK(shows("* far1: lock -91"), "the last: %s", out);
    press("DOWN");
    CHECK(shows("* Loud"), "around: %s", out);
    press("C");
    CHECK(shows("Looking for networks..."), "again: %s", out);
    run_ms(9000);
    CHECK(shows("Loud"), "%s", out);

    start();
    fake_wm.scan_error = 71;
    on_scan_list();
    CHECK(shows("Failed: scan time-out.") && released(), "%s", out);
    shot("wifi_scan_failed");
    fake_wm.scan_error = 0;
    press("C");
    run_ms(9000);
    CHECK(shows("Loud"), "tried again: %s", out);
    press("BACK");
    CHECK(page_is("wifi"), "%s", ui_page());
}

static void test_entry(void)
{
    start();
    on_scan_list();
    press("DOWN"); /* Home */
    press("OK");
    CHECK(page_is("wifi_join") && shows("Home") && shows("0 of 63") && shows("* [a]") && shows("keys abc"), "%s", out);
    press("WRITE");
    CHECK(page_is("wifi_join") && shows("Type the password first."), "%s", out);
    press("OK");
    press("RIGHT");
    press("OK");
    press("DOWN");
    press("OK"); /* b + 10 = l */
    CHECK(shows("abl") && shows("3 of 63") && shows("* [l]"), "%s", out);
    press("C");
    CHECK(shows("2 of 63") && !shows("abl"), "%s", out);
    press("UP");
    press("LEFT");
    CHECK(shows("* [a]"), "%s", out);
    press("LEFT");
    CHECK(shows("* [9]"), "around: %s", out);
    press("UP");
    press("UP");
    press("UP");
    press("UP");
    CHECK(shows("* [9]"), "a column of four: %s", out);
    press("RIGHT");
    press("OTHER");
    CHECK(shows("* [A]") && shows("keys ABC"), "%s", out);
    press("OK");
    press("OTHER");
    CHECK(shows("* [space]"), "%s", out);
    press("RIGHT");
    press("RIGHT");
    press("RIGHT"); /* # */
    press("OK");
    CHECK(shows("abA#") && shows("4 of 63"), "%s", out);
    shot("wifi_join_symbols");
    press("EDIT");
    CHECK(shows("****") && !shows("abA#"), "hidden: %s", out);
    press("EDIT");
    CHECK(shows("abA#"), "shown: %s", out);
    press("OTHER");
    CHECK(shows("keys abc"), "around the sets: %s", out);
    for (int i = 4; i < 70; i++)
        press("OK");
    CHECK(shows("63 of 63") && strlen(wifi_data()->password) == 63, "%s", out);
    shot("wifi_join_long");
    press("BACK");
    CHECK(page_is("wifi_scan") && shows("Home"), "the list is still there: %s", out);
    press("OK");
    CHECK(shows("63 of 63"), "the text too: %s", out);

    /* a " cannot be sent */
    memcpy(wifi_data()->password, "ab\"", 4);
    press("WRITE");
    CHECK(page_is("wifi_join") && shows("Not sent:"), "%s", out);
}

static void type(const char *password)
{
    /* faster than by key */
    memcpy(wifi_data()->password, password, strlen(password) + 1);
}

static void test_join_pages(void)
{
    start();
    on_scan_list();
    press("DOWN");
    press("OK");
    type("wrongpass");
    press("WRITE");
    CHECK(page_is("wifi_info") && shows("Joining") && shows("Home"), "%s", out);
    run_ms(15000);
    CHECK(shows("Not joined: password wrong.") && released(), "%s", out);
    CHECK(!shows("wrongpass"), "%s", out);
    shot("wifi_wrong");
    press("OK");
    CHECK(page_is("wifi_join") && shows("wrongpass"), "to mend it: %s", out);
    type("secret123");
    press("WRITE");
    run_ms(15000);
    CHECK(page_is("wifi_info") && shows("Home") && shows("Address: 192.168.1.23") && shows("Channel: 6") &&
              shows("WPA2 TKIP") && shows("Signal: -50 dBm") && shows("Join at start: no") &&
              shows("OK join at start"),
          "%s", out);
    CHECK(!shows("secret123"), "%s", out);
    shot("wifi_info");
    press("OK");
    run_ms(2000);
    CHECK(shows("Join at start: yes") && fake_wm.autoconn == 1 && shows("OK forget"), "%s", out);
    press("OK");
    run_ms(2000);
    CHECK(shows("Join at start: no") && fake_wm.autoconn == 0, "%s", out);
    press("BACK");
    run_ms(500);
    CHECK(page_is("wifi") && shows("Network: Home"), "%s", out);
    press("RIGHT");
    run_ms(500);
    press("C");
    run_ms(500);
    CHECK(shows("Not joined.") && !fake_wm.radio, "%s", out);
    CHECK(!shows("secret123"), "%s", out);

    /* an open network goes at once */
    start();
    on_scan_list();
    press("OK"); /* Loud */
    CHECK(page_is("wifi_info") && shows("Joining") && shows("Loud"), "%s", out);
    run_ms(15000);
    CHECK(shows("Address: 192.168.1.23") && shows("Loud"), "%s", out);

    /* leaving while it joins */
    start();
    fake_wm.join = FAKE_JOIN_SILENT;
    on_scan_list();
    press("OK");
    run_ms(500);
    open_page("home");
    run_ms(2000);
    CHECK(released() && !fake_wm.radio && !wifi_data(), "%s", fake_wm.log);
}

static void test_by_name(void)
{
    uint32_t used, peak, size;

    start();
    open_page("wifi_join");
    CHECK(shows("Choose a network on the list first."), "%s", out);
    press("OK");
    press("WRITE");
    press("BACK");
    CHECK(page_is("wifi_scan"), "%s", ui_page());
    open_page("wifi_info");
    run_ms(9000);
    CHECK(shows("Join at start:") || shows("Looking"), "%s", out);
    ui_heap(&used, &peak, &size);
    CHECK(peak < HEAP_MOST, "peak %u of %u", peak, size);
    printf("  heap with the WiFi session: peak %u of %u\n", peak, size);
    open_page("home");
}

void test_wifi_pages(void)
{
    test_module_page();
    test_scan_page();
    test_entry();
    test_join_pages();
    test_by_name();
    fake_wm_reset();
}

/* SPDX-License-Identifier: MIT */
/* The WiFi module by command, against the fake of docs/spec/wifi.md. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cmd.h"
#include "fake.h"
#include "fake_plat.h"
#include "fake_test_hw.h"
#include "fake_wifi.h"
#include "hwtest.h"
#include "wifi.h"
#include "wifi_trace.h"
#include "work.h"

static const char *const SECRET = "secret123";
static long checks, failures;

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            if (failures++ < 20) {                            \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
                printf(__VA_ARGS__);                          \
                printf("\n");                                 \
            }                                                 \
        }                                                     \
    } while (0)

static uint32_t took;
static size_t longest_gap;

static void run_ms(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 10) {
        fake_now += 10;
        app_step(fake_now, true);
        if (cmd_busy())
            cmd_step();
    }
}

static const char *say(const char *line)
{
    uint32_t start = fake_now, at = fake_now;
    size_t seen = 0;

    out_len = 0;
    out[0] = 0;
    longest_gap = 0;
    while (*line)
        cmd_byte((uint8_t)*line++);
    cmd_byte('\n');
    while (cmd_busy() && fake_now - start < 120000) {
        run_ms(10);
        if (out_len != seen) {
            seen = out_len;
            at = fake_now;
        }
        if (fake_now - at > longest_gap)
            longest_gap = fake_now - at;
    }
    took = fake_now - start;
    CHECK(!cmd_busy(), "never answered");
    CHECK(longest_gap <= 2000, "silent for %u ms", (unsigned)longest_gap);
    return out;
}

static bool has(const char *s) { return strstr(out, s) != NULL; }

static bool released(void) { return !fake_wifi_pa14() && !fake_wifi_port(); }

static void fresh(void)
{
    wifi_abort();
    fake_plat_reset();
    fake_test_hw_reset();
    fake_now = 1000;
    app_init();
    cmd_init();
}

static void unit(void)
{
    fresh();
    fake_wm_start();
}

static void test_presence(void)
{
    /* nothing fitted: silence */
    unit();
    fake_wm.fitted = false;
    CHECK(released(), "PA14 is not taken at start");
    say("wifi");
    CHECK(has("module none") && has("UPGRADES") && has("ok\r\n"), "%s", out);
    CHECK(took >= 3000 && took < 3200, "listens 3 s: %u", (unsigned)took);
    CHECK(!fake_wm.log[0], "nothing is sent: %s", fake_wm.log);
    CHECK(released(), "released");
    say("wifi scan");
    CHECK(has("error no WiFi module"), "%s", out);
    CHECK(!fake_wm.log[0] && released(), "%s", fake_wm.log);

    /* found, echo on */
    unit();
    say("wifi");
    CHECK(has("module found") && has("at release/V4.18_P2.19.1") && has("firmware V4.18_P1.4.4-e15d67b"), "%s", out);
    CHECK(has("status not joined") && has("auto off") && has("ok\r\n"), "%s", out);
    CHECK(fake_wm.resets == 1, "reset once: %u", (unsigned)fake_wm.resets);
    CHECK(!strncmp(fake_wm.log, "+++\nATE0\nAT\nAT+GMR\nAT+WJAP?\n", 27), "%s", fake_wm.log);
    CHECK(fake_wifi_pa14(), "held while in use");
    run_ms(WIFI_IDLE_MS - 2000);
    CHECK(fake_wifi_pa14(), "still in use");
    run_ms(5000);
    CHECK(released() && !wifi_data(), "released when idle");
    CHECK(fake_wm_sent("AT+WAUTOCONN?\nAT+WMODE=0,0\n"), "radio off first: %s", fake_wm.log);

    /* left in transparent mode */
    unit();
    fake_wm.transparent = true;
    say("wifi");
    CHECK(has("module found") && has("status"), "%s", out);

    /* a banner and nothing else */
    unit();
    fake_wm.deaf = true;
    say("wifi");
    CHECK(has("error the module does not answer"), "%s", out);
    CHECK(released(), "released");
}

static void test_scan(void)
{
    unit();
    say("wifi scan");
    CHECK(has("ok\r\n") && !has("error"), "%s", out);
    CHECK(fake_wm.mask == 0x1F, "mask %u", (unsigned)fake_wm.mask);
    CHECK(fake_wm_sent("AT+WMODE=1,1\nAT+WSCANOPT=0x1F\nAT+WSCAN\n"), "%s", fake_wm.log);
    const wifi_t *w = wifi_data();
    CHECK(w && w->count == WIFI_NETS, "count %u", w ? w->count : 0);
    CHECK(has("-35 open Loud\r\n-40 lock Home\r\n-55 lock Mixed\r\n-60 open Cafe, upstairs\r\n"), "%s", out);
    CHECK(has("-75 lock a,b,c") && has("-70 lock Three"), "commas, WPA3: %s", out);
    CHECK(!has("Fast5") && !has("-30 ") && !has("-48") && !has("-90"), "5 GHz, hidden, twins: %s", out);
    CHECK(has("-91 lock far1") && !has("far2"), "only the 20 strongest: %s", out);
    int homes = 0;
    for (const char *p = out; (p = strstr(p, "Home")) != NULL; p++)
        homes++;
    CHECK(homes == 1, "once: %d", homes);

    unit();
    fake_wm.busy = 2;
    say("wifi scan");
    CHECK(has("Loud") && has("ok\r\n"), "busy twice: %s", out);

    unit();
    fake_wm.busy = 100;
    say("wifi scan");
    CHECK(has("error the module stays busy") && released(), "%s", out);

    unit();
    fake_wm.scan_error = 71;
    say("wifi scan");
    CHECK(has("error scan time-out"), "%s", out);
    CHECK(released(), "released on an error");
    CHECK(fake_wm_sent("AT+WSCAN\nAT+WMODE=0,0\n") && !fake_wm.radio, "radio off: %s", fake_wm.log);
}

static int count_of(const char *s, const char *part)
{
    int n = 0;

    for (; (s = strstr(s, part)) != NULL; s++)
        n++;
    return n;
}

static void test_slow_scans(void)
{
    /* silent for a long time, then all of it */
    for (uint32_t delay = 6000; delay <= 12000; delay += 6000) {
        unit();
        say("wifi");
        fake_wm.scan_delay = delay;
        fake_wm.row_ms = 20; /* 15 s in all */
        say("wifi scan");
        CHECK(has("Loud") && has("ok\r\n") && !has("error") && took > delay, "%u ms: %s", (unsigned)delay, out);
    }
    /* rows over 8 s */
    unit();
    fake_wm.row_ms = 320;
    say("wifi scan");
    CHECK(has("Loud") && has("far1") && !has("error"), "spread: %s", out);
    CHECK(took > 8000, "%u ms", (unsigned)took);
    say("wifi trace");
    CHECK(has("scan < 22 more rows") || has("more rows, the last now"), "%s", out);

    /* 15 s in all, however long it was busy */
    unit();
    fake_wm.busy = 5;
    fake_wm.scan_delay = 20000;
    say("wifi scan");
    CHECK(has("error scan time-out") && took < 5000 + 15000 + 3000, "%u ms: %s", (unsigned)took, out);
    CHECK(count_of(fake_wm.log, "AT+WSCAN\n") == 6, "%s", fake_wm.log);

    /* an answer between 3 s and the limit ends well, also of a single command */
    for (uint32_t delay = 3100; delay <= 4700; delay += 800) {
        unit();
        say("wifi");
        fake_wm.scan_delay = delay;
        fake_wm.row_ms = 5;
        say("wifi raw AT+WSCAN");
        CHECK(has("\r\nOK\r\nok\r\n") && !has("error"), "%u ms: %s", (unsigned)delay, out);
    }
}

static char traced[128];

static void keep_line(const char *line)
{
    snprintf(traced, sizeof traced, "%s", line);
}

static void test_trace(void)
{
    unit();
    say("wifi trace");
    CHECK(!strcmp(out, "ok\r\n") && released(), "nothing yet, no pin taken: %s", out);
    say("wifi scan");
    say("wifi trace");
    CHECK(released() || fake_wifi_pa14(), "no change");
    CHECK(has("scan < 1,<4 chars>,6,WPA2 TKIP") && !has("Home") && has("more rows"), "%s", out);
    CHECK(has(" mode > AT+WMODE=1,1") && has(" mode < OK") && has(" opt < +WSCANOPT:0x1f"), "%s", out);
    CHECK(count_of(out, "\r\n") <= 25, "24 lines: %s", out);
    say("wifi trace names");
    CHECK(has("1,Home,6,"), "%s", out);

    unit();
    say("wifi join Home secret123");
    say("wifi trace");
    CHECK(has("AT+WJAP=<4 chars>,***") && has("info < (hidden)"), "a line with the password: %s", out);
    CHECK(!has(SECRET) && !has("Home"), "%s", out);
    say("wifi trace names");
    CHECK(has("AT+WJAP=Home,***") && !has(SECRET), "%s", out);
    say("wifi info");
    say("wifi trace names");
    CHECK(has("+WJAP:3,(hidden)") && !has(SECRET), "%s", out);

    unit();
    say("wifi join Nowhere secret123");
    say("wifi trace");
    CHECK(has("AT+WSCAN=<7 chars>") && !has("Nowhere") && !has(SECRET), "%s", out);

    unit();
    say("wifi raw AT+WJAP=\"Home\",\"secret123\"");
    say("wifi trace names");
    CHECK(has("AT+WJAP=(hidden)") && !has(SECRET), "%s", out);
    say("wifi raw AT+WAUTOCONN=1,Home,secret123");
    say("wifi trace names");
    CHECK(!has(SECRET), "%s", out);
    say("wifi trace all");
    CHECK(has("error wifi trace [names]"), "%s", out);

    /* BSSIDs are hidden like names, also one the line's end cuts */
    unit();
    say("wifi scan");
    say("wifi trace");
    CHECK(has("<mac>") && !has("aa:bb") && !has(":00:11:"), "%s", out);
    say("wifi trace names");
    CHECK(has("aa:bb:") && !has("<mac>"), "%s", out);
    static const char *const macs[] = {"AT+WSCAN=aa:bb:cc:00:11:22", "AT+WSCAN=\"Home\",\"AA:BB:CC:00:11:22\""};
    for (uint32_t i = 0; i < 2; i++) {
        unit();
        char line[96];
        snprintf(line, sizeof line, "wifi raw %s", macs[i]);
        say(line);
        say("wifi trace");
        CHECK(!has("cc:00") && !has("CC:00"), "%s", out);
    }
    for (uint32_t pad = 0; pad <= TRACE_TEXT; pad++) {
        char text[96], want[] = "de:ad:be:ef:00:01";
        wifi_trace_reset();
        snprintf(text, sizeof text, "%.*s%s,%s", (int)pad, "........................................", want, want);
        wifi_trace_add("t", '<', text);
        traced[0] = 0;
        wifi_trace_say(false, keep_line);
        CHECK(!strstr(traced, "de") && !strstr(traced, "ad:") && (pad == TRACE_TEXT || strstr(traced, "<mac>")),
              "%u: %s", (unsigned)pad, traced);
        traced[0] = 0;
        wifi_trace_say(true, keep_line);
        CHECK(pad > TRACE_TEXT - 6u || strstr(traced, "de:ad"), "%u: %s", (unsigned)pad, traced);
    }

    /* a time limit of its own */
    unit();
    say("wifi");
    fake_wm.scan_delay = 8000;
    say("wifi raw AT+WSCAN");
    CHECK(has("error no answer") && took < 7000, "%u ms: %s", (unsigned)took, out);
    unit();
    say("wifi");
    fake_wm.scan_delay = 8000;
    say("wifi raw 20 AT+WSCAN");
    CHECK(has("+WSCAN:index") && has("\r\nOK\r\nok\r\n") && took > 8000, "%u ms: %s", (unsigned)took, out);
    fake_wm.busy = 1;
    say("wifi raw 20 AT+WSCAN");
    CHECK(has("[Busy]Cmd running"), "shown, not retried: %s", out);
    unit();
    say("wifi raw 31 AT");
    CHECK(has("error 1 to 30 seconds") && !fake_wm.log[0], "%s", out);
    say("wifi raw 0 AT");
    CHECK(has("error 1 to 30 seconds"), "%s", out);
    say("wifi raw 5");
    CHECK(has("error wifi raw"), "%s", out);
}


static void test_join(void)
{
    unit();
    say("wifi join Home secret123");
    CHECK(has("status joined") && has("network Home") && has("ip 192.168.1.23") && has("channel 6") &&
              has("security WPA2 TKIP") && has("signal -50 dBm") && has("auto off") && has("ok\r\n"),
          "%s", out);
    CHECK(!has(SECRET), "the password is never shown: %s", out);
    CHECK(fake_wm_sent("AT+WMODE=1,1\nAT+WSCANOPT=0x1F\nAT+WSCAN=Home\nAT+WJAP=\"Home\",\"secret123\"\nAT+WJAP?\n"),
          "%s", fake_wm.log);
    CHECK(wifi_data() && !wifi_data()->password[0], "forgotten after the join");
    CHECK(!fake_wm.autoconn, "not stored unasked");
    CHECK(took < 15000, "no step waits for its time limit: %u", (unsigned)took);
    say("wifi info");
    CHECK(has("status joined") && !has(SECRET), "%s", out);
    say("wifi raw AT+WJAP?");
    CHECK(has("+WJAP:3,(hidden)") && !has(SECRET) && has("ok\r\n"), "%s", out);
    say("wifi auto on");
    CHECK(has("ok\r\n") && fake_wm.autoconn == 1, "%s", out);
    say("wifi auto off");
    CHECK(has("ok\r\n") && fake_wm.autoconn == 0, "%s", out);
    say("wifi leave");
    CHECK(has("ok\r\n") && !fake_wm.radio && released(), "%s", out);

    /* stored only a moment after the join */
    unit();
    say("wifi join Home secret123");
    uint32_t done = fake_now;
    say("wifi auto on");
    CHECK(fake_wm.autoconn == 1 && fake_now - done >= 800, "after %u ms: %s %s", (unsigned)(fake_now - done), out, fake_wm.log);

    unit();
    say("wifi join \"Cafe, upstairs\"");
    CHECK(has("status joined") && has("network Cafe, upstairs"), "open, with a comma: %s", out);
    CHECK(fake_wm_sent("AT+WSCAN=\"Cafe, upstairs\"\nAT+WJAP=\"Cafe, upstairs\",\"\"\n"), "%s", fake_wm.log);

    unit();
    say("wifi join a,b,c secret123");
    CHECK(has("network a,b,c"), "%s", out);

    unit();
    say("wifi join Home wrongpass");
    CHECK(has("error password wrong") && released() && !fake_wm.radio && !has("wrongpass"), "%s", out);

    unit();
    say("wifi join Nowhere secret123");
    CHECK(has("error network not found") && released(), "%s", out);

    unit();
    fake_wm.join = FAKE_JOIN_SILENT;
    say("wifi join Home secret123");
    CHECK(has("error join time-out") && released() && took > 30000, "%s %u", out, (unsigned)took);

    unit();
    fake_wm.join = FAKE_JOIN_NO_EVENTS;
    say("wifi join Home secret123");
    CHECK(has("error join time-out") && released(), "%s", out);

    unit();
    fake_wm.busy = 3;
    say("wifi join Home secret123");
    CHECK(has("status joined"), "%s", out);

    /* refused before anything is sent */
    unit();
    say("wifi join Home pa\"ss");
    CHECK(has("error a \" or a newline cannot be sent") && !fake_wm.log[0] && released(), "%s", out);
    say("wifi join abcdefghijklmnopqrstuvwxyz0123456 x");
    CHECK(has("error too long"), "%s", out);
    say("wifi join");
    CHECK(has("error wifi join"), "%s", out);
    say("wifi join \"open quote");
    CHECK(has("error quotes"), "%s", out);

    unit();
    say("wifi auto on");
    CHECK(has("error not joined") && !fake_wm.autoconn && released(), "%s", out);
}

static void test_raw(void)
{
    static const char *const refused[] = {
        "AT+OTA", "at+ota=1", "AT+RESTORE", "AT+RST", "AT+DOWNLOAD", "AT+STAINFO?", "AT+WDISCONNECT",
        "AT+SYSMSG=0", "AT+WJAPX", "hello"};

    unit();
    for (uint32_t i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        char line[64];
        snprintf(line, sizeof line, "wifi raw %s", refused[i]);
        say(line);
        CHECK(has("error refused"), "%s: %s", refused[i], out);
    }
    CHECK(!fake_wm.log[0] && released(), "nothing sent: %s", fake_wm.log);
    say("wifi raw AT+GMR");
    CHECK(has("at version:release/V4.18_P2.19.1") && has("\r\nOK\r\nok\r\n"), "%s", out);
    say("wifi raw AT+HELP");
    CHECK(has("AT+WJAP\r\nOK\r\nok\r\n"), "bursts: %s", out);
    say("wifi raw at+wmode=1,1");
    CHECK(has("ok\r\n") && fake_wm.radio, "%s", out);
    say("wifi raw AT+WSCAN=Home");
    CHECK(has("1,Home\r\n") && has("ok\r\n"), "the stored mask: %s", out);
    CHECK(!fake_wm_sent("OTA") && !fake_wm_sent("RESTORE"), "%s", fake_wm.log);
}

static void test_others(void)
{
    /* the hardware test takes the port over */
    unit();
    say("wifi");
    CHECK(fake_wifi_pa14(), "held");
    fake_wm.on = false;
    CHECK(!hwtest_start(T_WIFI), "test");
    CHECK(!wifi_data(), "session over");
    say("wifi scan");
    CHECK(has("error busy"), "%s", out);
    run_ms(5000);
    CHECK(released(), "given back");

    /* the work area goes to another: the session ends first */
    unit();
    say("wifi");
    work_take(WORK_LIST);
    CHECK(!wifi_data() && released() && !fake_wm.radio, "ended: %s", out);
    say("wifi scan");
    CHECK(has("Loud"), "and starts again: %s", out);

    /* switching off gives the pin back */
    unit();
    say("wifi");
    app_later(ACTION_OFF);
    run_ms(1000);
    CHECK(released() && !fake_wm.radio, "off");

    /* out of the way of a restart */
    unit();
    app_later(ACTION_REBOOT);
    say("wifi scan");
    CHECK(has("error busy") && released(), "%s", out);
}

int wifi_suite(void)
{
    test_presence();
    test_scan();
    test_slow_scans();
    test_trace();
    test_join();
    test_raw();
    test_others();
    wifi_abort();
    printf("  wifi: %ld checks, %ld failures\n", checks, failures);
    return failures != 0;
}

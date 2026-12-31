/* SPDX-License-Identifier: MIT */
/* wifi [scan|join|info|leave|auto|raw]: each waits for the module and then answers. */
#include "cmd_wifi.h"

#include <stdio.h>
#include <string.h>

#include "cmd_int.h"
#include "plat.h"
#include "text.h"
#include "wifi.h"
#include "wifi_trace.h"

#define ALIVE_MS 1500u /* a command is never silent longer */

static wifi_op_t asked;
static uint32_t said_at;

/* the next word, or the text between quotes; NULL: none. *bad: a quote is open */
static char *word(char **s, bool *bad)
{
    char *p = *s, *start;

    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p)
        return NULL;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"')
            p++;
        if (!*p || (p[1] && p[1] != ' ' && p[1] != '\t'))
            *bad = true;
    } else {
        start = p;
        while (*p && *p != ' ' && *p != '\t')
            p++;
    }
    if (*p)
        *p++ = 0;
    *s = p;
    return start;
}

static void printable(char *to, size_t size, const char *s)
{
    ok_snprintf(to, size, "%s", s);
    for (; *to; to++) {
        if ((unsigned char)*to < 0x20 || (unsigned char)*to == 0x7F)
            *to = '?';
    }
}

bool cmd_wifi_start(char *rest)
{
    const char *why = NULL;
    bool bad = false;
    char *sub = word(&rest, &bad);

    if (sub && !strcmp(sub, "trace")) {
        char *a = word(&rest, &bad), *more = word(&rest, &bad);
        if (more || (a && strcmp(a, "names"))) {
            cmd_done(T("wifi trace [names]"));
        } else {
            wifi_trace_say(a != NULL, cmd_print);
            cmd_done(NULL);
        }
        return false;
    }
    if (sub && !strcmp(sub, "raw")) {
        uint32_t seconds = 0;
        while (*rest == ' ' || *rest == '\t')
            rest++;
        if (*rest >= '0' && *rest <= '9') {
            char *t = word(&rest, &bad);
            if (!cmd_number(t, WIFI_RAW_MOST, &seconds) || !seconds)
                why = T("1 to 30 seconds");
            while (*rest == ' ' || *rest == '\t')
                rest++;
        }
        if (!why)
            why = *rest ? wifi_raw(rest, seconds, cmd_print) : T("wifi raw [seconds] <AT command>");
        asked = WOP_RAW;
    } else {
        char *a = word(&rest, &bad), *b = word(&rest, &bad), *more = word(&rest, &bad);

        if (bad) {
            why = T("quotes do not match");
        } else if (!sub || !strcmp(sub, "info")) {
            why = a ? T("too many words") : sub ? wifi_info() : wifi_open();
            asked = sub ? WOP_INFO : WOP_OPEN;
        } else if (!strcmp(sub, "scan")) {
            why = a ? T("too many words") : wifi_scan();
            asked = WOP_SCAN;
        } else if (!strcmp(sub, "join")) {
            why = !a || more ? T("wifi join <ssid> [password]") : wifi_join(a, b ? b : "");
            asked = WOP_JOIN;
        } else if (!strcmp(sub, "leave")) {
            why = a ? T("too many words") : wifi_leave();
            asked = WOP_LEAVE;
        } else if (!strcmp(sub, "auto")) {
            if (!a || b || (strcmp(a, "on") && strcmp(a, "off")))
                why = T("wifi auto on|off");
            else
                why = wifi_auto(!strcmp(a, "on"));
            asked = WOP_AUTO;
        } else {
            why = T("wifi [scan|join|info|leave|auto|raw|trace]");
        }
    }
    if (why) {
        cmd_done(why);
        return false;
    }
    cmd_acted();
    said_at = plat_millis();
    return true;
}

static void say_network(const wifi_t *w)
{
    char ssid[WIFI_SSID_MAX + 1];

    if (!w->known)
        return;
    cmd_printfl(T("status %s"), wifi_status_text(w->status));
    if (w->status == 3) {
        printable(ssid, sizeof ssid, w->ssid);
        cmd_printfl(T("network %s"), ssid);
        cmd_printfl("ip %s", w->ip);
        cmd_printfl(T("channel %u"), w->channel);
        cmd_printfl(T("security %s"), w->security);
        if (w->rssi)
            cmd_printfl(T("signal %d dBm"), w->rssi);
    }
    if (w->autojoin >= 0)
        cmd_printfl(T("auto %s"), w->autojoin ? "on" : T("off"));
}

static void say_module(const wifi_t *w)
{
    wifi_module_t m = wifi_module();

    cmd_printfl(T("module %s"), m == WIFI_FOUND ? T("found") : m == WIFI_ABSENT ? T("none") : T("unknown"));
    if (m == WIFI_ABSENT)
        cmd_print(WIFI_HINT);
    if (w && m == WIFI_FOUND) {
        cmd_printfl("at %s", w->at);
        cmd_printfl(T("firmware %s"), w->firmware);
        say_network(w);
    }
}

bool cmd_wifi_step(void)
{
    /* a failure is told once the radio is off */
    if (wifi_busy()) {
        if (plat_millis() - said_at >= ALIVE_MS) {
            said_at = plat_millis();
            cmd_print(T("wait"));
        }
        return false;
    }
    const wifi_t *w = wifi_data();
    const char *why = wifi_error();

    if (asked == WOP_OPEN) {
        say_module(w);
        if (wifi_module() == WIFI_ABSENT)
            why = NULL;
    } else if (!why && !w) {
        why = T("stopped");
    } else if (!why) {
        if (asked == WOP_SCAN) {
            for (uint32_t i = 0; i < w->count; i++) {
                char ssid[WIFI_SSID_MAX + 1];
                printable(ssid, sizeof ssid, w->net[i].ssid);
                cmd_printfl("%d %s %s", w->net[i].rssi, w->net[i].open ? T("open") : T("lock"), ssid);
            }
        } else if (asked == WOP_JOIN || asked == WOP_INFO) {
            say_network(w);
        }
    }
    cmd_done(why);
    return true;
}

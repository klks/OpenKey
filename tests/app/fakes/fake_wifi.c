/* SPDX-License-Identifier: MIT */
#include "fake_wifi.h"

#include <stdio.h>
#include <string.h>

#include "fake_plat.h"

#define CHUNKS 64u
#define ROW_MS 200u /* between two rows of a scan */

fake_wm_t fake_wm;

static struct {
    char text[240];
    uint32_t at;
} said[CHUNKS];
static uint32_t head, tail, pos;
static bool powered, low, booted;
static char line[256], fresh[40], joined[40], secret[80];
static uint32_t length;

/* ssid, channel, security, rssi */
static const struct {
    const char *ssid;
    int ch;
    const char *security;
    int rssi;
} air[] = {
    {"Home", 6, "WPA2 TKIP", -48},        {"Cafe, upstairs", 1, "Open", -60},
    {"Home", 11, "WPA2 TKIP", -40},       {"", 3, "WPA2 AES", -30},
    {"Fast5", 36, "WPA2 AES", -20},       {"Mixed", 9, "WPA2 PSK/WPA3 SAE", -55},
    {"Three", 7, "WPA3-ASE AES", -70},    {"a,b,c", 2, "WPA AES", -75},
    {"Home", 1, "WPA2 TKIP", -90},        {"n01", 1, "WPA AES", -61},
    {"n02", 1, "WPA AES", -62},           {"n03", 1, "WPA AES", -63},
    {"n04", 1, "WPA AES", -64},           {"n05", 1, "WPA AES", -65},
    {"n06", 1, "WPA AES", -66},           {"n07", 1, "WPA AES", -67},
    {"n08", 1, "WPA AES", -68},           {"n09", 1, "WPA AES", -69},
    {"n10", 1, "WPA AES", -71},           {"n11", 1, "WPA AES", -72},
    {"n12", 1, "WPA AES", -73},           {"n13", 1, "WPA AES", -74},
    {"far1", 1, "WPA AES", -91},          {"far2", 1, "WPA AES", -92},
    {"Loud", 13, "Open", -35},
};
#define AIR (sizeof air / sizeof air[0])

static void say(uint32_t in_ms, const char *text)
{
    if (tail - head >= CHUNKS)
        return;
    uint32_t at = fake_now + in_ms;
    if (tail != head && (int32_t)(at - said[(tail - 1) % CHUNKS].at) < 0)
        at = said[(tail - 1) % CHUNKS].at;
    snprintf(said[tail % CHUNKS].text, sizeof said[0].text, "%s", text);
    said[tail++ % CHUNKS].at = at;
}

static void clear(void)
{
    head = tail = pos = 0;
    length = 0;
}

void fake_wm_reset(void)
{
    memset(&fake_wm, 0, sizeof fake_wm);
    powered = low = booted = false;
    fresh[0] = joined[0] = secret[0] = 0;
    clear();
}

void fake_wm_start(void)
{
    fake_wm_reset();
    fake_wm.on = fake_wm.fitted = true;
    fake_wm.password = "secret123";
    fake_wm.mask = 1; /* as the vendor's program left it */
}

static void boot(void)
{
    if (!fake_wm.fitted)
        return;
    booted = true;
    fake_wm.echo = true;
    fake_wm.radio = false;
    fake_wm.status = 0;
    fresh[0] = 0;
    clear();
    say(300, "\r\narch:BL602 Ai-Thinker Combo\r\n");
    say(200, "OK\r\nready?\r\n"); /* a stale OK */
}

void fake_wm_open(void) { clear(); }

void fake_wm_power(bool on)
{
    powered = on;
    if (!on)
        booted = false; /* the internal pull-down holds it in reset */
}

void fake_wm_nrst(bool is_low)
{
    if (low && !is_low && powered) {
        fake_wm.resets++;
        boot();
    }
    low = is_low;
    if (low) {
        booted = false;
        clear();
    }
}

bool fake_wm_sent(const char *part)
{
    return strstr(fake_wm.log, part) != NULL;
}

static void ok(uint32_t ms) { say(ms, "\r\nOK\r\n"); }

static void error(uint32_t ms, const char *cmd, int code)
{
    char s[48];

    snprintf(s, sizeof s, "\r\n+%s:%d\r\nERROR\r\n", cmd, code);
    say(ms, s);
}

static void row(uint32_t n, uint32_t i, uint32_t start)
{
    char s[200];
    int o = snprintf(s, sizeof s, "%u", (unsigned)n);

    if (fake_wm.mask & 1)
        o += snprintf(s + o, sizeof s - o, ",%s", air[i].ssid);
    if (fake_wm.mask & 2)
        o += snprintf(s + o, sizeof s - o, ",%d", air[i].ch);
    if (fake_wm.mask & 4)
        o += snprintf(s + o, sizeof s - o, ",%s", air[i].security);
    if (fake_wm.mask & 8)
        o += snprintf(s + o, sizeof s - o, ",%d", air[i].rssi);
    if (fake_wm.mask & 16)
        o += snprintf(s + o, sizeof s - o, ",aa:bb:cc:00:11:%02x", (unsigned)i);
    snprintf(s + o, sizeof s - o, "\r\n");
    say(start + n * (fake_wm.row_ms ? fake_wm.row_ms : ROW_MS), s);
}

static bool busy(void)
{
    if (!fake_wm.busy)
        return false;
    fake_wm.busy--;
    say(20, "[Busy]Cmd running\r\n");
    return true;
}

static void scan(const char *only)
{
    if (busy())
        return;
    if (fake_wm.scan_error) {
        char s[24];
        say(20, "+WSCAN:index,SSID,CH,SECURITY,RSSI,BSSID\r\n");
        snprintf(s, sizeof s, "+WSCAN:%u\r\nERROR\r\n", (unsigned)fake_wm.scan_error);
        say(500, s);
        return;
    }
    uint32_t start = fake_wm.scan_delay ? fake_wm.scan_delay : 20;
    say(start, "+WSCAN:index,SSID,CH,SECURITY,RSSI,BSSID\r\n");
    uint32_t n = 0;
    for (uint32_t i = 0; i < AIR; i++) {
        if (only && strcmp(air[i].ssid, only))
            continue;
        row(++n, i, start);
        if (i == 2)
            say(10, "+EVENT:WIFI_DISCONNECT\r\n");
    }
    say(10, "+EVENT:WIFI_SCAN_DONE\r\n");
    ok(50);
}

/* AT+WJAP="ssid","password" */
static void join(const char *args)
{
    char ssid[40] = "", password[80] = "";

    if (busy())
        return;
    if (sscanf(args, "\"%39[^\"]\",\"%79[^\"]\"", ssid, password) < 1) {
        error(20, "WJAP", 4);
        return;
    }
    if (strcmp(ssid, fresh) || !fake_wm.radio) {
        error(100, "WJAP", 69); /* no scan just before */
        return;
    }
    if (fake_wm.join == FAKE_JOIN_SILENT)
        return;
    bool open = false;
    for (uint32_t i = 0; i < AIR; i++)
        open |= !strcmp(air[i].ssid, ssid) && !strcmp(air[i].security, "Open");
    if (fake_wm.join == FAKE_JOIN_WRONG || (!open && strcmp(password, fake_wm.password))) {
        error(1500, "WJAP", 45);
        return;
    }
    snprintf(joined, sizeof joined, "%s", ssid);
    snprintf(secret, sizeof secret, "%s", password);
    ok(1000);
    if (fake_wm.join == FAKE_JOIN_NO_EVENTS)
        return;
    fake_wm.status = 3;
    say(2000, "+EVENT:WIFI_CONNECT\r\n");
    say(1000, "+EVENT:WIFI_GOT_IP\r\n");
}

static void command(const char *s)
{
    char answer[240];

    if (fake_wm.echo) {
        snprintf(answer, sizeof answer, "%s\r\r\n", s);
        say(5, answer);
    }
    /* names are case insensitive */
    char upper[256];
    size_t name = strcspn(s, "=?");
    snprintf(upper, sizeof upper, "%s", s);
    for (size_t i = 0; i < name; i++)
        if (upper[i] >= 'a' && upper[i] <= 'z')
            upper[i] -= 32;
    s = upper;
    if (strncmp(s, "AT+WSCAN", 8) && strncmp(s, "AT+WJAP=", 8))
        fresh[0] = 0;
    if (!strcmp(s, "AT")) {
        ok(20);
    } else if (!strcmp(s, "ATE0")) {
        fake_wm.echo = false;
        ok(20);
    } else if (!strcmp(s, "ATE1")) {
        fake_wm.echo = true;
        ok(20);
    } else if (!strcmp(s, "AT+HELP")) {
        say(100, "AT+WMODE\r\nAT+WSCAN\r\n");
        say(1500, "AT+WJAP\r\nOK\r\n");
    } else if (!strcmp(s, "AT+GMR")) {
        say(20, "at version:release/V4.18_P2.19.1\r\nsdk version:release_bl_iot_sdk_1.6.36\r\n"
                "firmware version:V4.18_P1.4.4-e15d67b\r\n");
        ok(1);
    } else if (!strncmp(s, "AT+WMODE=", 9)) {
        fake_wm.radio = s[9] != '0';
        if (!fake_wm.radio) {
            fake_wm.status = 0;
            fresh[0] = 0;
        }
        ok(50);
    } else if (!strncmp(s, "AT+WSCANOPT=", 12)) {
        unsigned m = 0;
        sscanf(s + 12, "%i", (int *)&m);
        fake_wm.mask = m;
        say(20, "+WSCANOPT:0x1f\r\n");
        ok(1);
    } else if (!strcmp(s, "AT+WSCAN")) {
        scan(NULL);
        fresh[0] = 0;
    } else if (!strncmp(s, "AT+WSCAN=", 9)) {
        char name[40];
        const char *a = s + 9;
        snprintf(name, sizeof name, "%.*s", (int)(strlen(a) - 2 * (*a == '"')), a + (*a == '"'));
        bool was_busy = fake_wm.busy > 0;
        scan(name);
        /* kept for the join only with the mode saved */
        bool there = false;
        for (uint32_t i = 0; i < AIR; i++)
            there |= !strcmp(air[i].ssid, name);
        if (there && !was_busy && fake_wm_sent("AT+WMODE=1,1"))
            snprintf(fresh, sizeof fresh, "%s", name);
    } else if (!strncmp(s, "AT+WJAP=", 8)) {
        join(s + 8);
    } else if (!strcmp(s, "AT+WJAP?")) {
        bool up = fake_wm.status == 3;
        snprintf(answer, sizeof answer, "+WJAP:%u,%s,%s,%s,%s,11:22:33:44:55:66,6,%s,%s\r\n",
                 (unsigned)fake_wm.status, joined, secret, up ? "aa:bb:cc:00:11:02" : "00:00:00:00:00:00",
                 "WPA2 TKIP", up ? "192.168.1.23" : "0.0.0.0", up ? "192.168.1.1" : "0.0.0.0");
        say(30, answer);
        ok(1);
    } else if (!strcmp(s, "AT+WRSSI")) {
        say(20, "+WRSSI:-50\r\n");
        ok(1);
    } else if (!strcmp(s, "AT+WAUTOCONN?")) {
        say(20, fake_wm.autoconn ? "+WAUTOCONN:1\r\n" : "+WAUTOCONN:0\r\n");
        ok(1);
    } else if (!strncmp(s, "AT+WAUTOCONN=", 13)) {
        fake_wm.autoconn = s[13] == '1';
        ok(50);
    } else {
        snprintf(answer, sizeof answer, "Unknown cmd:%.100s\r\n", s);
        say(20, answer);
    }
}

void fake_wm_send(const char *s)
{
    for (; *s; s++) {
        if (length < sizeof line - 1)
            line[length++] = *s;
        line[length] = 0;
        if (!strcmp(line, "+++")) {
            strcat(fake_wm.log, "+++\n");
            if (booted && fake_wm.transparent) {
                fake_wm.transparent = false;
                length = 0;
            }
        }
        if (*s != '\n')
            continue;
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r'))
            line[--length] = 0;
        /* what was not a mode switch stays in front of the next line */
        const char *cmd = !strncmp(line, "+++", 3) ? line + 3 : line;
        if (strlen(fake_wm.log) + length + 2 < sizeof fake_wm.log) {
            strcat(fake_wm.log, cmd);
            strcat(fake_wm.log, "\n");
        }
        if (booted && !fake_wm.deaf && !fake_wm.transparent)
            command(line);
        length = 0;
    }
}

int fake_wm_read(void)
{
    if (head == tail || (int32_t)(fake_now - said[head % CHUNKS].at) < 0)
        return -1;
    char c = said[head % CHUNKS].text[pos++];
    if (!said[head % CHUNKS].text[pos]) {
        head++;
        pos = 0;
    }
    return (uint8_t)c;
}

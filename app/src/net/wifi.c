/* SPDX-License-Identifier: MIT */
/* Commands and answers: docs/spec/wifi.md, section 7 first. */
#include "wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "plat.h"
#include "text.h"
#include "wifi_hw.h"
#include "wifi_trace.h"
#include "work.h"

#define RESET_MS  10u
#define LISTEN_MS 3000u /* no byte by then: no module */
#define BANNER_MS 2000u /* of silence after the banner */
#define BOOT_MS   5000u /* at most */
#define PLUS_MS   300u
#define AT_MS     1000u
#define SHORT_MS  2000u
#define ASK_MS    3000u
#define RAW_MS    5000u
#define SCAN_MS   15000u /* from AT+WSCAN, busy or not */
#define JOIN_MS   30000u
#define OFF_MS    1000u
#define SAVE_MS   1000u /* from the join to AT+WAUTOCONN=1 */
#define BUSY_MS   1000u
#define BUSY_MOST 10u
#define MASK      "AT+WSCANOPT=0x1F" /* every field: it is stored in the module */

typedef enum {
    S_IDLE, S_RESET, S_LISTEN, S_PLUS, S_ATE0, S_AT, S_GMR, S_MODE, S_OPT, S_SCAN,
    S_SEEK, S_JOIN, S_EVENTS, S_INFO, S_RSSI, S_AUTO_Q, S_AUTO_WAIT, S_AUTO_SET, S_LEAVE, S_RAW, S_OFF
} step_t;

static const char *const step_names[] = {
    "idle", "reset", "listen", "plus", "ate0", "at", "gmr", "mode", "opt", "scan",
    "seek", "join", "events", "info", "rssi", "auto_q", "auto_wait", "auto_set", "leave", "raw", "off"};
_Static_assert(sizeof step_names / sizeof step_names[0] == S_OFF + 1, "a name for every step");

_Static_assert(sizeof(wifi_t) <= WORK_SIZE, "work area too small");

static wifi_t *d;
static wifi_module_t module;
static wifi_op_t op, queued;
static step_t step;
static const char *error;
static wifi_print_t raw_print;
static char raw_line[64]; /* the command of wifi_raw() until it is sent */
static uint32_t since, last_byte, idle_since, joined_at, busy_at, raw_ms;
static uint16_t length;
static int16_t code;
static uint8_t tries, busy, rows;
static bool link, held, heard, too_long, auto_wanted, join_open, drop;

static const char *request(wifi_op_t what);

/* PA14 and the port given back */
static void unlink_module(void)
{
    if (link) {
        plat_wifi_enable(false);
        plat_wifi_close();
        link = false;
    }
    step = S_IDLE;
    op = WOP_NONE;
    idle_since = plat_millis();
}

static void forget(void)
{
    if (d) {
        memset(d, 0, sizeof *d); /* it held the password */
        work_leave();
        d = NULL;
    }
    drop = false;
}

void wifi_init(void)
{
    unlink_module();
    d = NULL;
    work_leave();
    held = drop = false;
    module = WIFI_UNKNOWN;
    wifi_trace_reset();
    queued = WOP_NONE;
    error = NULL;
}

static void enter(step_t s);

/* the module has been spoken to: its radio may be on */
static bool talking(void)
{
    return link && module == WIFI_FOUND && (step == S_IDLE || step > S_PLUS);
}

/* radio off, then the end of the link */
static void radio_off(void)
{
    if (talking()) {
        op = WOP_OFF;
        enter(S_OFF);
    } else {
        unlink_module();
        if (drop)
            forget();
    }
}

void wifi_stop(void)
{
    held = false;
    if (op != WOP_NONE && op != WOP_OFF)
        error = T("stopped");
    queued = WOP_NONE;
    drop = true;
    if (op == WOP_OFF)
        return;
    if (link)
        radio_off();
    else
        forget();
}

void wifi_abort(void)
{
    if (talking() && op != WOP_OFF)
        plat_wifi_send("AT+WMODE=0,0\r\n");
    if (op != WOP_NONE && op != WOP_OFF)
        error = T("stopped");
    held = false;
    queued = WOP_NONE;
    unlink_module();
    forget();
}

void wifi_hold(bool page)
{
    if (page) {
        held = true;
        drop = false;
    } else if (held) {
        wifi_stop();
    }
}

wifi_t *wifi_data(void)
{
    return d;
}

wifi_t *wifi_take(void)
{
    if (!d && !app_running(RUN_JOB | RUN_UPDATE | RUN_CARDS | RUN_SCAN | RUN_WRITE)) { /* the work area's */
        d = work_take(WORK_WIFI);
        work_keep(wifi_abort);
        memset(d, 0, sizeof *d);
        d->autojoin = -1;
        idle_since = plat_millis();
    }
    return d;
}

wifi_module_t wifi_module(void) { return module; }
wifi_op_t wifi_op(void) { return queued != WOP_NONE ? queued : op; }
bool wifi_busy(void) { return op != WOP_NONE || queued != WOP_NONE; }
const char *wifi_error(void) { return error; }

const char *wifi_status_text(uint32_t status)
{
    TEXTS static const char names[][TEXT_ROW(14)] = {"not joined", "joining", "joined, no IP", "joined", "join failed"};

    return status < sizeof names / sizeof names[0] ? names[status] : T("unknown");
}

static const char *code_text(int c)
{
    static const struct {
        uint8_t code;
        const char *text;
    } codes[] = {{3, "wrong number of parameters"}, {4, "bad parameter"}, {5, "too long"}, {45, "password wrong"},
                 {64, "WiFi not started"}, {65, "wrong mode"}, {66, "join failed"}, {67, "no IP address"},
                 {68, "security not found"}, {69, "network not found"}, {70, "scan did not start"},
                 {71, "scan time-out"}, {74, "not running"}, {95, "unknown WiFi error"}};

    for (uint32_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        if (codes[i].code == c)
            return codes[i].text;
    }
    return T("the module refused");
}

/* ---- the trace ---- */

static bool prefix(const char *s, const char *word)
{
    for (; *word; s++, word++) {
        if ((*s >= 'a' && *s <= 'z' ? *s - 32 : *s) != *word)
            return false;
    }
    return true;
}

static const char *ssid_end(const char *ssid);

/* a line for the trace: never a password, network names marked */
static void trace(char mark, const char *s)
{
    char out[WIFI_LINE + 4]; /* whole: the trace cuts it */
    const char *name = NULL, *colon = strchr(s, ':'), *join = strstr(s, "WJAP=");
    size_t n = 0;

    if (d && d->password[0] && strstr(s, d->password)) {
        ok_snprintf(out, sizeof out, T("(hidden)"));
    } else if (join) {
        ok_snprintf(out, sizeof out, T("%.*s(hidden)"), (int)(join + 5 - s), s);
    } else if ((prefix(s, "AT+WJAP=") || (prefix(s, "AT+WAUTOCONN=") && strchr(s, ',')))) {
        ok_snprintf(out, sizeof out, T("%.*s(hidden)"), (int)(strchr(s, '=') + 1 - s), s);
    } else if ((!strncmp(s, "+WJAP:", 6) || !strncmp(s, "+WAUTOCONN:", 11)) && strchr(colon, ',')) {
        ok_snprintf(out, sizeof out, T("%.*s,(hidden)"), (int)strcspn(s, ","), s);
    } else {
        if (prefix(s, "AT+WSCAN=")) {
            name = s + 9;
            n = strlen(name);
        } else if (*s >= '0' && *s <= '9' && (name = strchr(s, ',')) != NULL) {
            name++;
            n = (size_t)(ssid_end(name) - name);
        }
        if (name)
            ok_snprintf(out, sizeof out, "%.*s%c%.*s%c%s", (int)(name - s), s, TRACE_NAME, (int)n, name, TRACE_END,
                     name + n);
        else
            ok_snprintf(out, sizeof out, "%s", s);
    }
    wifi_trace_add(step_names[step], mark, out);
}

/* ---- sending ---- */

/* the step's command, on a clean receive state */
static void send_step(void)
{
    static const char *const command[] = {
        [S_ATE0] = "ATE0",           [S_AT] = "AT",
        [S_GMR] = "AT+GMR",          [S_MODE] = "AT+WMODE=1,1",
        [S_OPT] = MASK,              [S_SCAN] = "AT+WSCAN",
        [S_INFO] = "AT+WJAP?",       [S_RSSI] = "AT+WRSSI",
        [S_AUTO_Q] = "AT+WAUTOCONN?", [S_LEAVE] = "AT+WMODE=0,0",
        [S_OFF] = "AT+WMODE=0,0"};
    char text[128], mark[TRACE_TEXT + 1];
    const char *out = text;

    while (plat_wifi_read() >= 0) {
    }
    length = 0;
    too_long = false;
    code = -1;
    rows = 0;
    if (step == S_SEEK) {
        const char *q = strchr(d->target, ',') ? "\"" : "";
        ok_snprintf(text, sizeof text, "AT+WSCAN=%s%s%s", q, d->target, q);
    } else if (step == S_JOIN) {
        ok_snprintf(text, sizeof text, "AT+WJAP=\"%s\",\"%s\"", d->target, join_open ? "" : d->password);
    } else if (step == S_AUTO_SET) {
        out = auto_wanted ? "AT+WAUTOCONN=1" : "AT+WAUTOCONN=0";
    } else {
        out = step == S_RAW ? raw_line : command[step];
    }
    if (step == S_JOIN) {
        /* the trace line is made here: the password never goes near it */
        ok_snprintf(mark, sizeof mark, "AT+WJAP=%c%s%c,***", TRACE_NAME, d->target, TRACE_END);
        wifi_trace_add(step_names[step], '>', mark);
    } else {
        trace('>', out);
    }
    plat_wifi_send(out);
    plat_wifi_send("\r\n");
    if (step == S_JOIN)
        memset(text, 0, sizeof text);
}

static void enter(step_t s)
{
    step = s;
    since = plat_millis();
    busy_at = 0;
    busy = 0;
    if (s == S_RESET || s == S_LISTEN || s == S_EVENTS || s == S_AUTO_WAIT) {
        wifi_trace_add(step_names[s], ' ', "");
        return;
    }
    if (s == S_PLUS) {
        wifi_trace_add(step_names[s], '>', "+++");
        plat_wifi_send("+++"); /* out of transparent mode */
        return;
    }
    if (s == S_SCAN) {
        d->count = 0;
        d->scanned = false;
    } else if (s == S_INFO) {
        d->known = false;
        d->status = d->channel = 0;
        d->rssi = 0;
        d->ssid[0] = d->ip[0] = d->security[0] = 0;
    }
    send_step();
}

/* the first step of an operation, with the module ready */
static void begin(void)
{
    static const step_t first[] = {
        [WOP_OPEN] = S_INFO,   [WOP_SCAN] = S_MODE, [WOP_JOIN] = S_MODE, [WOP_INFO] = S_INFO,
        [WOP_LEAVE] = S_LEAVE, [WOP_AUTO] = S_INFO, [WOP_RAW] = S_RAW};

    enter(first[op]);
}

static void finish(void)
{
    step = S_IDLE;
    op = WOP_NONE;
    idle_since = plat_millis();
    if (queued != WOP_NONE) {
        wifi_op_t next = queued;
        queued = WOP_NONE;
        const char *why = request(next);
        if (why)
            error = why;
    }
}

static void fail(const char *why)
{
    wifi_trace_add(step_names[step], '!', why);
    error = why;
    queued = WOP_NONE;
    radio_off();
}

/* the end of S_OFF */
static void closed(void)
{
    wifi_op_t next = queued;

    queued = WOP_NONE;
    unlink_module();
    if (next != WOP_NONE) {
        const char *why = request(next);
        if (why)
            error = why;
    } else if (drop) {
        forget();
    }
}

static const char *request(wifi_op_t what)
{
    if (app_running(RUN_ACTION | RUN_JOB | RUN_TEST)) /* the test has the port */
        return T("busy");
    if (op == WOP_OFF) {
        if (queued != WOP_NONE && queued != WOP_OPEN && queued != WOP_INFO)
            return T("busy");
        if (!wifi_take())
            return T("busy");
        error = NULL;
        drop = false;
        queued = what;
        return NULL;
    }
    if (op != WOP_NONE) {
        /* behind a look at the module only; a look waits for a scan too */
        bool behind = op == WOP_OPEN || op == WOP_INFO || (op == WOP_SCAN && what == WOP_INFO);
        if (!behind || queued != WOP_NONE || what == WOP_RAW)
            return T("busy");
        if (what != WOP_OPEN && (what != WOP_INFO || op == WOP_SCAN))
            queued = what;
        return NULL;
    }
    if (!wifi_take())
        return T("busy");
    error = NULL;
    drop = false;
    op = what;
    static const char *const names[] = {"", "look", "scan", "join", "info", "leave", "auto", "raw"};
    wifi_trace_add(names[what], ' ', link ? "session open" : "new session");
    if (link) {
        begin();
    } else {
        link = true;
        heard = false;
        tries = 0;
        length = 0;
        too_long = false;
        plat_wifi_open(d->ring, sizeof d->ring);
        plat_wifi_enable(true);
        plat_wifi_reset(true);
        enter(S_RESET);
    }
    return NULL;
}

const char *wifi_open(void) { return request(WOP_OPEN); }
const char *wifi_scan(void)
{
    const char *why = request(WOP_SCAN);

    if (!why)
        d->scanned = false; /* the old list is gone */
    return why;
}
const char *wifi_info(void) { return request(WOP_INFO); }
const char *wifi_leave(void) { return request(WOP_LEAVE); }

const char *wifi_auto(bool on)
{
    if (op == WOP_AUTO)
        return T("busy");
    auto_wanted = on;
    return request(WOP_AUTO);
}

static const char *value_refused(const char *s, uint32_t most)
{
    if (strlen(s) > most)
        return T("too long");
    if (strpbrk(s, "\"\r\n"))
        return T("a \" or a newline cannot be sent");
    return NULL;
}

const char *wifi_join(const char *ssid, const char *password)
{
    const char *why = !*ssid ? T("no network name") : value_refused(ssid, WIFI_SSID_MAX);

    if (!why)
        why = value_refused(password, WIFI_PWD_MAX);
    if (!why && op != WOP_NONE && op != WOP_OPEN && op != WOP_INFO && op != WOP_OFF)
        why = T("busy");
    if (why)
        return why;
    if (!wifi_take())
        return T("busy");
    if (ssid != d->target)
        ok_snprintf(d->target, sizeof d->target, "%s", ssid);
    if (password != d->password)
        ok_snprintf(d->password, sizeof d->password, "%s", password);
    join_open = !*password;
    return request(WOP_JOIN);
}

/* only commands of the spec: no update, download mode or factory reset */
static bool raw_allowed(const char *s)
{
    static const char *const names[] = {"AT", "ATE0", "ATE1", "AT+HELP", "AT+GMR", "AT+WMODE", "AT+WSCAN",
                                        "AT+WSCANOPT", "AT+WJAP", "AT+WRSSI", "AT+WAUTOCONN", "AT+SYSMSG?"};
    size_t n = strcspn(s, "=?");

    for (uint32_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        size_t len = strlen(names[i]);
        bool query = names[i][len - 1] == '?';
        len -= query;
        if (n != len || (query && strcmp(s + n, "?")))
            continue;
        size_t k = 0;
        while (k < n && (s[k] >= 'a' && s[k] <= 'z' ? s[k] - 32 : s[k]) == names[i][k])
            k++;
        if (k == n)
            return true;
    }
    return false;
}

const char *wifi_raw(const char *command, uint32_t seconds, wifi_print_t print)
{
    if (!raw_allowed(command) || strpbrk(command, "\r\n"))
        return T("refused: not a command of docs/spec/wifi.md");
    if (strlen(command) >= sizeof raw_line)
        return T("too long");
    if (op != WOP_NONE)
        return T("busy");
    ok_snprintf(raw_line, sizeof raw_line, "%s", command);
    raw_print = print;
    raw_ms = seconds ? seconds * 1000u : RAW_MS;
    return request(WOP_RAW);
}

/* ---- answers ---- */

/* "+NAME:<digits>" */
static bool number_after(const char *s, const char *prefix, int *out)
{
    size_t n = strlen(prefix);
    char *end;

    if (strncmp(s, prefix, n))
        return false;
    long v = strtol(s + n, &end, 10);
    if (end == s + n || *end)
        return false;
    *out = (int)v;
    return true;
}

static bool number(const char *s)
{
    if (*s == '-')
        s++;
    if (!*s)
        return false;
    while (*s >= '0' && *s <= '9')
        s++;
    return !*s;
}

static bool mac(const char *s)
{
    for (uint32_t i = 0; i < 17; i++) {
        char c = s[i] | 32;
        if (i % 3 == 2 ? s[i] != ':' : !((s[i] >= '0' && s[i] <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return !s[17] || s[17] == ',';
}

static bool security_name(const char *s)
{
    return !strncmp(s, "Open", 4) || !strncmp(s, "OPEN", 4) || !strncmp(s, "WPA", 3) || !strncmp(s, "WEP", 3) ||
           !strncmp(s, "Unknown", 7);
}

static void add_network(const char *ssid, int rssi, bool open)
{
    uint32_t i;

    for (i = 0; i < d->count; i++) {
        if (!strcmp(d->net[i].ssid, ssid)) {
            if (rssi <= d->net[i].rssi)
                return;
            memmove(&d->net[i], &d->net[i + 1], (--d->count - i) * sizeof d->net[0]);
            break;
        }
    }
    for (i = 0; i < d->count && d->net[i].rssi >= rssi; i++) {
    }
    if (i == WIFI_NETS)
        return;
    if (d->count == WIFI_NETS)
        d->count--;
    memmove(&d->net[i + 1], &d->net[i], (d->count - i) * sizeof d->net[0]);
    d->count++;
    ok_snprintf(d->net[i].ssid, sizeof d->net[i].ssid, "%s", ssid);
    d->net[i].rssi = (int8_t)rssi;
    d->net[i].open = open;
}

/* cuts the last field off the line if it is one of this kind */
static const char *last_field(char *s, bool (*is)(const char *))
{
    char *c = strrchr(s, ',');

    if (!c || !is(c + 1))
        return NULL;
    *c = 0;
    return c + 1;
}

/* where the SSID of a scan row ends */
static const char *ssid_end(const char *ssid)
{
    char copy[WIFI_LINE];

    ok_snprintf(copy, sizeof copy, "%s", ssid);
    last_field(copy, mac);
    last_field(copy, number);
    last_field(copy, security_name);
    last_field(copy, number);
    return ssid + strlen(copy);
}

/* index,SSID[,CH][,SECURITY][,RSSI][,BSSID]: taken from the back, the SSID may hold commas */
static void scan_line(char *s)
{
    if (*s < '0' || *s > '9')
        return;
    char *ssid = strchr(s, ',');
    if (!ssid)
        return;
    ssid++;
    last_field(ssid, mac);
    const char *rssi = last_field(ssid, number);
    const char *security = last_field(ssid, security_name);
    const char *channel = last_field(ssid, number);

    if (rssi && !channel && !security && atoi(rssi) > 0) {
        channel = rssi;
        rssi = NULL;
    }
    if (!*ssid || *ssid == ',' || strlen(ssid) > WIFI_SSID_MAX)
        return; /* hidden, or no such line */
    int ch = channel ? atoi(channel) : 1, dbm = rssi ? atoi(rssi) : -127;
    if (ch < 1 || ch > 14)
        return;
    add_network(ssid, dbm < -127 ? -127 : dbm > 0 ? 0 : dbm,
                security && (!strcmp(security, "Open") || !strcmp(security, "OPEN")));
}

/* "<label>:<value>", the label without spaces and case */
static void version_line(const char *s, const char *label, char *out, size_t size)
{
    for (; *label; s++) {
        if (*s == ' ')
            continue;
        if (!*s || (*s | 32) != (*label | 32))
            return;
        label++;
    }
    while (*s == ' ' || *s == ':')
        s++;
    ok_snprintf(out, size, "%s", s);
}

static void copy_bare(char *to, size_t size, const char *from, size_t n)
{
    if (n >= 2 && from[0] == '"' && from[n - 1] == '"') {
        from++;
        n -= 2;
    }
    ok_snprintf(to, size, "%.*s", (int)n, from);
}

/* status,ssid,password,bssid,security,...: the password is never taken */
static void state_line(char *s)
{
    d->status = (uint8_t)atoi(s);
    char *ssid = strchr(s, ',');
    if (!ssid)
        return;
    ssid++;

    /* the BSSID is the address with a security name behind it */
    char *at = ssid;
    while ((at = strchr(at, ',')) != NULL) {
        at++;
        if (mac(at) && at[17] == ',' && security_name(at + 18))
            break;
    }
    if (d->status != 3)
        return; /* the other fields are of the configured network */

    size_t n = strlen(d->target);
    if (n && !strncmp(ssid, d->target, n) && ssid[n] == ',')
        copy_bare(d->ssid, sizeof d->ssid, ssid, n);
    else
        copy_bare(d->ssid, sizeof d->ssid, ssid, strcspn(ssid, ","));
    if (!at)
        return;
    char *p = at + 18, *end = strchr(p, ',');
    copy_bare(d->security, sizeof d->security, p, end ? (size_t)(end - p) : strlen(p));
    /* channel: the last small number before the IP, which is the first address */
    int channel = 0;
    while (end) {
        p = end + 1;
        end = strchr(p, ',');
        if (end)
            *end = 0;
        int dots = 0;
        for (const char *c = p; *c; c++)
            dots += *c == '.';
        if (dots == 3) {
            copy_bare(d->ip, sizeof d->ip, p, strlen(p));
            break;
        }
        if (number(p) && atoi(p) >= 1 && atoi(p) <= 14)
            channel = atoi(p);
    }
    d->channel = (uint8_t)channel;
}

static void after_info(void)
{
    if (op == WOP_JOIN && d->status != 3) {
        fail(d->status == 2 ? code_text(67) : d->status == 4 ? code_text(66) : T("join time-out"));
        return;
    }
    if (op == WOP_JOIN) {
        memset(d->password, 0, sizeof d->password);
        joined_at = plat_millis();
    }
    if (d->status == 3)
        enter(S_RSSI);
    else if (op == WOP_AUTO && auto_wanted)
        fail(T("not joined: join a network first"));
    else
        enter(op == WOP_AUTO ? S_AUTO_SET : S_AUTO_Q);
}

static void after_signal(void)
{
    if (op != WOP_AUTO)
        enter(S_AUTO_Q);
    else
        enter(auto_wanted ? S_AUTO_WAIT : S_AUTO_SET);
}

/* the step's command was answered with OK */
static void succeeded(void)
{
    switch (step) {
    case S_ATE0:
        enter(S_AT);
        break;
    case S_AT:
        enter(S_GMR);
        break;
    case S_GMR:
        begin();
        break;
    case S_MODE:
        enter(S_OPT);
        break;
    case S_OPT:
        enter(op == WOP_JOIN ? S_SEEK : S_SCAN);
        break;
    case S_SCAN:
        d->scanned = true;
        finish();
        break;
    case S_SEEK:
        enter(S_JOIN);
        break;
    case S_JOIN:
        enter(S_EVENTS); /* they follow the OK */
        break;
    case S_INFO:
        d->known = true;
        after_info();
        break;
    case S_RSSI:
        after_signal();
        break;
    case S_AUTO_SET:
        d->autojoin = auto_wanted;
        finish();
        break;
    case S_LEAVE:
        d->status = d->channel = 0;
        d->rssi = 0;
        d->ssid[0] = d->ip[0] = d->security[0] = 0;
        if (!held)
            unlink_module();
        finish();
        break;
    case S_OFF:
        closed();
        break;
    case S_AUTO_Q:
    case S_RAW:
        finish();
        break;
    default:
        break; /* a late OK */
    }
}

static void refused(const char *why)
{
    switch (step) {
    case S_ATE0:
        enter(S_AT); /* AT tells; "+++ATE0" is no command */
        break;
    case S_GMR:
        begin();
        break;
    case S_RSSI:
        after_signal();
        break;
    case S_AUTO_Q:
        finish();
        break;
    case S_OFF:
        closed();
        break;
    case S_RESET:
    case S_LISTEN:
    case S_PLUS:
    case S_EVENTS:
    case S_AUTO_WAIT:
        break;
    default:
        fail(why);
    }
}

/* raw answers, without what holds a password */
static void raw_answer(const char *s)
{
    char out[24];
    bool join = !strncmp(s, "+WJAP:", 6), boot = !strncmp(s, "+WAUTOCONN:", 11);

    if ((join || boot) && strchr(s, ',')) {
        ok_snprintf(out, sizeof out, T("%.*s,(hidden)"), (int)strcspn(s, ","), s);
        s = out;
    }
    raw_print(s);
}

static void take_line(char *s)
{
    int v;

    /* the trace: the first rows, then their number */
    bool is_row = *s >= '0' && *s <= '9' && strchr(s, ',');
    if (is_row && rows >= 3) {
        wifi_trace_more(step_names[step]);
    } else {
        rows += is_row || (step == S_LISTEN);
        if (step != S_LISTEN || rows <= 3)
            trace('<', s);
    }
    if (step <= S_PLUS)
        return; /* the banner */
    if (step == S_RAW && !strncmp(s, "+EVENT:", 7)) {
        raw_print(s);
        return;
    }
    if (!strncmp(s, "+EVENT:", 7)) {
        if (step == S_EVENTS && !strcmp(s + 7, "WIFI_GOT_IP"))
            enter(S_INFO);
        return;
    }
    if (step == S_RAW ? !strcmp(s, raw_line) : !strncmp(s, "AT", 2))
        return; /* echo */
    if (!strncmp(s, "[Busy]", 6) && step != S_RAW) {
        if (busy++ < BUSY_MOST)
            busy_at = plat_millis() | 1u;
        else
            refused(T("the module stays busy"));
        return;
    }
    if (step == S_RAW)
        raw_answer(s);
    if (!strcmp(s, "OK")) {
        succeeded();
    } else if (!strcmp(s, "ERROR")) {
        if (busy_at)
            return; /* it goes with "busy" */
        refused(code < 0 ? T("the module refused") : code_text(code));
    } else if (!strncmp(s, "Unknown cmd:", 12)) {
        refused(T("the module does not know the command"));
    } else if (step == S_RAW) {
        return;
    } else if (number_after(s, "+WSCAN:", &v) && (step == S_SCAN || step == S_SEEK)) {
        fail(code_text(v));
    } else if (number_after(s, "+WJAP:", &v) && step == S_JOIN) {
        fail(code_text(v));
    } else {
        const char *colon = strchr(s, ':');
        if (*s == '+' && colon && colon[1] >= '0' && colon[1] <= '9')
            code = (int16_t)atoi(colon + 1);
        if (step == S_SCAN) {
            scan_line(s);
        } else if (step == S_INFO && !strncmp(s, "+WJAP:", 6)) {
            state_line(s + 6);
        } else if (step == S_GMR) {
            version_line(s, "atversion", d->at, sizeof d->at);
            version_line(s, "firmwareversion", d->firmware, sizeof d->firmware);
        } else if (step == S_RSSI && *s == '+' && colon) {
            d->rssi = (int8_t)atoi(colon + 1);
        } else if (step == S_AUTO_Q && !strncmp(s, "+WAUTOCONN:", 11)) {
            d->autojoin = s[11] == '1';
        }
    }
}

static void timed(uint32_t now)
{
    uint32_t waited = now - since;

    if (busy_at && now - busy_at >= BUSY_MS) {
        busy_at = 0;
        send_step();
        return;
    }
    switch (step) {
    case S_IDLE:
        break; /* just finished: "since" is of the last step */
    case S_RESET:
        if (waited >= RESET_MS) {
            while (plat_wifi_read() >= 0) {
            }
            heard = false;
            rows = 0; /* the trace keeps 3 lines of the banner */
            plat_wifi_reset(false);
            enter(S_LISTEN);
        }
        break;
    case S_LISTEN:
        if (!heard && waited >= LISTEN_MS) {
            module = WIFI_ABSENT;
            fail(WIFI_NO_MODULE);
        } else if (heard && (now - last_byte >= BANNER_MS || waited >= BOOT_MS)) {
            enter(S_PLUS);
        }
        break;
    case S_PLUS:
        if (waited >= PLUS_MS)
            enter(S_ATE0);
        break;
    case S_ATE0:
        if (waited >= AT_MS)
            enter(S_AT);
        break;
    case S_AT:
        if (waited < AT_MS)
            break;
        if (!tries++)
            enter(S_AT);
        else
            fail(T("the module does not answer"));
        break;
    case S_GMR:
        if (waited >= SHORT_MS)
            fail(T("no answer"));
        break;
    case S_SCAN:
    case S_SEEK:
        if (waited >= SCAN_MS)
            fail(T("scan time-out"));
        break;
    case S_JOIN:
        if (waited >= JOIN_MS)
            fail(T("join time-out"));
        break;
    case S_EVENTS:
        if (waited >= JOIN_MS)
            enter(S_INFO); /* no events: the state tells */
        break;
    case S_RSSI:
        if (waited >= SHORT_MS)
            after_signal();
        break;
    case S_AUTO_Q:
        if (waited >= SHORT_MS)
            finish();
        break;
    case S_AUTO_WAIT:
        if (now - joined_at >= SAVE_MS)
            enter(S_AUTO_SET);
        break;
    case S_RAW:
        if (waited >= raw_ms)
            fail(T("no answer"));
        break;
    case S_OFF:
        if (waited >= OFF_MS)
            closed();
        break;
    default:
        if (waited >= ASK_MS)
            fail(T("no answer"));
    }
}

void wifi_step(uint32_t now)
{
    if (op == WOP_NONE) {
        if (d && !held && now - idle_since >= WIFI_IDLE_MS)
            wifi_stop();
        return;
    }
    int c;
    for (uint32_t i = 0; i < WIFI_RING && link && (c = plat_wifi_read()) >= 0; i++) {
        if (!c)
            continue; /* a line held low */
        heard = true;
        last_byte = now;
        if (step == S_LISTEN)
            module = WIFI_FOUND;
        if (c == '\n') {
            if (length && !too_long) {
                d->line[length] = 0;
                length = 0;
                take_line(d->line);
                if (d && !strncmp(d->line, "+WJAP:", 6))
                    memset(d->line, 0, sizeof d->line); /* it held the password */
            }
            length = 0;
            too_long = false;
        } else if (c != '\r') {
            if (length < sizeof d->line - 1)
                d->line[length++] = (char)c;
            else
                too_long = true;
        }
    }
    if (link)
        timed(plat_millis());
}

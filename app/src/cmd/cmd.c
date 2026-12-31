/* SPDX-License-Identifier: MIT */
#include "cmd.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cmd_capture.h"
#include "cmd_card.h"
#include "cmd_freq.h"
#include "cmd_hts.h"
#include "cmd_keys.h"
#include "cmd_pc.h"
#include "memcard.h"
#include "pcraw.h"
#include "cmd_sim.h"
#include "cmd_wifi.h"
#include "cmd_erase.h"
#include "cmd_write.h"
#include "freq.h"
#include "hwtest.h"
#include "input.h"
#include "plat.h"
#include "reading.h"
#include "screen.h"
#include "t5577.h"
#include "text.h"
#include "ui.h"
#include "update.h"
#include "volume.h"
#include "sim.h"
#include "write.h"
#include "cmd_int.h"

out_t cmd_sending;
uint32_t cmd_next;

#define SHOT_BYTES_PER_LINE 240u /* 320 characters */
#define STILL_MS            1500u /* a line this often while `nsc` measures */

static char line[CMD_LINE_MAX]; /* cmd_keys() and cmd_pc() cut theirs up in place: run() ends with them */
static uint32_t length;
static bool too_long, binary;
static bool held; /* a whole line waits for the pending answer */

void cmd_init(void)
{
    length = 0;
    too_long = binary = held = false;
    cmd_sending = OUT_NONE;
}

void cmd_put(const char *s)
{
    s = text_get(s);
    plat_serial_write(s, (uint32_t)strlen(s));
}

void cmd_print(const char *s)
{
    cmd_put(s);
    cmd_put("\r\n");
}

void cmd_printfl(const char *fmt, ...)
{
    char buf[256]; /* the longest help line */
    va_list ap;

    va_start(ap, fmt);
    ok_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    cmd_print(buf);
}

void cmd_done(const char *why)
{
    if (why)
        cmd_printfl("error %s", why);
    else
        cmd_print("ok");
}

static void start(out_t what)
{
    cmd_sending = what;
    cmd_next = 0;
}

/* digits only, up to most; s may be NULL */
bool cmd_number(const char *s, uint32_t most, uint32_t *out)
{
    uint32_t v = 0;

    if (!s || !*s)
        return false;
    for (; *s >= '0' && *s <= '9' && v <= most; s++)
        v = v * 10 + (uint32_t)(*s - '0');
    *out = v;
    return !*s && v <= most;
}

/* hex digits, either case: exactly n bytes, or 1 to most with n 0; how many, 0 if wrong */
uint32_t cmd_hex(const char *s, uint8_t *out, uint32_t n, uint32_t most)
{
    size_t len = strlen(s);

    if (len % 2 || !len || (n ? len != 2 * n : len > 2 * most))
        return 0;
    for (uint32_t i = 0; i < len / 2; i++) {
        int hi = card_hex_digit(s[2 * i]), lo = card_hex_digit(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return 0;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return (uint32_t)len / 2;
}

/* cut s up in place at spaces and tabs into at most most words; with more, the last runs to the end */
uint32_t cmd_words(char *s, char *word[], uint32_t most)
{
    uint32_t n = 0;

    while (*s && n < most) {
        while (*s == ' ' || *s == '\t')
            *s++ = 0;
        if (*s)
            word[n++] = s;
        while (*s && *s != ' ' && *s != '\t')
            s++;
    }
    return n;
}

static const char *press(const char *name, const char *ms)
{
    uint32_t t = KEY_PRESS_MS;

    if (!name)
        return "which key";
    int k = input_find(name);
    if (k < 0)
        return "unknown key";
    if (ms && (!cmd_number(ms, KEY_MAX_MS, &t) || !t))
        return "bad time";
    input_press((ok_key_t)k, t, plat_millis());
    for (ok_key_t e; input_next(&e);)
        ui_key(e);
    return NULL;
}

/* a command that changes something: the screen times start again */
void cmd_acted(void)
{
    screen_touch(plat_millis());
}

/* the line in words; 0, and answered, if it has more than most */
static uint32_t split(char *s, char *word[5], uint32_t most)
{
    uint32_t n = cmd_words(s, word, 5);

    if (n > most) {
        cmd_done("too many words");
        return 0;
    }
    return n;
}

/* a job whose answer comes later, if it started */
static void job(bool started, out_t what)
{
    if (started)
        start(what);
    else
        cmd_done(T("busy"));
}

typedef bool module_t(char *line, void (*print)(const char *), const char **why, bool *changed);

/* a command whose own file splits and answers it */
static void module(module_t *f, char *s)
{
    const char *why;
    bool changed;

    f(s, cmd_print, &why, &changed);
    if (changed)
        cmd_acted();
    cmd_done(why);
}

static void by_card(char *s) { module(cmd_card, s); }
static void by_freq(char *s) { module(cmd_freq, s); }
static void by_write(char *s) { module(cmd_write, s); }
static void by_erase(char *s) { module(cmd_erase, s); }
static void by_sim(char *s) { module(cmd_sim, s); }
static void by_keys(char *s) { module(cmd_keys, s); }
static void by_capture(char *s) { module(cmd_capture, s); }

/* save, load, rename, delete */
static void on_file(char *s)
{
    char *rest = s + strcspn(s, " \t");

    if (*rest)
        *rest++ = 0; /* the name ends */
    rest += strspn(rest, " \t");
    size_t len = strlen(rest);
    while (len && (rest[len - 1] == ' ' || rest[len - 1] == '\t'))
        rest[--len] = 0;
    cmd_file_command(s, rest);
}

static void on_wifi(char *s)
{
    if (cmd_wifi_start(s + 4))
        start(OUT_WIFI);
}

static void pc_answer(const char *why)
{
    if (why) {
        cmd_done(why);
        return;
    }
    cmd_acted();
    start(OUT_PC);
}

static void on_hf(char *s)
{
    const char *why;

    cmd_pc(s, &why);
    pc_answer(why);
}

/* mf block and mf gen1a are cmd_pc()'s */
static void on_mf(char *s)
{
    char *word[5] = {0};
    const char *why;

    if (cmd_pc(s, &why)) {
        pc_answer(why);
        return;
    }
    if (!split(s, word, 2))
        return;
    why = word[1] && !strcmp(word[1], "magic") ? app_mf_magic() : T("mf magic");
    if (why)
        cmd_done(why);
    else
        start(OUT_MF);
}

static void lf_words(char *word[], uint32_t n)
{
    const char *a = word[1];

    if (!a) {
        job(!app_busy() && reading_measure_lf(plat_millis()), OUT_LF);
    } else if (!strcmp(a, "em")) {
        uint32_t khz = 0, i = 0;
        if (n == 3 && cmd_number(word[2], 500, &khz)) {
            while (i < LF_CARRIERS && lf_carriers[i] != khz)
                i++;
        }
        if (n != 3 || !khz || i == LF_CARRIERS)
            cmd_done(T("lf em 125|175|250|300|375|500"));
        else
            job(!app_busy() && reading_measure_em(plat_millis(), khz), OUT_EM);
    } else if (!strcmp(a, "hid") || !strcmp(a, "fdxb")) {
        bool hid = a[0] == 'h', low = hid && n == 3 && !strcmp(word[2], "low");
        if (n != (low ? 3u : 2u))
            cmd_done(hid ? T("lf hid [low]") : T("lf fdxb"));
        else
            job(!app_busy() && (hid ? reading_measure_hid(plat_millis(), low) : reading_measure_fdxb(plat_millis())),
                OUT_TAG);
    } else if (!strcmp(a, "em4305")) {
        /* a start gap of 40 or 55 periods; raw: also the edges after the first question */
        uint32_t gap = 55, i = 3;
        bool ok = n >= 3 && !strcmp(word[2], "info");
        if (ok && i < n && (!strcmp(word[i], "40") || !strcmp(word[i], "55")))
            gap = word[i++][0] == '4' ? 40 : 55;
        bool raw = ok && i < n && !strcmp(word[i], "raw");
        if (!ok || i + raw != n)
            cmd_done(T("lf em4305 info [40|55] [raw]"));
        else
            job(!app_busy() && reading_em4305(plat_millis(), gap * 8u, raw), OUT_EM4305);
    } else {
        uint32_t page, block;
        t55_frame_t frame;
        bool raw = n == 5 && !strcmp(word[4], "raw");
        if (strcmp(a, "read") != 0 || n != (raw ? 5u : 4u) || !cmd_number(word[2], 1, &page) ||
            !cmd_number(word[3], 7, &block) || !t55_read_frame(page, block, &frame))
            cmd_done(T("lf read <page> <block> [raw]: page 0 block 0 to 7, page 1 block 1 or 2"));
        else
            job(!app_busy() && reading_lf_block(plat_millis(), page, block, raw), OUT_BLOCK);
    }
}

/* lf hts is cmd_hts_parse()'s */
static void on_lf(char *s)
{
    char *word[5] = {0};
    const char *why;
    hts_opt_t opt;
    uint32_t n;

    if (cmd_hts_parse(s, &why, &opt)) {
        if (why)
            cmd_done(why);
        else
            job(!app_busy() && reading_hts(plat_millis(), &opt), OUT_HTS);
    } else if ((n = split(s, word, 5)) != 0) {
        lf_words(word, n);
    }
}

static void on_info(void)
{
    cmd_info();
    cmd_done(NULL);
}

static void on_mem(void)
{
    cmd_mem();
    cmd_done(NULL);
}

static void on_pages(void)
{
    for (uint32_t i = 0; i < ui_pages(); i++)
        cmd_printfl("%s %s", ui_page_id(i), ui_page_title(i));
    cmd_done(NULL);
}

static void on_open(char *word[])
{
    bool opened = word[1] && ui_open(word[1]);

    if (opened)
        cmd_acted();
    cmd_done(opened ? NULL : "unknown page");
}

static void on_page(void)
{
    cmd_print(ui_page());
    cmd_done(NULL);
}

static void on_texts(void)
{
    ui_texts(cmd_print);
    cmd_done(NULL);
}

static void on_clone(void)
{
    ui_clone_state(cmd_print);
    cmd_done(NULL);
}

static void on_key(char *word[])
{
    cmd_done(press(word[1], word[2]));
}

static void on_shot(void)
{
    cmd_printfl("%u %u rgb565", (unsigned)UI_WIDTH, (unsigned)UI_HEIGHT);
    start(OUT_SHOT);
}

static void on_update(char *word[])
{
    const char *a = word[1];

    if (!a) {
        cmd_update_status();
        cmd_done(NULL);
    } else if (!strcmp(a, "ok")) {
        const char *why = app_update_confirm();
        if (!why)
            cmd_acted();
        cmd_done(why);
    } else if (!strcmp(a, "cancel")) {
        update_drop();
        app_report_done();
        cmd_acted();
        cmd_done(NULL);
    } else {
        cmd_done("update ok or update cancel");
    }
}

/* setup and format */
static void on_erase_all(char *word[])
{
    const char *c = word[0], *a = word[1];

    if (!a || strcmp(a, "ok") != 0) {
        cmd_done("needs ok: it erases");
        return;
    }
    const char *why = c[0] == 's' ? app_setup() : app_format();
    if (!why) {
        cmd_acted();
        ui_open(c);
    }
    cmd_done(why);
}

static void on_set(char *word[])
{
    if (!word[1]) {
        cmd_settings_list();
        cmd_done(NULL);
    } else {
        cmd_done(cmd_set(word[1], word[2]));
    }
}

static void on_sound(char *word[])
{
    cmd_sound_command(word[1]);
}

static void on_card(char *word[])
{
    const char *a = word[1];

    if (!a) {
        if (cmd_card_status())
            cmd_done(NULL);
        else
            start(OUT_SERVICES);
    } else if (strcmp(a, "keys") != 0 && strcmp(a, "data") != 0) {
        cmd_done(T("card, card keys or card data"));
    } else if (memcard()->kind != CARD_CLASSIC &&
               !(a[0] == 'd' && (memcard()->kind == CARD_ULTRALIGHT || memcard()->kind == CARD_FELICA))) {
        cmd_done(T("no Mifare Classic card"));
    } else {
        start(a[0] == 'k' ? OUT_KEYS : OUT_DATA);
    }
}

static void on_readers(void)
{
    job(!app_busy() && reading_check_readers(plat_millis()), OUT_READERS);
}

static void on_nsc(char *word[])
{
    const char *a = word[1];
    uint32_t off = 100;

    if (!a || (strcmp(a, "raw") && strcmp(a, "listen")) || (word[2] && !cmd_number(word[2], 3500, &off))) {
        cmd_done(T("nsc raw|listen [off ms, at most 3500]"));
    } else {
        job(!app_busy() && reading_measure_nsc(plat_millis(), off, a[0] == 'l'), OUT_NSC);
        cmd_next = plat_millis(); /* for cmd_step() */
    }
}

static void on_felica(char *s)
{
    const char *why;

    if (cmd_felica(s, &why))
        start(OUT_FELICA);
    else
        cmd_done(why);
}

static void on_nt(char *word[])
{
    const char *busy = T("busy");

    if (!word[1] || strcmp(word[1], "magic") != 0)
        cmd_done(T("nt magic"));
    else if (!app_busy() && !(busy = write_probe(plat_millis())))
        start(OUT_NT);
    else
        cmd_done(busy);
}

static void on_test(char *word[])
{
    cmd_test_command(word[1], word[2]);
}

static void later(action_t a)
{
    cmd_acted();
    app_later(a);
    cmd_done(NULL);
}

static void on_recovery(void) { later(ACTION_RECOVERY); }
static void on_reboot(void) { later(ACTION_REBOOT); }
static void on_off(void) { later(ACTION_OFF); }

#ifdef OK_DEV
static void on_hang(void)
{
    cmd_done(NULL);
    cmd_acted();
    write_kill();
    reading_stop(); /* no field while it waits for the watchdog */
    sim_stop();
    plat_hang();
}
#endif

static void on_help(void);

/* how a command takes its line */
#define NOW(f)      {.now = f}, 1
#define LINE(f)     {.line = f}, 0
#define WORDS(f, n) {.words = f}, n

/* name, how, arguments, help */
#define COMMANDS(X) \
    X("help", NOW(on_help), "", "this list") \
    X("info", NOW(on_info), "", "version, chip, state, battery") \
    X("mem", NOW(on_mem), "", "heap and stack") \
    X("pages", NOW(on_pages), "", "every page") \
    X("open", WORDS(on_open, 2), " <page>", "open a page") \
    X("page", NOW(on_page), "", "the present page") \
    X("texts", NOW(on_texts), "", "every text on screen, * focused") \
    X("clone", NOW(on_clone), "", "the step of the clone guide") \
    X("key", WORDS(on_key, 3), " <name> [ms]", "press a key or POWER") \
    X("shot", NOW(on_shot), "", "screenshot, base64 RGB565") \
    X("update", WORDS(on_update, 2), " [ok|cancel]", "state of the update") \
    X("setup", WORDS(on_erase_all, 2), " ok", "first setup: erases everything") \
    X("format", WORDS(on_erase_all, 2), " ok", "erase the drive") \
    X("set", WORDS(on_set, 3), " [name value]", "settings; dim and off in seconds, 0 never") \
    X("sound", WORDS(on_sound, 2), " [name]", "the last sound; play one") \
    X("detect", LINE(by_card), " [where]", "one pass: everywhere, back, front, lf") \
    X("found", LINE(by_card), "", "what the pass found") \
    X("read", LINE(by_card), " [where|number|stop] [ok]", "read a card; ok: lose a changed one") \
    X("edit", LINE(by_card), " <what> ...", "change the card in memory, see docs/CARD.md") \
    X("card", WORDS(on_card, 2), " [keys|data]", "the card in memory") \
    X("save", LINE(on_file), " [name|replace]", "save the card in memory") \
    X("cards", NOW(cmd_list_cards), "", "the saved cards") \
    X("load", LINE(on_file), " <file> [ok]", "a saved card into memory; ok: lose an unsaved one") \
    X("rename", LINE(on_file), " <file> <name>", "rename a saved card") \
    X("delete", LINE(on_file), " <file> ok", "delete a saved card") \
    X("readers", NOW(on_readers), "", "test both reader chips") \
    X("lf", LINE(on_lf), " [em <kHz>|hid [low]|fdxb|read <page> <block>|hts ...|em4305 info [40|55] [raw]]", "1 s of carrier: edges, a kind of tag, one T5577 read, a K8678, or all words of an EM4305") \
    X("nsc", WORDS(on_nsc, 3), " raw|listen [off ms]", "listen for NSC, look for an ISO card") \
    X("felica", LINE(on_felica), " poll|read <service> <block>...|tune [<27> <29> <26> <19>|first] [212|424]|listen [<18> <19> <1C> <26>]", "FeliCa on the back, FM17550 only: Polling, reading, registers; listen: what a reader sends") \
    X("nt", WORDS(on_nt, 2), " magic", "what tells the kind of a changeable Ultralight or NTAG; never writes") \
    X("test", WORDS(on_test, 3), " [all|report|<name>]", "hardware test: results, run, save") \
    X("freq", LINE(by_freq), " [start|stop]", "measure a foreign reader") \
    X("write", LINE(by_write), " [look [khz <n>]|as id82|t55|go <uid>|uid <uid|no>|stop]", "the card in memory onto a blank") \
    X("phone", LINE(by_write), " [start|card|add|write]", "Classic card onto a phone or wristband, then write go") \
    X("erase", LINE(by_erase), " [look|show hf|lf|go <uid>|stop]", "put a card back to blank") \
    X("mf", LINE(on_mf), " magic|block read|write ...|gen1a read <b|f> <block>", "magic: what a Mifare blank answers to the wake-ups and 80 00, never writes; block: one login and one block, write needs ok; gen1a: a backdoor read") \
    X("hf", LINE(on_hf), " raw <b|f> <hex> [crc] [bits=n] [keep] [nosel] [ok]", "send any frame to a card and print the answer; one that writes needs ok") \
    X("simulate", LINE(by_sim), " [start [kHz] [inverted]|stop]", "answer a reader as the card in memory") \
    X("keys", LINE(by_keys), " [list|memory|forget ok|kind|check|try|any|static|nested|darkside|maker ...|stop]", "the key lists and memory; collect for finding Mifare Classic keys, docs/KEYS.md") \
    X("capture", LINE(by_capture), " [start|stop]", "record a reader's Mifare Classic logins to find its key, docs/KEYS.md") \
    X("wifi", LINE(on_wifi), " [scan|join <ssid> [password]|info|leave|auto on|off|raw [s] <AT>|trace [names]]", "the WiFi module, docs/WIFI.md") \
    X("recovery", NOW(on_recovery), "", "restart into the recovery drive") \
    X("reboot", NOW(on_reboot), "", "restart") \
    X("off", NOW(on_off), "", "switch off")
#ifdef OK_DEV
#define DEV_COMMANDS(X) X("hang", NOW(on_hang), "", "stop feeding the watchdog")
#else
#define DEV_COMMANDS(X)
#endif
#define CMD_ENTRY(name, how, args, help) {name, how},
#define CMD_HELP(name, how, args, help) args " - " help,

/* most 1: no words after the name; 0: the line as it came; else up to most words */
typedef struct {
    const char *name;
    union {
        void (*now)(void);
        void (*line)(char *s);       /* s: from the name on */
        void (*words)(char *word[]); /* word[0]: the name, NULL after the last */
    } run;
    uint8_t most;
} command_t;

static const command_t commands[] = {COMMANDS(CMD_ENTRY) DEV_COMMANDS(CMD_ENTRY)};
#define COUNT (sizeof commands / sizeof commands[0])
TEXTS static const char helps[][TEXT_ROW(217)] = {COMMANDS(CMD_HELP) DEV_COMMANDS(CMD_HELP)};
_Static_assert(COUNT == sizeof helps / sizeof helps[0], "a help each");

static void on_help(void)
{
    for (uint32_t i = 0; i < COUNT; i++)
        cmd_printfl("%s%s", commands[i].name, helps[i]);
    cmd_done(NULL);
}

static void run(char *s)
{
    char *word[5] = {0};
    const command_t *c = commands;

    s += strspn(s, " \t");
    size_t len = strcspn(s, " \t");
    while (c < commands + COUNT && (strlen(c->name) != len || strncmp(s, c->name, len) != 0))
        c++;
    if (!*s) {
        cmd_done("empty");
    } else if (c == commands + COUNT) {
        cmd_done("unknown command, try help");
    } else if (!c->most) {
        c->run.line(s);
    } else if (split(s, word, c->most)) {
        if (c->most == 1)
            c->run.now();
        else
            c->run.words(word);
    }
}

static void base64(const uint8_t *p, uint32_t n)
{
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[SHOT_BYTES_PER_LINE / 3 * 4 + 3];
    uint32_t o = 0;

    for (uint32_t i = 0; i < n; i += 3) {
        uint32_t left = n - i, v = (uint32_t)p[i] << 16;
        if (left > 1)
            v |= (uint32_t)p[i + 1] << 8;
        if (left > 2)
            v |= p[i + 2];
        out[o++] = set[v >> 18];
        out[o++] = set[(v >> 12) & 63];
        out[o++] = left > 1 ? set[(v >> 6) & 63] : '=';
        out[o++] = left > 2 ? set[v & 63] : '=';
    }
    out[o++] = '\r';
    out[o++] = '\n';
    plat_serial_write(out, o);
}

/* one strip of the screen per call */
static bool shot_step(void)
{
    uint32_t lines = UI_HEIGHT - cmd_next < UI_STRIP_LINES ? UI_HEIGHT - cmd_next : UI_STRIP_LINES;
    const uint8_t *p = (const uint8_t *)ui_shot(cmd_next, lines);

    if (!p) {
        cmd_done("no picture");
        return true;
    }
    for (uint32_t i = 0, n = lines * UI_WIDTH * 2; i < n; i += SHOT_BYTES_PER_LINE)
        base64(p + i, n - i < SHOT_BYTES_PER_LINE ? n - i : SHOT_BYTES_PER_LINE);
    cmd_next += lines;
    if (cmd_next < UI_HEIGHT)
        return false;
    cmd_done(NULL);
    return true;
}

static bool em4305_say(void)
{
    return cmd_em4305_say(&cmd_next, cmd_print);
}

static bool hts_say(void)
{
    return cmd_hts_say(&cmd_next, cmd_print);
}

static bool mf_say(void)
{
    cmd_magic_status(cmd_print);
    cmd_done(NULL);
    return true;
}

static bool nt_say(void)
{
    cmd_done(write_probe_say(cmd_print));
    return true;
}

static bool pc_say(void)
{
    cmd_done(cmd_pc_say(cmd_print));
    return true;
}

/* what an answer that comes later waits for; UNBROKEN: nothing runs between its rounds */
enum { UNBROKEN, ITSELF, READING, WRITING, RAW };

/* its next lines, true when all are said */
static const struct {
    bool (*say)(void);
    uint8_t wait;
} outs[] = {
    [OUT_SHOT] = {shot_step, UNBROKEN},
    [OUT_KEYS] = {cmd_card_lines, UNBROKEN},
    [OUT_DATA] = {cmd_card_lines, UNBROKEN},
    [OUT_READERS] = {cmd_readers, READING},
    [OUT_LF] = {cmd_lf_table, READING},
    [OUT_EM] = {cmd_em_status, READING},
    [OUT_TAG] = {cmd_tag_status, READING},
    [OUT_FILE] = {cmd_file_step, UNBROKEN},
    [OUT_CARDS] = {cmd_cards_step_out, UNBROKEN},
    [OUT_BLOCK] = {cmd_block_status, READING},
    [OUT_HTS] = {hts_say, READING},
    [OUT_EM4305] = {em4305_say, READING},
    [OUT_NSC] = {cmd_nsc_status, READING},
    [OUT_MF] = {mf_say, WRITING},
    [OUT_NT] = {nt_say, WRITING},
    [OUT_PC] = {pc_say, RAW},
    [OUT_WIFI] = {cmd_wifi_step, ITSELF},
    [OUT_FELICA] = {cmd_felica_say, ITSELF},
    [OUT_SERVICES] = {cmd_card_services, UNBROKEN},
};

/* the answer waits for a job: nothing is half sent between two rounds but whole lines */
static bool waiting(void)
{
    return cmd_sending != OUT_NONE && outs[cmd_sending].wait != UNBROKEN;
}

/* what may run before a pending answer is done: looking, keys and the "stop" forms */
static bool aside(const char *s)
{
    size_t n;

    while (*s == ' ' || *s == '\t')
        s++;
    n = strcspn(s, " \t");
    if (n == 3 && !strncmp(s, "key", 3))
        return true;
    if ((n == 4 && !strncmp(s, "page", 4)) || (n == 5 && !strncmp(s, "texts", 5)))
        return true;
    static const char *const stops[] = {"read", "write", "erase", "keys", "simulate", "freq", "capture"};
    for (uint32_t i = 0; i < sizeof stops / sizeof stops[0]; i++) {
        if (n == strlen(stops[i]) && !strncmp(s, stops[i], n)) {
            s += n;
            while (*s == ' ' || *s == '\t')
                s++;
            n = strcspn(s, " \t");
            return n == 4 && !strncmp(s, "stop", 4) && !s[n + strspn(s + n, " \t")];
        }
    }
    return false;
}

bool cmd_listening(void)
{
    return !held && (cmd_sending == OUT_NONE || waiting());
}

void cmd_byte(uint8_t c)
{
    if (c == '\r' || c == '\n') {
        line[length] = 0;
        if (too_long)
            cmd_done("line too long");
        else if (binary)
            cmd_done("not text");
        else if (length && cmd_sending != OUT_NONE && !aside(line))
            held = true; /* cmd_step() runs it */
        else if (length)
            run(line);
        length = 0;
        too_long = binary = false;
    } else if ((c < 0x20 && c != '\t') || c >= 0x7F) {
        binary = true;
    } else if (length < CMD_LINE_MAX - 1) {
        line[length++] = (char)c;
    } else {
        too_long = true;
    }
}

bool cmd_busy(void)
{
    return cmd_sending != OUT_NONE || held;
}

void cmd_step(void)
{
    uint8_t wait = outs[cmd_sending].wait;

    if (cmd_sending == OUT_NONE) {
        if (held) {
            held = false;
            run(line);
        }
        return;
    }
    if (wait == READING ? reading_checking() : wait == WRITING ? write_busy() : wait == RAW && pcraw_busy()) {
        if (cmd_sending == OUT_NSC && plat_millis() - cmd_next >= STILL_MS) {
            cmd_next = plat_millis();
            cmd_print(T("measuring"));
        }
        return;
    }
    if (outs[cmd_sending].say())
        cmd_sending = OUT_NONE;
}

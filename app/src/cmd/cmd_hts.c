/* SPDX-License-Identifier: MIT */
#include "cmd_hts.h"

#include <stdio.h>
#include <string.h>

#include "cmd_int.h"
#include "hitags.h"
#include "plat.h"
#include "reading.h"
#include "text.h"

#define WORDS    16u /* "lf hts" and every option */
#define IN_A_ROW 12u /* distances on a line */

#define USAGE "lf hts [[login] page <n>|<a>-<b>] [high] [load] [warm] [wait <n>] [break <n>] [repeat <n>] [khz <n>] [none]"

bool cmd_hts_parse(const char *line, const char **why, hts_opt_t *opt)
{
    static const char *const names[] = {"login", "high", "load", "warm", "none", "page", "wait", "break", "repeat", "khz"};
    enum { LOGIN, HIGH, LOAD, WARM, NONE, PAGE, WAIT, BREAK, REPEAT, KHZ, NAMES };
    char copy[80], *word[WORDS + 1] = {0};
    uint32_t n, seen = 0, v = 0;
    bool bad = strlen(line) >= sizeof copy;

    if (strncmp(line, "lf", 2) != 0 || (line[2] != ' ' && line[2] != '\t'))
        return false;
    ok_snprintf(copy, sizeof copy, "%s", line);
    n = cmd_words(copy, word, WORDS);
    if (n < 2 || strcmp(word[1], "hts") != 0)
        return false;
    *opt = HTS_OPT_USUAL;
    for (uint32_t i = 2; i < n && !bad; i++) {
        uint32_t k = 0;
        while (k < NAMES && strcmp(word[i], names[k]) != 0)
            k++;
        bad = k == NAMES || (seen >> k & 1u);
        seen |= 1u << k;
        if (k == PAGE) {
            char *dash = bad || !word[++i] ? NULL : strchr(word[i], '-');
            uint32_t last = 0;
            if (dash) {
                *dash = 0;
                bad = !cmd_number(dash + 1, HTS_PAGES - 1, &last);
            }
            bad = bad || !cmd_number(word[i], HTS_PAGES - 1, &v) || (dash && last < v);
            opt->page = (int8_t)v;
            opt->last = dash ? (int8_t)last : -1;
        } else if (k == WAIT) {
            bad = bad || !cmd_number(word[++i], HTS_WAIT_MOST, &v) || v < HTS_WAIT_LEAST;
            opt->wait = (uint16_t)v;
        } else if (k == BREAK) {
            bad = bad || !cmd_number(word[++i], HTS_BREAK_MOST, &v) || v < HTS_BREAK_LEAST;
            opt->breaks = (uint8_t)v;
        } else if (k == REPEAT) {
            bad = bad || !cmd_number(word[++i], HTS_REPEAT_MOST, &v) || !v;
            opt->repeat = (uint8_t)v;
        } else if (k == KHZ) {
            bad = bad || !cmd_number(word[++i], 500, &v) || !hts_carrier_wait(v);
            opt->khz = (uint16_t)v;
        }
    }
    opt->login = seen >> LOGIN & 1u;
    opt->high = seen >> HIGH & 1u;
    opt->load = seen >> LOAD & 1u;
    opt->warm = seen >> WARM & 1u;
    opt->none = seen >> NONE & 1u;
    if (!bad && !(seen >> WAIT & 1u))
        opt->wait = hts_carrier_wait(opt->khz);
    if (!bad && opt->khz == 500 && !(seen >> REPEAT & 1u))
        opt->repeat = HTS_REPEAT_MOST; /* the first six are not answered in a way to decode */
    /* a login is for a page; without a frame there is nothing to say about one */
    if (opt->login && !(seen >> PAGE & 1u))
        bad = true;
    if (opt->none && (seen & (1u << LOGIN | 1u << PAGE | 1u << WAIT | 1u << BREAK | 1u << REPEAT)))
        bad = true;
    *why = bad ? USAGE : NULL;
    return true;
}

/* "H256": the level held, and for how long */
static void distances(const hts_heard_t *h, void (*print)(const char *))
{
    uint32_t n = h->edges ? h->edges - 1u : 0;
    char s[8 * IN_A_ROW + 4];
    size_t o = 0;

    if (n > HTS_RAW)
        n = HTS_RAW;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t e = h->raw[i];
        o += (size_t)ok_snprintf(s + o, sizeof s - o, " %c%u", !e ? '?' : e & LF_HIGH ? 'L' : 'H',
                              (unsigned)(e & ~LF_HIGH));
        if (i % IN_A_ROW == IN_A_ROW - 1 || i + 1 == n) {
            print(s);
            o = 0;
        }
    }
}

void cmd_hts_heard(const char *name, const hts_heard_t *h, void (*print)(const char *))
{
    char s[64];

    ok_snprintf(s, sizeof s, T("%s: first edge %u us, %u edges"), name, h->first, h->edges);
    print(s);
    distances(h, print);
}

void cmd_hts_trace(void (*print)(const char *))
{
    TEXTS static const char names[][TEXT_ROW(10)] = {"uid", "select", "login", "password", "page 43",
                                        "read",  "write",  "data",  "read back"};
    const hts_trace_t *t;

    for (uint32_t i = 0; (t = hts_trace(i)) != NULL; i++) {
        hts_heard_t h = {.first = t->first,
                         .edges = t->edges > HTS_TRACE_RAW + 1u ? HTS_TRACE_RAW + 1u : t->edges};
        char s[96], page[12] = "";
        memcpy(h.raw, t->raw, sizeof t->raw);
        if (t->step >= HTW_OLD)
            ok_snprintf(page, sizeof page, T(" page %u"), t->page);
        ok_snprintf(s, sizeof s, T("trace %u %s%s: %s, first edge %u us, %u edges"), t->session, names[t->step], page,
                 t->good ? "ok" : "no", t->first, t->edges);
        print(s);
        distances(&h, print);
    }
}

static void exchange(const hts_run_t *r, uint32_t step, void (*print)(const char *))
{
    TEXTS static const char names[HTS_STEPS][TEXT_ROW(12)] = {"uid request", "select", "login", "password", "page"};
    const hts_heard_t *h = &r->heard[step];
    char s[64], name[16];

    if (r->opt.none)
        ok_snprintf(name, sizeof name, T("carrier"));
    else if (step == HTS_UID && r->opt.repeat > 1)
        ok_snprintf(name, sizeof name, "%s %u", names[step], r->before + 1u);
    else
        ok_snprintf(name, sizeof name, step == HTS_PAGE ? "%s %d" : "%s", names[step], r->opt.page);
    if (!h->edges) {
        ok_snprintf(s, sizeof s, "%s: no %s%s", name, r->opt.none ? T("edge") : T("answer"),
                 step == HTS_PASS ? T(", wrong password?") : "");
        print(s);
        return;
    }
    cmd_hts_heard(name, h, print);
    if (r->opt.none)
        return;
    if (!h->good) {
        print(T("no answer: not decoded"));
        return;
    }
    switch (step) {
    case HTS_UID:
        ok_snprintf(s, sizeof s, T("uid %08lX"), (unsigned long)r->uid);
        break;
    case HTS_SELECT:
        ok_snprintf(s, sizeof s, T("config %08lX, crc %s"), (unsigned long)r->config, r->config_right ? T("right") : T("wrong"));
        break;
    case HTS_PAGE:
        ok_snprintf(s, sizeof s, T("data %08lX, crc %s"), (unsigned long)r->data, r->data_right ? T("right") : T("wrong"));
        break;
    default:
        ok_snprintf(s, sizeof s, "01");
    }
    print(s);
}

/* one of several pages: the word only */
static void page_line(const hts_run_t *r, uint32_t i, void (*print)(const char *))
{
    char s[48];
    unsigned page = (unsigned)(r->opt.page + (int)i);

    if (r->got[i / 8] >> i % 8 & 1u)
        ok_snprintf(s, sizeof s, T("page %u: %08lX crc %s"), page, (unsigned long)r->words[i],
                 r->right[i / 8] >> i % 8 & 1u ? T("right") : T("wrong"));
    else
        ok_snprintf(s, sizeof s, T("page %u: not decoded"), page);
    print(s);
}

bool cmd_hts_say(uint32_t *next, void (*print)(const char *))
{
    const hts_run_t *r = reading_hts_run();
    char s[80];

    if (!r) {
        print(T("error stopped"));
        return true;
    }
    if (!*next) {
        const hts_opt_t *o = &r->opt;
        size_t n = (size_t)ok_snprintf(s, sizeof s, T("pb3 %s, pb4 %s"), o->high ? T("high") : T("low"), o->load ? T("high") : T("low"));
        if (o->khz != 125)
            n += (size_t)ok_snprintf(s + n, sizeof s - n, T(", %u kHz"), o->khz);
        if (!o->none)
            n += (size_t)ok_snprintf(s + n, sizeof s - n, T(", break %u, wait %u, repeat %u"), o->breaks, o->wait, o->repeat);
        ok_snprintf(s + n, sizeof s - n, ", %s%s", o->warm ? T("warm") : T("cold"), o->none ? T(", none") : "");
        print(s);
    }
    /* first the UID requests before the last, then the steps */
    if (*next < r->before) {
        uint32_t k = (*next)++;
        if (r->tried[k].edges)
            ok_snprintf(s, sizeof s, T("uid request %lu: first edge %u us, %u edges, not decoded"), (unsigned long)k + 1,
                     r->tried[k].first, r->tried[k].edges);
        else
            ok_snprintf(s, sizeof s, T("uid request %lu: no answer"), (unsigned long)k + 1);
        print(s);
        return false;
    }
    uint32_t step = *next - r->before;
    bool several = r->opt.last >= 0;
    while (step < HTS_STEPS && (!r->heard[step].sent || (several && step == HTS_PAGE)))
        step++;
    if (step < HTS_STEPS) {
        exchange(r, step, print);
        *next = r->before + step + 1;
        return false;
    }
    uint32_t i = step - HTS_STEPS;
    if (several && i < r->at && i < HTS_PAGES) {
        page_line(r, i, print);
        *next = r->before + step + 1;
        return false;
    }
    if (r->end == HTS_NEEDS_LOGIN)
        print(T("needs login"));
    print("ok");
    return true;
}

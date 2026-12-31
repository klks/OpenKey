/* SPDX-License-Identifier: MIT */
/* "lf em4305 info": what an EM4305 on the back answers. Reading and logins only. docs/WRITE.md */
#include <stdio.h>
#include <string.h>

#include "cmd_int.h"
#include "reading.h"
#include "text.h"

#define PER_LINE 8u
#define WORDS    (0xFFFFu & ~(1u << 2)) /* word 2 can only be written */

static void word_line(const em4305_job_t *j, uint32_t w, void (*print)(const char *))
{
    char s[80];

    if (j->got >> w & 1u)
        ok_snprintf(s, sizeof s, T("word %02u %08lX"), (unsigned)w, (unsigned long)j->word[w]);
    else
        ok_snprintf(s, sizeof s, T("word %02u no answer"), (unsigned)w);
    print(s);
}

static void config_line(uint32_t c, void (*print)(const char *))
{
    TEXTS static const char coding[4][TEXT_ROW(11)] = {"other", "Manchester", "biphase", "other"};
    char s[100];

    ok_snprintf(s, sizeof s, T("config: %lu periods, %s, sends to word %lu, read login %s, write login %s%s"),
             (unsigned long)((c & 63u) * 2u + 2u), coding[c >> 6 & 3u], (unsigned long)(c >> 14 & 15u),
             c >> 18 & 1u ? T("yes") : "no", c >> 20 & 1u ? T("yes") : "no", c >> 24 & 1u ? T(", reader talks first") : "");
    print(s);
}

/* what the decoder made of the first question, in one coding at one rate */
static void seen_line(const em4305_job_t *j, uint32_t m, void (*print)(const char *))
{
    const em4305_seen_t *v = &j->seen[m];
    const char *coding = m < EM4305_RATES ? T("Manchester") : T("biphase");
    unsigned periods = m % EM4305_RATES ? 32u : 64u;
    char s[100];

    if (v->preamble_us)
        ok_snprintf(s, sizeof s, T("%s %u: %u bits in a row, preamble ends at %u us"), coding, periods, v->run,
                 v->preamble_us);
    else
        ok_snprintf(s, sizeof s, T("%s %u: %u bits in a row, no preamble"), coding, periods, v->run);
    print(s);
}

/* line n of the answer; false: there is none */
static bool line(const em4305_job_t *j, uint32_t n, void (*print)(const char *))
{
    static const char *const logins[EM4305_LOGINS] = {"none", "00000000", "84AC15E2"};
    char s[100];

    if (!n) {
        if (j->found)
            ok_snprintf(s, sizeof s, T("type %lu, login %s, answers %s at %u periods, start gap %u us"),
                     (unsigned long)em4305_type(j->word[0]), logins[j->login], j->biphase ? T("biphase") : T("Manchester"),
                     j->periods, j->lead);
        else
            ok_snprintf(s, sizeof s, T("no answer, start gap %u us"), j->lead);
        print(s);
        return true;
    }
    n--;
    if (j->found) {
        for (uint32_t w = 0; w < EM4305_WORDS; w++) {
            if (!(WORDS >> w & 1u))
                continue;
            if (!n--) {
                word_line(j, w, print);
                return true;
            }
        }
        if (j->got >> 4 & 1u && !n--) {
            config_line(j->word[4], print);
            return true;
        }
    }
    if (!j->raw)
        return false;
    uint32_t edges = (j->raw_n + PER_LINE - 1u) / PER_LINE;
    if (n >= edges) {
        if (n - edges >= EM4305_MODES)
            return false;
        seen_line(j, n - edges, print);
        return true;
    }
    /* + the level after the edge is high, - low; us since the one before */
    size_t at = (size_t)ok_snprintf(s, sizeof s, T("edges"));
    for (uint32_t i = n * PER_LINE; i < j->raw_n && i < (n + 1) * PER_LINE; i++)
        at += (size_t)ok_snprintf(s + at, sizeof s - at, " %c%u", j->raw[i] & 0x8000u ? '+' : '-', j->raw[i] & 0x7FFFu);
    print(s);
    return true;
}

bool cmd_em4305_say(uint32_t *next, void (*print)(const char *))
{
    const em4305_job_t *j = reading_em4305_job();

    if (!j) {
        print(T("error stopped"));
        return true;
    }
    if (line(j, *next, print)) {
        (*next)++;
        return false;
    }
    print("ok");
    return true;
}

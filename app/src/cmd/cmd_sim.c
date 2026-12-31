/* SPDX-License-Identifier: MIT */
#include "cmd_sim.h"

#include <stdio.h>
#include <string.h>

#include "card.h"
#include "cardmode.h"
#include "cards.h"
#include "cmd_int.h"
#include "lf_id.h"
#include "memcard.h"
#include "sim.h"
#include "sim_lf.h"
#include "sim_save.h"
#include "text.h"
#include "ui.h"

#define WORDS 4u

/* what a reader wrote */
static void written(const cm_counts_t *k, void (*print)(const char *))
{
    const char *file = sim_saved();
    char s[80], line[CARDS_FILE_MAX + 8];

    ok_snprintf(s, sizeof s, T("writes %lu"), (unsigned long)k->writes);
    print(s);
    ok_snprintf(s, sizeof s, T("changed %lu"), (unsigned long)k->changed);
    print(s);
    ok_snprintf(line, sizeof line, T("saved %s"), file ? file : "-");
    print(line);
    if (sim_not_saved()) {
        ok_snprintf(s, sizeof s, T("not saved: %s"), sim_not_saved());
        print(s);
    }
}

static void status(void (*print)(const char *))
{
    TEXTS static const char states[][TEXT_ROW(13)] = {"idle", "sending", "ended", "no reader", "no card mode"};
    TEXTS static const char chips[][TEXT_ROW(13)] = {"unknown", "no card mode", "card mode"};
    const card_t *c = memcard();
    const char *why = sim_card_refused();
    char s[80], hex[2 * ISO_UID_MAX + 1], number[FDXB_DIGITS + 1];
    uint32_t frames, late;

    ok_snprintf(s, sizeof s, T("state %s"), states[sim_state()]);
    print(s);
    if (why) {
        ok_snprintf(s, sizeof s, T("card %s"), why);
    } else if (sim_iso_a()) {
        card_hex(hex, c->id.uid, c->id.uid_len, 0);
        ok_snprintf(s, sizeof s, T("card iso14443a %s"), hex);
    } else if (sim_felica()) {
        card_hex(hex, c->fel.idm, FEL_ID, 0);
        ok_snprintf(s, sizeof s, T("card felica %s"), hex);
    } else if (c->kind == CARD_NSC) {
        card_hex(hex, c->em_id, EM4100_ID, 0);
        ok_snprintf(s, sizeof s, T("card nsc %s"), hex);
    } else if (c->kind == CARD_FDXB) {
        card_fdxb_digits(number, c->fdx_number);
        ok_snprintf(s, sizeof s, T("card fdx-b %03u %s"), c->fdx_country, number);
    } else if (c->kind == CARD_HID) {
        char bits[HID_DIGITS + 1];
        hid_hex(bits, c->hid);
        ok_snprintf(s, sizeof s, T("card hid %s"), bits);
    } else if (card_is_id(c)) {
        uint8_t data[LFID_BYTES];
        char text[2 * LFID_BYTES + 1];
        card_hex(text, data, lfid_bytes(c, data), 0);
        ok_snprintf(s, sizeof s, T("card %s %s"), c->kind == CARD_SID ? T("sid") : T("gid"), text);
    } else {
        card_hex(hex, c->em_id, EM4100_ID, 0);
        ok_snprintf(s, sizeof s, T("card em4100 %s"), hex);
    }
    print(s);
    if (why)
        ok_snprintf(s, sizeof s, T("carrier -"));
    else if (c->kind == CARD_FDXB)
        ok_snprintf(s, sizeof s, T("carrier 134.2"));
    else
        ok_snprintf(s, sizeof s, T("carrier %u"), (unsigned)sim_carrier());
    print(s);
    ok_snprintf(s, sizeof s, T("polarity %s"), sim_inverted() ? T("inverted") : T("normal"));
    print(s);
    sim_counts(&frames, &late);
    ok_snprintf(s, sizeof s, T("frames %lu"), (unsigned long)frames);
    print(s);
    ok_snprintf(s, sizeof s, T("late %lu"), (unsigned long)late);
    print(s);
    ok_snprintf(s, sizeof s, T("seconds %lu"), (unsigned long)sim_seconds());
    print(s);
    ok_snprintf(s, sizeof s, T("rate %lu/s"), (unsigned long)sim_rate());
    print(s);
    ok_snprintf(s, sizeof s, T("loop %lu ms"), (unsigned long)sim_round_ms());
    print(s);
    if (c->kind != CARD_NSC && !sim_iso_a() && !sim_felica())
        return;
    cm_counts_t k;
    cm_counts(&k);
    ok_snprintf(s, sizeof s, T("chip %s"), chips[cm_known()]);
    print(s);
    ok_snprintf(s, sizeof s, T("unsent %lu"), (unsigned long)k.unsent);
    print(s);
    if (c->kind == CARD_NSC)
        return;
    ok_snprintf(s, sizeof s, T("heard %lu"), (unsigned long)k.heard);
    print(s);
    if (sim_felica()) {
        ok_snprintf(s, sizeof s, T("polls %lu"), (unsigned long)k.polls);
        print(s);
        ok_snprintf(s, sizeof s, T("answers %lu"), (unsigned long)k.answers);
        print(s);
        if (k.other)
            ok_snprintf(s, sizeof s, T("other %lu last %02X"), (unsigned long)k.other, k.last);
        else
            ok_snprintf(s, sizeof s, T("other 0 last -"));
        print(s);
        ok_snprintf(s, sizeof s, T("bad %lu"), (unsigned long)k.bad);
        print(s);
        ok_snprintf(s, sizeof s, T("react %lu us"), (unsigned long)k.react_us);
        print(s);
        ok_snprintf(s, sizeof s, T("reads %lu"), (unsigned long)k.reads);
        print(s);
        ok_snprintf(s, sizeof s, T("refused %lu"), (unsigned long)k.refused);
        print(s);
        if (sim_written())
            written(&k, print);
        return;
    }
    ok_snprintf(s, sizeof s, T("selects %lu"), (unsigned long)k.selects);
    print(s);
    ok_snprintf(s, sizeof s, T("react %lu us"), (unsigned long)k.react_us);
    print(s);
    if (sim_sectors()) {
        ok_snprintf(s, sizeof s, T("logins %lu"), (unsigned long)k.logins);
        print(s);
        ok_snprintf(s, sizeof s, T("wrong %lu"), (unsigned long)k.wrong);
        print(s);
    } else if (!sim_pages()) {
        return;
    }
    ok_snprintf(s, sizeof s, T("reads %lu"), (unsigned long)k.reads);
    print(s);
    ok_snprintf(s, sizeof s, T("refused %lu"), (unsigned long)k.refused);
    print(s);
    if (!sim_written())
        return;
    written(&k, print);
    if (!sim_sectors())
        return;
    ok_snprintf(s, sizeof s, T("slow %lu us"), (unsigned long)k.slow_us);
    print(s);
}

/* [kHz] [inverted] */
static const char *start(char *word[], uint32_t n)
{
    bool inverted = n && !strcmp(word[n - 1], "inverted");
    uint32_t khz = 0;

    if (inverted)
        n--;
    if (n > 1)
        return T("simulate start [kHz] [inverted]");
    if (n) {
        const char *p = word[0];
        for (; *p >= '0' && *p <= '9' && khz < 1000; p++)
            khz = khz * 10 + (uint32_t)(*p - '0');
        if (*p || !khz)
            return T("simulate start [kHz] [inverted]");
    }
    if (sim_busy())
        return T("busy");
    const char *why = sim_card_refused(), *before = ui_page();
    if (why)
        return why;
    uint32_t own = sim_carrier();
    ui_open("simulate"); /* leaving that page stops it */
    if (khz)
        why = sim_set_carrier(khz);
    if (!why)
        why = sim_start(inverted);
    if (why) {
        sim_own_carrier();
        if (sim_carrier() != own)
            sim_set_carrier(own);
        ui_open(before);
    }
    return why;
}

bool cmd_sim(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char copy[64], *word[WORDS + 1] = {0};

    if (strncmp(line, "simulate", 8) != 0 || (line[8] && line[8] != ' ' && line[8] != '\t'))
        return false;
    *why = NULL;
    *changed = false;
    ok_snprintf(copy, sizeof copy, "%s", line);
    uint32_t n = cmd_words(copy, word, WORDS + 1);
    if (strlen(line) >= sizeof copy || n > WORDS) {
        *why = T("too many words");
        return true;
    }
    if (n == 1) {
        status(print);
        return true;
    }
    if (!strcmp(word[1], "start")) {
        *why = start(word + 2, n - 2);
    } else if (!strcmp(word[1], "stop") && n == 2) {
        sim_stop();
    } else {
        *why = T("simulate, simulate start [kHz] [inverted] or simulate stop");
        return true;
    }
    *changed = !*why;
    return true;
}

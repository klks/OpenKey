/* SPDX-License-Identifier: MIT */
#include "cmd_freq.h"

#include <stdio.h>
#include <string.h>

#include "freq.h"
#include "text.h"
#include "ui.h"

static void state(void (*print)(const char *))
{
    TEXTS static const char name[][TEXT_ROW(10)] = {"idle", "measuring", "stopped"};
    char s[40];
    freq_t f;

    freq_get(&f);
    print(name[f.state]);
    if (f.hz) {
        ok_snprintf(s, sizeof s, T("lf %lu Hz"), (unsigned long)f.hz);
        print(s);
        ok_snprintf(s, sizeof s, T("level %lu"), (unsigned long)f.level);
        print(s);
        ok_snprintf(s, sizeof s, T("setting %lu"), (unsigned long)f.setting);
        print(s);
        ok_snprintf(s, sizeof s, T("age %lu ms"), (unsigned long)f.age);
        print(s);
    } else {
        print(T("lf none"));
    }
    if (f.hf) {
        print(T("hf noticed"));
        ok_snprintf(s, sizeof s, T("age %lu ms"), (unsigned long)f.hf_age);
        print(s);
    } else {
        print(T("hf none"));
    }
    print(!f.u8_known && !f.u8 ? T("u8 unknown") : f.u8 ? T("u8 yes") : T("u8 no"));
}

bool cmd_freq(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    if (strncmp(line, "freq", 4) != 0 || (line[4] && line[4] != ' ' && line[4] != '\t'))
        return false;
    const char *a = line + 4;
    while (*a == ' ' || *a == '\t')
        a++;
    *why = NULL;
    *changed = false;
    if (!*a) {
        state(print);
    } else if (!strcmp(a, "start")) {
        *why = freq_refused();
        if (!*why) {
            ui_open("frequency");
            *why = freq_start();
            *changed = !*why;
        }
    } else if (!strcmp(a, "stop")) {
        freq_stop();
        *changed = true;
    } else {
        *why = T("freq [start|stop]");
    }
    return true;
}

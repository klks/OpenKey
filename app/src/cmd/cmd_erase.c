/* SPDX-License-Identifier: MIT */
#include "cmd_erase.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cmd_int.h"
#include "erase.h"
#include "plat.h"
#include "text.h"
#include "ui.h"

#define WORDS 3u

/* a line that forbids the start begins with "!" */
static void say(void *ctx, const char *s, bool red)
{
    void (*print)(const char *) = *(void (**)(const char *))ctx;
    char out[110];

    ok_snprintf(out, sizeof out, "%s%s", red ? "! " : "  ", s);
    print(out);
}

/* each chip with its own answer to "can it start"; the shown one marked */
static void chips(void (*print)(const char *))
{
    bool shown = erase_shows_lf();
    char s[60];

    for (uint32_t lf = 0; lf < 2; lf++) {
        erase_show(lf);
        ok_snprintf(s, sizeof s, T("chip %s %s%s: start %s"), lf ? "lf" : "hf", erase_uid(),
                 (bool)lf == shown ? T(" (shown)") : "", erase_allowed() ? T("possible") : T("not possible"));
        print(s);
    }
    erase_show(shown);
}

static void status(void (*print)(const char *))
{
    TEXTS static const char states[][TEXT_ROW(8)] = {"idle", "looking", "ready", "writing", "asking", "done"};
    TEXTS static const char results[][TEXT_ROW(13)] = {"none", "complete", "data only", "not finished"};
    char s[60];
    write_state_t state = erase_state();

    ok_snprintf(s, sizeof s, T("state %s"), states[state]);
    print(s);
    if (erase_two())
        chips(print);
    if (*erase_uid()) {
        ok_snprintf(s, sizeof s, T("card %s"), erase_uid());
        print(s);
    }
    erase_lines(say, &print);
    if (state == WRITE_WRITING) {
        ok_snprintf(s, sizeof s, T("progress %u"), (unsigned)erase_percent());
        print(s);
    }
    if (state == WRITE_DONE) {
        ok_snprintf(s, sizeof s, T("result %s"), results[write_result()]);
        print(s);
    }
    if (state == WRITE_READY) {
        ok_snprintf(s, sizeof s, T("start %s"), erase_allowed() ? T("possible") : T("not possible"));
        print(s);
    }
}

bool cmd_erase(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char copy[64], *word[WORDS + 1] = {0};

    if (strncmp(line, "erase", 5) != 0 || (line[5] && line[5] != ' ' && line[5] != '\t'))
        return false;
    *why = NULL;
    *changed = false;
    ok_snprintf(copy, sizeof copy, "%s", line);
    uint32_t n = cmd_words(copy, word, WORDS + 1);
    const char *a = word[1], *b = word[2];
    if (strlen(line) >= sizeof copy || n > WORDS) {
        *why = T("too many words");
        return true;
    }
    if (!a) {
        status(print);
        return true;
    }
    if (!strcmp(a, "look") && !b) {
        *why = app_erase_look();
        if (!*why)
            ui_open("erase");
    } else if (!strcmp(a, "show") && b && (!strcmp(b, "hf") || !strcmp(b, "lf"))) {
        if (!erase_show(!strcmp(b, "lf")))
            *why = T("no two chips to choose from");
    } else if (!strcmp(a, "go") && b) {
        *why = erase_go(plat_millis(), b);
    } else if (!strcmp(a, "stop") && !b) {
        if (erase_state() != WRITE_IDLE)
            write_stop();
    } else {
        *why = T("erase, erase look, erase show hf|lf, erase go <uid> or erase stop");
        return true;
    }
    *changed = !*why;
    return true;
}

/* SPDX-License-Identifier: MIT */
#include "cmd_capture.h"

#include <stdio.h>
#include <string.h>

#include "capture.h"
#include "capture_save.h"
#include "cmd_int.h"
#include "sim.h"
#include "text.h"
#include "ui.h"

#define WORDS 2u

static void status(void (*print)(const char *))
{
    const uint8_t *u = capture_uid();
    char s[96];

    ok_snprintf(s, sizeof s, T("state %s"), capture_active() ? T("capturing") : T("idle"));
    print(s);
    ok_snprintf(s, sizeof s, "uid %02X%02X%02X%02X", u[0], u[1], u[2], u[3]);
    print(s);
    ok_snprintf(s, sizeof s, "logins %lu of %u", (unsigned long)capture_count(), (unsigned)CAPTURE_MAX);
    print(s);
    for (uint32_t i = 0; i < capture_count(); i++) {
        const capture_login_t *l = capture_login(i);
        const uint8_t *nt = l->nt, *nr = l->answer, *ar = l->answer + 4;
        ok_snprintf(s, sizeof s,
                    "login %lu %02X %c nt %02X%02X%02X%02X nr %02X%02X%02X%02X ar %02X%02X%02X%02X",
                    (unsigned long)i, l->cmd[1], l->cmd[0] == 0x61 ? 'B' : 'A', nt[0], nt[1], nt[2],
                    nt[3], nr[0], nr[1], nr[2], nr[3], ar[0], ar[1], ar[2], ar[3]);
        print(s);
    }
    if (capture_save_text()) {
        ok_snprintf(s, sizeof s, T("saved %s"), capture_save_text());
        print(s);
    }
}

/* Begin a session: the card side answers a reader and the store records its logins. Opens the page,
 * where a stop (or BACK) saves and leaving stops. Refuses if reader 1 has no card mode. */
static const char *start(void)
{
    bool other = !strcmp(ui_page(), "simulate");

    if (other && sim_busy())
        return T("busy");
    if (other)
        ui_open("capture"); /* first: leaving SIMULATE stops the card side */
    const char *why = sim_capture_start();
    if (why) {
        if (other)
            ui_open("simulate");
        return why;
    }
    ui_open("capture"); /* leaving that page stops it */
    return NULL;
}

bool cmd_capture(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char copy[32], *word[WORDS + 1] = {0};
    uint32_t n;

    if (strncmp(line, "capture", 7) != 0 || (line[7] && line[7] != ' ' && line[7] != '\t'))
        return false;
    *why = NULL;
    *changed = false;
    ok_snprintf(copy, sizeof copy, "%s", line);
    n = cmd_words(copy, word, WORDS + 1);
    if (strlen(line) >= sizeof copy || n > WORDS) {
        *why = T("too many words");
        return true;
    }
    if (n == 1) {
        status(print);
        return true;
    }
    if (!strcmp(word[1], "start")) {
        *why = start();
    } else if (!strcmp(word[1], "stop") && n == 2) {
        if (capture_active()) {
            sim_stop(); /* saves them, onto the drive for the PC to read */
            if (capture_count() && !capture_save_busy())
                *why = capture_save_text();
        }
    } else {
        *why = T("capture, capture start or capture stop");
        return true;
    }
    *changed = !*why;
    return true;
}

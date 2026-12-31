/* SPDX-License-Identifier: MIT */
#include "cmd_write.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "cmd_hts.h"
#include "cmd_int.h"
#include "iso14443a.h"
#include "plat.h"
#include "text.h"
#include "ui.h"
#include "write.h"

#define WORDS 4u

/* a line that forbids the start begins with "!" */
static void say(void *ctx, const char *s, bool red)
{
    void (*print)(const char *) = *(void (**)(const char *))ctx;
    char out[110];

    ok_snprintf(out, sizeof out, "%s%s", red ? "! " : "  ", s);
    print(out);
}

static void status(void (*print)(const char *))
{
    TEXTS static const char states[][TEXT_ROW(8)] = {"idle", "looking", "ready", "writing", "asking", "done"};
    TEXTS static const char results[][TEXT_ROW(13)] = {"none", "complete", "data only", "not finished"};
    char s[140];
    write_state_t state = write_state();

    ok_snprintf(s, sizeof s, T("state %s"), states[state]);
    print(s);
    if (*write_blank_uid()) {
        ok_snprintf(s, sizeof s, T("blank %s"), write_blank_uid());
        print(s);
    }
    write_page_lines(say, &print);
    if (state == WRITE_WRITING) {
        ok_snprintf(s, sizeof s, T("progress %u"), (unsigned)write_percent());
        print(s);
    }
    if (state == WRITE_ASKING) {
        write_question(s, sizeof s);
        for (char *p = s; *p; p++) {
            if (*p == '\n')
                *p = ' ';
        }
        print(s);
    }
    if (state == WRITE_DONE) {
        ok_snprintf(s, sizeof s, T("result %s"), results[write_result()]);
        print(s);
        cmd_hts_trace(print); /* of a K8678 or ID8211: what each answer was judged as */
    }
    if (write_seal_offered())
        print(T("seal possible"));
    if (state == WRITE_READY) {
        ok_snprintf(s, sizeof s, T("start %s"), write_allowed() ? T("possible") : T("not possible"));
        print(s);
    }
}

void cmd_magic_status(void (*print)(const char *))
{
    write_magic_lines(say, &print);
}

/* "phone [start|card|add|write]", docs/PHONE.md; its writes go on with `write go`, `uid` and `stop` */
static bool cmd_phone(const char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char s[60];

    if (strncmp(line, "phone", 5) || (line[5] && line[5] != ' ' && line[5] != '\t'))
        return false;
    for (line += 5; *line == ' ' || *line == '\t';)
        line++;
    *why = NULL;
    *changed = false;
    if (!*line) {
        const char *no = phone_check();
        ok_snprintf(s, sizeof s, T("page %s"), ui_page());
        print(s);
        print(no ? no : T("card can be copied"));
        return true;
    }
    if (!strcmp(line, "start")) {
        ui_open("phone");
    } else if (!strcmp(line, "add")) {
        if (write_busy()) {
            *why = T("busy");
        } else {
            write_drop();
            ui_open("phone_add");
        }
    } else if (!strcmp(line, "card") || !strcmp(line, "write")) {
        bool card = *line == 'c';
        *why = app_write_look_phone(card ? PHONE_CARD : PHONE_IMAGE);
        if (!*why)
            ui_open(card ? "phone_card" : "phone_write");
    } else {
        *why = T("phone, phone start, phone card, phone add or phone write");
    }
    *changed = !*why;
    return true;
}

bool cmd_write(char *line, void (*print)(const char *), const char **why, bool *changed)
{
    char copy[64], *word[WORDS + 1] = {0};

    if (cmd_phone(line, print, why, changed))
        return true;
    if (strncmp(line, "write", 5) != 0 || (line[5] && line[5] != ' ' && line[5] != '\t'))
        return false;
    *why = NULL;
    *changed = false;
    ok_snprintf(copy, sizeof copy, "%s", line);
    uint32_t n = cmd_words(copy, word, WORDS + 1);
    const char *a = word[1], *b = word[2], *c = word[3];
    if (strlen(line) >= sizeof copy || n > WORDS) {
        *why = T("too many words");
        return true;
    }
    if (!a) {
        status(print);
        return true;
    }
    uint32_t khz = 0;
    const char *d = c ? c : "";
    while (*d >= '0' && *d <= '9' && khz < 1000)
        khz = khz * 10 + (uint32_t)(*d++ - '0');
    if (*d)
        khz = 0;
    bool at = !strcmp(a, "look") && b && c && !strcmp(b, "khz");
    bool seal = !strcmp(a, "seal") && b;
    if (seal && (!c || strcmp(c, "ok"))) {
        *why = T("write seal <uid> ok: it cannot be undone");
    } else if (seal) {
        *why = write_seal(plat_millis(), b);
    } else if (c && !at) {
        *why = T("too many words");
    } else if (!strcmp(a, "look") && (!b || at)) {
        *why = at ? app_write_look_at(khz) : app_write_look();
        if (!*why)
            ui_open("write");
    } else if (!strcmp(a, "go") && b) {
        *why = write_go(plat_millis(), b);
    } else if (!strcmp(a, "uid") && b) {
        *why = write_answer(plat_millis(), strcmp(b, "no") ? b : NULL);
    } else if (!strcmp(a, "as") && b && (!strcmp(b, "id82") || !strcmp(b, "t55"))) {
        if (!write_as(!strcmp(b, "id82")))
            *why = T("no such choice for this blank");
    } else if (!strcmp(a, "stop") && !b) {
        write_stop();
    } else {
        *why = T("write, write look [khz <n>], write as id82|t55, write go <uid>, write uid <uid|no>, write seal <uid> ok or write stop");
        return true;
    }
    *changed = !*why;
    return true;
}

/* SPDX-License-Identifier: MIT */
/* The commands of the saved cards. */
#include "cmd_int.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "card.h"
#include "cards.h"
#include "plat.h"
#include "session.h"
#include "sim.h"
#include "text.h"

#define NAMES_PER_STEP      6u   /* each is read from the drive */
#define ANSWER_MS           1500u /* a command waits no longer for the drive */

static uint32_t asked; /* when a command that waits came */

static bool is_word(const char *s, const char *word)
{
    while (*word && *s && (*s | 0x20) == *word)
        s++, word++;
    return !*word;
}

/* true and cut off if the text ends in " ok" */
static bool take_ok(char *s)
{
    size_t n = strlen(s);

    if (n < 3 || strcmp(s + n - 3, " ok") != 0)
        return false;
    n -= 3;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    s[n] = 0;
    return true;
}

/* file names may have spaces: the name starts after the last extension */
static char *after_file(char *s)
{
    char *name = NULL;

    for (char *p = s; *p; p++) {
        uint32_t n = is_word(p, ".nfc ") || is_word(p, ".t55 ") ? 5 : is_word(p, ".rfid ") ? 6 : 0;
        if (n)
            name = p + n - 1; /* the space */
    }
    if (name) {
        *name++ = 0;
        while (*name == ' ' || *name == '\t')
            name++;
    }
    return name;
}

/* save, load, rename, delete: rest is what follows the command */
void cmd_file_command(const char *c, char *rest)
{
    const char *why;

    if (!strcmp(c, "save")) {
        why = !strcmp(rest, "replace") ? cards_replace() : cards_save(*rest ? rest : NULL);
    } else if (!strcmp(c, "load")) {
        bool confirmed = take_ok(rest);
        if (!*rest)
            why = T("which file");
        else if (cards_unsaved() && !confirmed)
            why = T("the card in memory is not saved: load <file> ok");
        else {
            sim_stop(); /* what a reader wrote last is not for the next card */
            why = cards_load(rest);
        }
    } else if (!strcmp(c, "delete")) {
        why = take_ok(rest) ? cards_delete(rest) : T("needs ok: it deletes");
    } else {
        char *name = after_file(rest);
        why = name ? cards_rename(rest, name) : T("rename <file> <name>");
    }
    if (why) {
        cmd_done(why);
        return;
    }
    cmd_acted();
    /* what has to wait for the PC answers at once */
    if (cards_waiting() && !session_quiet())
        cmd_done(NULL);
    else
        cmd_sending = OUT_FILE, asked = plat_millis();
}

bool cmd_file_step(void)
{
    if (cards_busy()) {
        if (plat_millis() - asked < ANSWER_MS)
            return false;
        cmd_done(NULL);
        return true;
    }
    if (!cards_error() && (cards_op() == CARDS_SAVE || cards_op() == CARDS_REPLACE))
        cmd_print(cards_result());
    cmd_done(cards_error());
    return true;
}

void cmd_list_cards(void)
{
    const char *why = !app_layout() ? T("no drive") : app_running(RUN_CARDS | RUN_JOB) ? T("busy") : NULL;

    if (why) {
        cmd_done(why);
        return;
    }
    if (!cards_listed())
        cards_scan(NULL);
    cmd_sending = OUT_CARDS;
    cmd_next = 0;
    asked = plat_millis();
}

bool cmd_cards_step_out(void)
{
    char name[CARDS_FILE_MAX + 1], head[12];

    if (cards_scanning()) {
        if (plat_millis() - asked < ANSWER_MS)
            return false;
        cmd_done(T("the drive is busy"));
        return true;
    }
    if (!cards_listed()) {
        cmd_done(cards_list_error() ? cards_list_error() : T("the drive changed"));
        return true;
    }
    for (uint32_t n = 0; cmd_next < cards_count() && n < NAMES_PER_STEP; cmd_next++, n++) {
        if (!cards_name(cmd_next, name, sizeof name))
            continue;
        ok_snprintf(head, sizeof head, "%lu ", (unsigned long)(cmd_next + 1));
        cmd_put(head);
        cmd_put(name);
        cmd_put(" ");
        cmd_print(cardfile_kind_name(cards_kind(cmd_next)));
    }
    if (cmd_next < cards_count())
        return false;
    if (cards_more())
        cmd_print(T("more files are left out"));
    cmd_done(NULL);
    return true;
}

/* SPDX-License-Identifier: MIT */
/* The guide of "Clone card": a line on the card and write pages that says what to do next (docs/CARD.md). */
#include <stdio.h>
#include <string.h>

#include "card.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "reading.h"
#include "text.h"
#include "ui_int.h"
#include "write.h"

static bool on;
static uint32_t before;  /* generation of a card that does not count as read here */
static bool looking;     /* a detect is under way */
static uint32_t found;   /* cards the last detect of the guide found, 0: none */
static char kind[24];    /* of the first */

static void forget(void)
{
    before = memcard_generation();
    looking = false;
    found = 0;
}

void ui_clone_start(void)
{
    on = true;
    forget();
}

void ui_clone_end(void)
{
    on = false;
}

bool ui_clone_on(void)
{
    return on;
}

/* a detect that has ended: what it found, without tags that READ brings no card from */
static void take(void)
{
    found = 0;
    if (!reading_detecting() || reading_end() != END_FOUND)
        return;
    for (uint32_t i = 0; i < reading_found_count(); i++) {
        const read_found_t *f = reading_found(i);
        char id[2 * ISO_UID_MAX + 1];

        if (f->kind == FOUND_SEVERAL || f->kind == FOUND_BLANK || f->kind == FOUND_UNKNOWN)
            continue;
        if (!found++)
            reading_describe(f, kind, sizeof kind, id);
    }
}

void ui_clone_step(void)
{
    if (!on)
        return;
    if (reading_active()) {
        looking = reading_detecting();
    } else if (looking) {
        looking = false;
        take();
    }
}

static bool read_here(void)
{
    return memcard_generation() != before && memcard_from_reader() && !reading_active();
}

/* of the card side: 1 nothing yet, 2 detected or being read, 3 read */
static uint32_t stage(void)
{
    ui_clone_step();
    if (reading_active())
        return reading_detecting() ? 1 : 2;
    return read_here() ? 3 : found ? 2 : 1;
}

bool ui_clone_back(void)
{
    uint32_t at = stage();

    if (at == 3)
        before = memcard_generation();
    else if (found)
        found = 0;
    else
        return false;
    return true;
}

void ui_clone_state(ui_print_t print)
{
    char s[40];

    if (!on) {
        print(T("guide off"));
        return;
    }
    ok_snprintf(s, sizeof s, T("guide step %u page %s"), !strcmp(ui_page(), "write") ? 4u : (unsigned)stage(), ui_page());
    print(s);
}

/* what of the card is not read, in sectors, pages or blocks; 0: all of it */
static uint32_t missing(const card_t *c, const char **unit)
{
    uint32_t n = 0;

    if (c->kind == CARD_CLASSIC) {
        *unit = T("sector");
        n = mfc_types[c->type].sectors - mfc_sectors_read(c);
    } else if (c->kind == CARD_ULTRALIGHT) {
        *unit = T("page");
        n = c->nt.pages - nt_pages_read(c);
    } else if (c->kind == CARD_T5577) {
        *unit = T("block");
        card_t55_used(c, &n);
    }
    return n;
}

static void after_read(char *to, size_t size)
{
    const card_t *c = memcard();
    const char *unit = "", *s;
    uint32_t n;

    if (card_uid_only(c)) {
        s = T("3 of 4: only the UID copies.\nBlank on, then press WRITE.");
    } else if (c->kind == CARD_OTHER || c->kind == CARD_UNTYPED || c->kind == CARD_14443B ||
               (c->kind == CARD_FELICA && c->fel.ic != FEL_IC_LITE_S)) {
        s = T("This card cannot be copied.\nREAD another one, or BACK.");
    } else if ((n = missing(c, &unit)) != 0) {
        ok_snprintf(to, size, T("3 of 4: %lu %s%s missing.\nREAD again, or WRITE a blank."), (unsigned long)n, unit,
                 n == 1 ? "" : "s");
        return;
    } else if (reading_partial()) {
        s = T("3 of 4: not all read.\nREAD again, or WRITE a blank.");
    } else if (c->kind == CARD_T5577 || c->kind == CARD_FELICA) { /* cannot be edited */
        s = T("3 of 4: the card is read.\nBlank on, then press WRITE.");
    } else {
        s = T("3 of 4: read. EDIT to change,\nor blank on and press WRITE.");
    }
    ok_snprintf(to, size, "%s", s);
}

/* the line of the card and detect pages */
static void card_line(char *to, size_t size)
{
    uint32_t at = stage();
    const char *s;

    if (at == 3) {
        after_read(to, size);
        return;
    }
    if (reading_active()) {
        s = at == 1 ? T("1 of 4: looking.\nLeave the original on.") : T("2 of 4: reading.\nLeave the original on.");
    } else if (found == 1) {
        ok_snprintf(to, size, T("2 of 4: %s\nfound: press READ."), kind);
        return;
    } else if (found) {
        ok_snprintf(to, size, !strcmp(ui_page(), "detect") ? T("2 of 4: %lu found. Mark one\nand press READ.")
                                                        : T("2 of 4: %lu found: press READ,\nor DETECT to pick one."),
                 (unsigned long)found);
        return;
    } else if (memcard()->kind != CARD_NONE) {
        s = T("1 of 4: press DETECT, or WRITE\nto copy the card in memory.");
    } else {
        s = T("1 of 4: lay the original on\nand press DETECT.");
    }
    ok_snprintf(to, size, "%s", s);
}

void ui_clone_card(view_t *v)
{
    if (on)
        card_line(v->guide, sizeof v->guide);
}

const char *ui_clone_found(void)
{
    static char s[72];

    if (!on || stage() == 3)
        return NULL;
    card_line(s, sizeof s);
    return s;
}

void ui_clone_write(view_t *v)
{
    const char *s = T("4 of 4: lay the blank on\nand press WRITE.");

    if (!on)
        return;
    switch (write_state()) {
    case WRITE_LOOKING:
        s = T("4 of 4: looking at the blank.\nLeave it there.");
        break;
    case WRITE_READY:
        s = write_allowed() ? T("4 of 4: check what is below,\nthen press OK to write.")
                            : T("4 of 4: not onto this one.\nChange it and press WRITE.");
        break;
    case WRITE_WRITING:
        s = T("4 of 4: writing.\nLeave the blank on.");
        break;
    case WRITE_ASKING:
        s = T("4 of 4: answer the question:\nOK or BACK.");
        break;
    case WRITE_DONE:
        if (write_result() == WRITE_UNFINISHED)
            s = T("4 of 4: not finished.\nWRITE again, or BACK.");
        else if (write_result() != WRITE_NONE)
            s = T("Another copy: next blank on,\npress WRITE. BACK ends.");
        break;
    default:
        break;
    }
    ok_snprintf(v->guide, sizeof v->guide, "%s", s);
}

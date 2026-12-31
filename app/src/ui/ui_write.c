/* SPDX-License-Identifier: MIT */
/* The page of WRITE (docs/WRITE.md). One key press, one step. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "memcard.h"
#include "plat.h"
#include "text.h"
#include "ui_int.h"
#include "write.h"

static const char *note; /* why a step was refused */
static bool by_key;      /* of the card page: BACK goes there again */
static bool seal_ask;    /* "Seal this blank?" is shown */
static bool uid_asked;   /* "change UID?" has been seen */

static uint32_t part, parts = 1;

/* the question of a running write appears by itself */
void ui_write_asks(write_state_t state)
{
    if (state == WRITE_ASKING && !uid_asked)
        ui_ask_now();
    uid_asked = state == WRITE_ASKING;
}

void ui_write(void)
{
    note = app_write_look();
    part = 0;
    seal_ask = false;
    if (!note) {
        by_key = true;
        ui_go("write");
    }
}

const char *ui_write_note(void)
{
    return note;
}

static void add(char *to, size_t size, const char *s)
{
    size_t n = strlen(to);

    ok_snprintf(to + n, size - n, "%s%s", n ? "\n" : "", s);
}

/* a long plan is shown in parts, DOWN for the next; what forbids is on each of them */
#define ROWS    9u  /* between the title and the hint */
#define ROW_LEN 30u /* about, of this font */

typedef struct {
    view_t *v;
    uint32_t room, used, at; /* rows of a part, of this one; which part is being filled */
    uint32_t part;           /* the one shown */
} parts_t;

static uint32_t rows_of(const char *s)
{
    return 1u + (uint32_t)text_len(s) / ROW_LEN;
}

static void reds(void *ctx, const char *s, bool red)
{
    parts_t *p = ctx;

    if (red) {
        add(p->v->red, sizeof p->v->red, s);
        p->room = p->room > rows_of(s) + 3u ? p->room - rows_of(s) : 3u;
    }
}

static void texts(void *ctx, const char *s, bool red)
{
    parts_t *p = ctx;

    if (red)
        return;
    if (p->used && p->used + rows_of(s) > p->room) {
        p->at++;
        p->used = 0;
    }
    p->used += rows_of(s);
    if (p->at == p->part)
        add(p->v->text, sizeof p->v->text, s);
}

uint32_t ui_parts(view_t *v, ui_lines_t lines, const char *note_, uint32_t at)
{
    parts_t p = {.v = v, .room = note_ ? ROWS - rows_of(note_) : ROWS, .part = at};

    lines(reds, &p);
    lines(texts, &p);
    return p.at + 1;
}

void ui_write_fill(view_t *v)
{
    write_state_t state = write_state();
    const char *hint = T("BACK");

    ui_write_asks(state);
    ok_snprintf(v->title, sizeof v->title, T("Write"));
    parts = 1;
    seal_ask &= write_seal_offered();
    if (seal_ask) {
        write_seal_question(v->text, sizeof v->text);
        hint = T("OK seal    BACK keep open");
    } else if (state == WRITE_ASKING) {
        write_question(v->text, sizeof v->text);
        hint = T("OK change UID\nBACK keep it");
    } else if (state == WRITE_IDLE) {
        add(v->text, sizeof v->text, note ? note : T("Press WRITE."));
    } else {
        parts = ui_parts(v, write_page_lines, note, part);
        if (note && state == WRITE_READY)
            add(v->text, sizeof v->text, note);
    }
    if (state == WRITE_LOOKING) {
        v->percent = (int)write_percent();
    } else if (state == WRITE_WRITING) {
        v->percent = (int)write_percent();
        hint = T("BACK stop");
    } else if (state == WRITE_READY) {
        if (write_allowed())
            hint = T("OK write    BACK");
    } else if (state == WRITE_DONE && !seal_ask) {
        hint = write_seal_offered() ? T("OK seal\nWRITE again    BACK") : T("WRITE again    BACK");
    }
    if (parts > 1)
        ok_snprintf(v->hint, sizeof v->hint, T("DOWN more    %s"), hint);
    else
        ok_snprintf(v->hint, sizeof v->hint, "%s", hint);
    ui_clone_write(v);
}

void ui_write_key(ok_key_t k)
{
    write_state_t state = write_state();

    seal_ask &= write_seal_offered();
    if (seal_ask) {
        if (k == K_OK && ui_may_confirm(SEAL_WAIT_MS)) {
            seal_ask = false;
            part = 0;
            note = app_write_seal();
        } else if (k != K_OK) {
            seal_ask = false; /* and nothing else */
        }
        return;
    }
    if (k == K_DOWN || k == K_UP) {
        part = (part + (k == K_DOWN ? 1u : parts - 1u)) % parts;
    } else if (state == WRITE_ASKING) {
        part = 0;
        char uid[2 * ISO_UID_MAX + 1];
        if (k == K_OK && ui_may_confirm(ASK_WAIT_MS)) {
            const card_t *c = memcard(); /* page 0 of an NTAG has a check byte in the UID */
            card_hex(uid, c->kind == CARD_CLASSIC ? c->data : c->id.uid, c->id.uid_len == 7 ? 7 : 4, 0);
            note = write_answer(plat_millis(), uid);
        } else if (k == K_BACK) {
            note = write_answer(plat_millis(), NULL);
        }
    } else if (state == WRITE_READY && (k == K_LEFT || k == K_RIGHT)) {
        if (write_as(k == K_RIGHT)) {
            note = NULL;
            part = 0;
        }
    } else if (state == WRITE_WRITING) {
        if (k == K_BACK)
            write_stop();
    } else if (k == K_BACK) {
        write_abort();
        if (by_key || ui_clone_on())
            ui_go("card");
        else
            ui_back();
        by_key = false;
    } else if (k == K_OK && write_seal_offered()) {
        seal_ask = true;
        ui_ask_now();
    } else if (k == K_OK && state == WRITE_READY && write_allowed() &&
               (!write_confirming() || ui_may_confirm(ASK_WAIT_MS))) {
        note = write_go(plat_millis(), NULL);
        if (note && write_confirming()) {
            note = T("Press OK again to write.");
            ui_ask_now();
        }
    } else if (k == K_WRITE && state != WRITE_LOOKING) {
        note = app_write_look();
        part = 0;
    }
}

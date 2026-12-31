/* SPDX-License-Identifier: MIT */
/* "Copy to phone/wristband": a page for each step (docs/PHONE.md). */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "memcard.h"
#include "plat.h"
#include "text.h"
#include "ui_int.h"
#include "write.h"

static const char *note; /* why a step was refused */
static uint32_t part, parts = 1;

static void go(const char *page)
{
    note = NULL;
    part = 0;
    ui_go(page);
}

void ui_phone_start(void)
{
    go("phone");
}

/* ---- what it is, and whether this card can ---- */

void ui_phone_fill(view_t *v)
{
    const char *why = phone_check();

    ok_snprintf(v->title, sizeof v->title, T("Phone/wristband"));
    if (why) {
        ok_snprintf(v->red, sizeof v->red, "%s", why);
        ok_snprintf(v->hint, sizeof v->hint, T("BACK"));
        return;
    }
    ok_snprintf(v->text, sizeof v->text,
             T("Copies the card in memory in three steps. You need a spare card with a changeable UID.\n\n"
             "Not tried with any phone. Some phones cannot do this."));
    ok_snprintf(v->hint, sizeof v->hint, T("OK start    BACK\nRIGHT: to step 3"));
}

void ui_phone_key(ok_key_t k)
{
    if (k == K_BACK)
        go("card");
    else if (phone_check())
        return;
    else if (k == K_OK)
        go("phone_card");
    else if (k == K_RIGHT)
        go("phone_write"); /* the phone has the card already */
}

/* ---- step 2: the person and the phone ---- */

void ui_phone_add_fill(view_t *v)
{
    ok_snprintf(v->title, sizeof v->title, T("2 of 3: the phone"));
    ok_snprintf(v->text, sizeof v->text,
             T("In the phone's wallet, add a card and let it read the new card.\n"
             "Then make it the standard card.\n\nHow, and whether it can, depends on the phone."));
    ok_snprintf(v->hint, sizeof v->hint, T("OK done    BACK"));
}

void ui_phone_add_key(ok_key_t k)
{
    if (k == K_BACK)
        go("phone_card");
    else if (k == K_OK)
        go("phone_write");
}

/* ---- steps 1 and 3 ---- */

static uint32_t which(void)
{
    return strcmp(ui_page(), "phone_card") ? PHONE_IMAGE : PHONE_CARD;
}

/* the job of this page, or nothing yet */
static write_state_t state_here(void)
{
    return write_phone() == which() ? write_state() : WRITE_IDLE;
}

void ui_phone_write_fill(view_t *v)
{
    write_state_t state = state_here();
    bool card = which() == PHONE_CARD;
    const char *hint = T("BACK");

    ui_write_asks(state);
    ok_snprintf(v->title, sizeof v->title, card ? T("1 of 3: new card") : T("3 of 3: the phone"));
    parts = 1;
    if (state == WRITE_ASKING) {
        write_question(v->text, sizeof v->text);
        hint = T("OK change UID\nBACK keep it");
    } else if (state == WRITE_IDLE) {
        ok_snprintf(v->text, sizeof v->text, "%s%s%s", note ? note : "", note ? "\n" : "",
                 card ? T("Lay a spare changeable card on, not the original. It is wiped. Not one whose UID goes only once.")
                      : T("Phone: screen on, the new card chosen. Hold it to the unit, not the original card."));
        hint = T("OK look    BACK");
    } else if (state == WRITE_READY && write_confirming()) {
        ok_snprintf(v->text, sizeof v->text, T("%s%s\n\nOK again writes."),
                 card ? T("It has this UID already.")
                 : write_phone_has_keys() ? T("It has this card's keys.\n\n") : "",
                 card ? "" : T("If this is the original card, it gets the data from memory back."));
    } else {
        parts = ui_parts(v, write_lines, note, part);
        if (note && state == WRITE_READY) {
            size_t n = strlen(v->text);
            ok_snprintf(v->text + n, sizeof v->text - n, "\n%s", note);
        }
    }
    if (state == WRITE_LOOKING) {
        v->percent = (int)write_percent();
    } else if (state == WRITE_WRITING) {
        v->percent = (int)write_percent();
        hint = T("BACK stop");
    } else if (state == WRITE_READY) {
        hint = write_allowed() ? T("OK write    BACK") : T("WRITE look again    BACK");
    } else if (state == WRITE_DONE) {
        hint = write_result() != WRITE_COMPLETE ? T("OK look again    BACK") : card ? T("OK next    BACK") : T("OK done    BACK");
    }
    if (parts > 1)
        ok_snprintf(v->hint, sizeof v->hint, T("DOWN more    %s"), hint);
    else
        ok_snprintf(v->hint, sizeof v->hint, "%s", hint);
}

static void look(void)
{
    part = 0;
    note = app_write_look_phone(which());
}

void ui_phone_write_key(ok_key_t k)
{
    write_state_t state = state_here();
    bool card = which() == PHONE_CARD;

    if (k == K_DOWN || k == K_UP) {
        part = (part + (k == K_DOWN ? 1u : parts - 1u)) % parts;
    } else if (state == WRITE_ASKING) {
        part = 0;
        if (k == K_OK && ui_may_confirm(ASK_WAIT_MS)) {
            char uid[2 * ISO_UID_MAX + 1];
            card_hex(uid, memcard()->data, 4, 0);
            note = write_answer(plat_millis(), uid);
        } else if (k == K_BACK) {
            note = write_answer(plat_millis(), NULL);
        }
    } else if (state == WRITE_WRITING) {
        if (k == K_BACK)
            write_stop();
    } else if (k == K_BACK) {
        write_abort();
        go(card ? "phone" : "phone_add");
    } else if (state == WRITE_LOOKING) {
        return;
    } else if (state == WRITE_DONE && write_result() == WRITE_COMPLETE && k == K_OK) {
        write_abort();
        go(card ? "phone_add" : "card");
    } else if (k == K_WRITE || (k == K_OK && (state == WRITE_IDLE || state == WRITE_DONE))) {
        look();
    } else if (k == K_OK && state == WRITE_READY && write_allowed() &&
               (!write_confirming() || ui_may_confirm(ASK_WAIT_MS))) {
        part = 0;
        note = write_go(plat_millis(), NULL);
        if (write_confirming()) {
            note = NULL; /* the page asks */
            ui_ask_now();
        }
    }
}

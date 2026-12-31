/* SPDX-License-Identifier: MIT */
/* The page of ERASE (docs/ERASE.md). One key press, one step. */
#include <stdio.h>

#include "app.h"
#include "erase.h"
#include "plat.h"
#include "text.h"
#include "ui_int.h"

static const char *note; /* why a step was refused */
static bool sure;        /* the last question is open */
static bool sure_lf;     /* the chip it named */
static uint32_t part, parts = 1;

static void look(void)
{
    note = app_erase_look();
    sure = false;
    part = 0;
}

void ui_erase_fill(view_t *v)
{
    write_state_t state = erase_state();
    const char *hint = T("BACK");

    ok_snprintf(v->title, sizeof v->title, T("Erase card"));
    parts = 1;
    if (state != WRITE_READY || erase_shows_lf() != sure_lf) /* "erase show" closes it */
        sure = false;
    if (sure) {
        const char *what = !erase_two() ? T("Everything on this card is\ndeleted.")
                           : erase_shows_lf() ? T("Everything on the 125 kHz\nchip is deleted.")
                                              : T("Everything on the 13.56 MHz\nchip is deleted.");
        ok_snprintf(v->text, sizeof v->text, T("%s\nIt cannot be undone."), what);
        hint = T("OK erase    BACK");
    } else if (state == WRITE_IDLE) {
        ok_snprintf(v->text, sizeof v->text, "%s%s%s", note ? note : "", note ? "\n" : "",
                 T("Lay the card on and press OK."));
        hint = T("OK look    BACK");
    } else {
        parts = ui_parts(v, erase_lines, note, part);
        if (note && state == WRITE_READY) {
            size_t n = 0;
            while (v->text[n])
                n++;
            ok_snprintf(v->text + n, sizeof v->text - n, "\n%s", note);
        }
    }
    if (state == WRITE_LOOKING) {
        v->percent = (int)erase_percent();
    } else if (state == WRITE_WRITING) {
        v->percent = (int)erase_percent();
        hint = T("BACK stop");
    } else if (state == WRITE_READY && !sure) {
        if (erase_allowed())
            hint = T("OK erase    BACK");
    } else if (state == WRITE_DONE) {
        hint = T("OK look again    BACK");
    }
    if (parts > 1)
        ok_snprintf(v->hint, sizeof v->hint, T("DOWN more    %s"), hint);
    else
        ok_snprintf(v->hint, sizeof v->hint, "%s", hint);
}

void ui_erase_key(ok_key_t k)
{
    write_state_t state = erase_state();

    if (state == WRITE_WRITING) {
        if (k == K_BACK)
            write_stop();
    } else if (k == K_BACK) {
        if (state != WRITE_IDLE)
            write_abort();
        note = NULL;
        sure = false;
        ui_back();
    } else if ((k == K_LEFT || k == K_RIGHT) && !sure) {
        if (erase_show(!erase_shows_lf())) {
            note = NULL;
            part = 0;
        }
    } else if (k == K_DOWN || k == K_UP) {
        part = (part + (k == K_DOWN ? 1u : parts - 1u)) % parts;
    } else if (k != K_OK) {
        return;
    } else if (state == WRITE_IDLE || state == WRITE_DONE) {
        look();
    } else if (state == WRITE_READY && erase_allowed()) {
        if (!sure) {
            sure = true;
            ui_ask_now();
            sure_lf = erase_shows_lf();
            note = NULL;
        } else if (ui_may_confirm(ASK_WAIT_MS)) {
            sure = false;
            part = 0;
            note = erase_go(plat_millis(), NULL);
        }
    }
}

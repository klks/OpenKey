/* SPDX-License-Identifier: MIT */
/* The page "capture" (docs/KEYS.md): act as a card and record a reader's Mifare Classic logins, to
 * find the reader's key on a PC. The ISO 14443-A card side (SIMULATE) answers the reader; it needs
 * reader 1 to have card mode. The store, count and save are in capture.c / capture_save.c. */
#include <stdio.h>
#include <string.h>

#include "capture.h"
#include "capture_save.h"
#include "cardmode.h"
#include "sim.h"
#include "text.h"
#include "ui_int.h"

static const char *note; /* why a start did nothing */

static void try_start(void)
{
    note = sim_capture_start(); /* picks the UID, begins the store and the card side; NULL: started */
}

void ui_capture_fill(view_t *v)
{
    const uint8_t *u = capture_uid();

    ok_snprintf(v->title, sizeof v->title, "%s", T("Capture keys"));
    if (capture_active()) {
        ok_snprintf(v->text, sizeof v->text,
                    T("Hold the unit to the reader.\n\nShowing UID %02X%02X%02X%02X\n\nLogins %lu of %u"),
                    u[0], u[1], u[2], u[3], (unsigned long)capture_count(), (unsigned)CAPTURE_MAX);
        ok_snprintf(v->hint, sizeof v->hint, T("OK stop    BACK"));
        return;
    }
    ok_snprintf(v->text, sizeof v->text, "%s",
                sim_state() == SIM_ENDED ? T("Ended after 5 minutes.")
                                         : T("Act as a card and record a reader's logins, to find the reader's Mifare Classic "
                                             "key on a PC."));
    if (capture_count())
        ok_snprintf(v->text + strlen(v->text), sizeof v->text - strlen(v->text),
                    T("\n\n%lu logins.%s%s"), (unsigned long)capture_count(),
                    capture_save_text() ? "\n" : "", capture_save_text() ? capture_save_text() : "");
    const char *why = sim_state() == SIM_NO_CHIP        ? T("The reader does not answer.")
                      : sim_state() == SIM_NO_CARD_MODE ? T("Needs a reader chip with card mode.")
                                                        : note;
    if (why)
        ok_snprintf(v->red, sizeof v->red, "%s", why);
    ok_snprintf(v->hint, sizeof v->hint, "%s", capture_save_busy() ? T("BACK") : T("OK start    BACK"));
}

void ui_capture_key(ok_key_t k)
{
    note = NULL;
    if (k == K_OK) {
        if (capture_active())
            sim_stop(); /* saves the logins too */
        else if (!capture_save_busy())
            try_start();
    } else if (k == K_BACK) {
        if (capture_active())
            sim_stop();
        else
            ui_back();
    }
}

void ui_capture_init(void)
{
    note = NULL;
}

void ui_capture_opened(const char *from, const char *id)
{
    if (!strcmp(id, "capture")) {
        note = NULL;
        cm_want(); /* find out whether reader 1 has card mode, like the simulate page */
    }
    if (!strcmp(from, "capture"))
        sim_stop(); /* it only records on its page */
}

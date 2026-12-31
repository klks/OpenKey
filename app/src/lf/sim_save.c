/* SPDX-License-Identifier: MIT */
#include "sim_save.h"

#include <stddef.h>
#include <string.h>

#include "app.h"
#include "cards.h"
#include "memcard.h"
#include "plat.h"
#include "sim.h"
#include "text.h"

#define TURN_MS 500u /* the user's operation goes first */

static struct {
    bool dirty;    /* something is not in a file yet */
    bool last;     /* the run is over */
    bool running;  /* cards_copy() */
    bool made;     /* a copy, in this run */
    uint8_t tries; /* since the end */
    uint32_t card, edits, due, again, ended;
    uint32_t of; /* the card being copied */
    const char *why;
} v;

#define LOOK_AGAIN_MS 2000u

enum { LOOK_NO, LOOK_WANTED, LOOK_RUNNING, LOOK_DONE };

static struct {
    uint8_t state;
    uint32_t card, at;
    char name[CARDS_NAME_MAX + 1];
} look;

void sim_save_init(void)
{
    memset(&v, 0, sizeof v);
    memset(&look, 0, sizeof look);
}

static bool later(uint32_t a, uint32_t b)
{
    return (int32_t)(a - b) > 0;
}

static bool same_card(void)
{
    return v.card == memcard_generation() && v.edits == memcard_edits();
}

void sim_save_begin(void)
{
    if (cards_op() == CARDS_LOOK)
        cards_cancel();
    v.made = v.last = false;
    v.tries = 0;
    v.why = NULL;
}

void sim_save_written(void)
{
    if (v.card != memcard_generation())
        v.made = false;
    v.dirty = true;
    v.card = memcard_generation();
    v.edits = memcard_edits();
    v.due = plat_millis() + SIM_SAVE_QUIET_MS;
    if (v.why && later(v.again, v.due))
        v.due = v.again;
}

static void try_now(uint32_t now)
{
    if (!app_layout()) {
        v.why = T("no drive");
        v.again = v.due = now + SIM_SAVE_AGAIN_MS;
        v.last = false;
    } else if (!cards_copy()) { /* else busy: the next round */
        v.running = true;
        v.of = memcard_generation();
    }
}

void sim_save_end(void)
{
    if (!v.dirty || !same_card())
        return;
    v.last = true;
    v.tries = 0;
    v.ended = plat_millis();
    if (!v.running)
        try_now(v.ended);
}

/* the copy has ended */
static void ended(uint32_t now, bool sending)
{
    v.running = false;
    if (v.of != v.card)
        return; /* a reader writes to another one by now */
    v.why = cards_copy_error();
    if (!v.why && !cards_copied()) {
        v.due = now + TURN_MS;
        return;
    }
    if (v.why) {
        v.again = v.due = now + SIM_SAVE_AGAIN_MS;
        v.last = false;
        if (!sending && ++v.tries >= SIM_SAVE_AFTER)
            v.dirty = false;
        return;
    }
    v.made = true;
    if (v.card != memcard_generation() || !memcard_changed())
        v.dirty = v.last = false; /* else written to meanwhile */
}

static void look_step(uint32_t now, bool sending)
{
    if (look.state == LOOK_RUNNING && !(cards_busy() && cards_op() == CARDS_LOOK)) {
        const char *name = cards_result();
        int found = cards_looked();
        look.state = found < 0 ? LOOK_WANTED : LOOK_DONE;
        look.at = now + LOOK_AGAIN_MS;
        look.name[0] = 0;
        if (found > 0)
            ok_snprintf(look.name, sizeof look.name, "%.*s", (int)(strrchr(name, '.') - name), name);
    }
    if (look.state == LOOK_WANTED && !sending && !later(look.at, now) && !cards_busy() && !cards_scanning() && !v.dirty &&
        sim_written() && !cards_file_is_copy() && !cards_look()) {
        look.state = LOOK_RUNNING;
        look.card = memcard_generation();
    }
}

void sim_save_step(uint32_t now, bool sending)
{
    look_step(now, sending);
    if (v.running && !cards_copying())
        ended(now, sending);
    if (!v.dirty || v.running)
        return;
    if (!same_card()) { /* edited since, or another one: not ours to save */
        v.dirty = v.last = false;
        return;
    }
    if (!memcard_changed()) { /* saved by the user */
        v.dirty = v.last = false;
        v.made = true;
        return;
    }
    if (v.last && now - v.ended >= SIM_SAVE_LAST_MS)
        v.last = false;
    if (v.last || !later(v.due, now))
        try_now(now);
}

bool sim_save_last(void)
{
    return v.last;
}

const char *sim_saved(void)
{
    return v.made && v.card == memcard_generation() ? cards_file() : NULL;
}

const char *sim_not_saved(void)
{
    return v.card == memcard_generation() && memcard_changed() ? v.why : NULL;
}

void sim_save_look(bool on)
{
    look.state = on ? LOOK_WANTED : LOOK_NO;
    look.at = plat_millis();
    look.name[0] = 0;
}

const char *sim_save_newer(void)
{
    if (look.state == LOOK_DONE && look.card != memcard_generation())
        sim_save_look(true);
    return look.state == LOOK_DONE && look.name[0] && !cards_file_is_copy() ? look.name : NULL;
}

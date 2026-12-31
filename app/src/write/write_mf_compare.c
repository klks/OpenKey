/* SPDX-License-Identifier: MIT */
/* The comparison: everything again, from the blank. */
#include "write_mf.h"

#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "plat.h"
#include "text.h"
#include "write_int.h"

/* ---- the comparison: everything again, from the blank ---- */

/* The check before block 0 (precheck) goes over the same blocks: sector 0 last, without block 0 and
 * without its trailer, which are not written yet. */
static void compare_from(uint32_t s)
{
    while (s < wm.sectors && !target(s))
        s++;
    if (wm.precheck && s >= wm.sectors)
        s = 0;
    wm.s = (uint8_t)s;
    wm.b = (uint16_t)(s < wm.sectors ? first_of(s) : 0);
    wm.fails = 0;
    wm.step = s < wm.sectors ? C_DATA : C_PLAIN;
}

/* everything compared once more: the blank may have been exchanged meanwhile */
void wm_precheck_begin(void)
{
    if (++wm.checks > FAILS) {
        write_end(WRITE_UNFINISHED, T("Not finished: the blank keeps going away."));
        return;
    }
    wm.precheck = true;
    wm.stale = false;
    wm.total = wm.good = 0;
    compare_from(1);
}

/* all equal: now the question's answer may be carried out */
static void precheck_done(void)
{
    wm.precheck = false;
    if (wm.good != wm.total) {
        write_end(WRITE_UNFINISHED, T("Not finished: the data differs. UID kept."));
        return;
    }
    wm.s = 0;
    wm.fails = 0;
    wm.selected = false;
    wm.step = W_BLOCK0;
}

void wm_begin_compare(void)
{
    if (!wm.gen1a)
        iso_lock_close(); /* nothing is written from here on */
    wm.total = wm.good = 0;
    wm.b0_same = false;
    wm.compared = true;
    wm.anew = ANEW_NOT;
    compare_from(0);
    if (blank_table[wm.kind].recheck) { /* field off first: what was only held is gone */
        write_fields_off();
        wm.selected = wm.woken = false;
        wm_reset_login();
        wm.resume = wm.step;
        wm.t = plat_millis();
        wm.step = C_OFF;
    }
}

/* a blank may take SAK and ATQA from block 0 only at power-up: off, on, and select once more */
static bool select_anew(void)
{
    if (wm.anew || wr.phone || (!mem()->id.sak && !mem()->id.atqa[0]))
        return false;
    iso_lock_close();
    write_fields_off();
    wm.selected = wm.woken = false;
    wm_reset_login();
    iso_find_begin(&wm.find, wm.reader, true);
    wm.resume = C_ANEW;
    wm.t = plat_millis();
    wm.step = C_OFF;
    return true;
}

static void finish(void)
{
    bool uid = wm_same_uid();

    if (wm.sealing) {
        wm_seal_compared(plat_millis());
        return;
    }
    if (wr.erase) {
        bool all = wm.good == wm.total && !wm.stopped && !wm.refused_sector;
        if (!all && wm.stopped)
            write_end_stopped();
        else
            write_end(all ? WRITE_COMPLETE : WRITE_UNFINISHED, NULL);
        return;
    }
    if (select_anew())
        return;

    if (!uid && wm.block0 && wm.stays == STAY_NOT && wm.good == wm.total)
        wm.stays = STAY_REFUSED; /* block 0 reads right, the UID does not follow */
    if (uid && wm.a8_done && !bit(wm.equal, 0))
        wm.stays = STAY_NOT; /* A8 took, only its answer was lost */
    bool complete = wm.good == wm.total && uid && !wm.stopped && !wm.refused_sector;
    if (complete && wm_lock_due())
        wm_lock_begin(); /* last, after the data was read back */
    else if (complete)
        write_end(WRITE_COMPLETE, NULL);
    else if (wm.stopped)
        write_end_stopped();
    else if (wr.uid_only) /* there is no data to have copied */
        write_end(WRITE_UNFINISHED, T("Not finished: the UID was not copied."));
    else if (!uid && !wm.refused_sector && (uint32_t)(wm.total - wm.good) <= (planned(0) && !wm.b0_same ? 1u : 0u))
        write_end(WRITE_DATA_ONLY, NULL);
    else
        write_end(WRITE_UNFINISHED, NULL);
}

/* one planned block read back; a trailer by its keys */
void wm_compare_step(uint32_t now)
{
    uint32_t s = wm.s, block = wm.b;
    bool trailer, failed = false;
    uint8_t d[16];

    if (wm.step == C_OFF) {
        if (now - wm.t >= FM_OFF_MS) {
            wm.t = now;
            wm.step = G_OFF; /* wm_go_step() brings the field up and goes on at resume */
        }
        return;
    }
    if (wm.step == C_ANEW) {
        iso_found_t r = iso_find_step(&wm.find);
        if (r == ISO_MORE)
            return;
        wm.anew = ANEW_FAILED;
        if (r == ISO_CARD && wm.find.id.uid_len == wm.id.uid_len &&
            !memcmp(wm.find.id.uid, wm.id.uid, wm.id.uid_len)) {
            wm.id = wm.find.id;
            wm.anew = ANEW_SEEN;
        }
        finish();
        return;
    }
    if (wm.step == C_PLAIN) { /* a Gen1a: once the ordinary way, with a new key */
        if (!wm.gen1a) {
            finish();
            return;
        }
        wm.gen1a = false; /* from here on as any card */
        wm.selected = false;
        wm.fails = 0;
        wm.step = C_PLAIN_LOGIN;
        return;
    }
    if (wm.step == C_PLAIN_LOGIN) {
        uint32_t k = 1;
        while (k < wm.sectors && !(target(k) && planned(trailer_of(k))))
            k++;
        if (k >= wm.sectors) {
            finish();
        } else if (wm_ready(now)) {
            if (wm_need_login(k, 0, SRC_MEM_A, &failed)) {
                finish();
            } else if (failed && ++wm.fails >= FAILS) { /* once may be the blank leaving */
                wm.good = 0;
                finish();
            }
        }
        return;
    }
    if (wm.precheck && wr.stop) {
        write_end_stopped();
        return;
    }
    if (block > trailer_of(s) || (wm.precheck && !s && block == trailer_of(s))) {
        if (wm.precheck && !s)
            precheck_done();
        else
            compare_from(s + 1u);
        return;
    }
    trailer = block == trailer_of(s);
    if (!planned(block) || (wm.precheck && !block)) {
        wm.b++;
        return;
    }
    if (!wm_ready(now))
        return;
    if (wm.precheck && wm.stale) {
        wm_precheck_begin();
        return;
    }

    uint32_t slot = 0, src = SRC_NONE;
    if (!wm.gen1a) {
        int w = trailer ? (wm_has_key(s, 0) ? 0 : 1) : wm_data_slot(s, block, false);
        if (w < 0 || wm.key[s][w] == SRC_NONE) { /* unreadable: what was seen before counts */
            wm.total++;
            wm.good += bit(wm.equal, block);
            wm.b++;
            return;
        }
        slot = (uint32_t)w;
        src = wm.key[s][w];
        if (!wm_need_login(s, slot, src, &failed)) {
            if (failed && ++wm.fails >= FAILS) {
                wm.total++;
                wm.b++;
                wm.fails = 0;
            }
            return;
        }
    }
    if (!iso_read(wm.reader, (uint8_t)block, d)) {
        wm.selected = false;
        if (++wm.fails >= FAILS) {
            wm.total++;
            wm.b++;
            wm.fails = 0;
        }
        return;
    }
    uint8_t keys[16];
    const uint8_t *want = data_of(block);
    if (trailer) {
        wm_wanted(s, keys);
        want = keys;
    }
    bool same;
    if (trailer && !wm.gen1a) {
        /* the keys do not come back: they counted when the login with them worked */
        same = !memcmp(d + 6, want + 6, 4) && bit(wm.equal, block);
    } else {
        same = !memcmp(d, want, 16);
    }
    if (block || same || wm.block0 || wm.gen1a || !wm_same_uid()) { /* else no part of the copy */
        wm.total++;
        wm.good += same;
    }
    if (!block)
        wm.b0_same = same;
    wm.fails = 0;
    wm.b++;
}

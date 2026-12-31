/* SPDX-License-Identifier: MIT */
/* What follows a complete copy: the M+ lock and, only when asked for, the seal. docs/WRITE.md */
#include "memcard.h"
#include "write_mf.h"

#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "mfc.h"
#include "plat.h"
#include "screen.h"
#include "settings.h"
#include "text.h"
#include "write_int.h"

/* every block of the card is written, and none is one that cannot be read back */
static bool all_there(void)
{
    for (uint32_t b = 0; b <= mfc_types[wm_type()].last_block; b++) {
        if (!target(sector_of(b)) || !planned(b) || ((wm.flag[sector_of(b)] & F_BLIND) && !wm_unlocks(sector_of(b))))
            return false;
    }
    return true;
}

/* ---- the M+ lock ---- */

static bool is_mplus(void)
{
    return wm.kind == BLANK_MPLUS || wm.kind == BLANK_MPLUS7;
}

bool wm_lock_set(void)
{
    return wm.mlock != MLOCK_NONE && is_mplus();
}

/* does the lock follow this copy? Asked before the start and after the comparison */
bool wm_lock_due(void)
{
    return wm_lock_set() && (wm_same_uid() || wm_block0_stays() == STAY_NOT) && (wr.uid_only || all_there());
}

/* are the data blocks of this sector to be read only? Not on an M+ for 7-byte UIDs */
bool wm_lock_data(uint32_t s)
{
    if (wr.uid_only || wm.kind != BLANK_MPLUS)
        return false;
    if (wm.mlock == MLOCK_ALL)
        return true;
    const uint8_t *t = data_of(trailer_of(s));
    for (uint32_t i = 0; i < 6; i++) {
        if (t[i] != 0xFF || t[10 + i] != 0xFF)
            return true;
    }
    return false;
}

/* the access bytes with the lock in them; false: not without losing a block */
static bool locked_access(uint32_t s, const uint8_t in[3], uint8_t out[3])
{
    uint8_t c[4];

    if (!mfc_access(in, c))
        return false;
    c[3] = (uint8_t)((c[3] & 4u) | 1u); /* C2 = 0, C3 = 1 */
    bool b_data = c[3] == 1;
    for (uint32_t g = 0; g < 3; g++) {
        bool by_b = c[g] == 3 || c[g] == 5;
        if (wm_lock_data(s) || (!s && !g))
            c[g] = c[g] == 7 ? 7 : by_b && !b_data ? 5 : 2; /* 010: read A or B, never written */
        else if (b_data && by_b)
            return false;
    }
    uint32_t c1 = 0, c2 = 0, c3 = 0;
    for (uint32_t g = 0; g < 4; g++) {
        c1 |= (uint32_t)(c[g] >> 2 & 1) << g;
        c2 |= (uint32_t)(c[g] >> 1 & 1) << g;
        c3 |= (uint32_t)(c[g] & 1) << g;
    }
    out[0] = (uint8_t)((~c2 & 15u) << 4 | (~c1 & 15u));
    out[1] = (uint8_t)(c1 << 4 | (~c3 & 15u));
    out[2] = (uint8_t)(c3 << 4 | c2);
    return true;
}

/* does the lock make key B readable in this sector, where it is secret now? */
bool wm_lock_shows_b(uint32_t s)
{
    uint8_t c[4], out[3];

    if (!wr.uid_only && !planned(trailer_of(s)))
        return false;
    const uint8_t *in = wr.uid_only ? wm.acc[s] : data_of(trailer_of(s)) + 6;
    return mfc_access(in, c) && c[3] == 3 && locked_access(s, in, out); /* 011 alone hides B and gets C1 = 0 */
}

/* would the lock lose a data block of the card in this sector? */
bool wm_lock_loses(uint32_t s)
{
    uint8_t out[3];

    return planned(trailer_of(s)) && !locked_access(s, data_of(trailer_of(s)) + 6, out);
}

#define LOCK_LIMIT_MS 30000u /* a sector takes under 0.2 s, away it may be 5 s */

static void lock_sector(uint32_t s)
{
    wm.t = plat_millis();
    wm.s = (uint8_t)s;
    wm.fails = wm.puts = 0;
    wm.step = K_READ;
}

/* sectors from 1 up, 0 last */
static void lock_next(void)
{
    uint32_t s = wm.s + 1u;

    while (wm.s && s < wm.sectors && !target(s))
        s++;
    if (wm.s && s < wm.sectors) {
        lock_sector(s);
    } else if (wm.s) {
        lock_sector(0);
    } else {
        for (uint32_t i = 0; i < sizeof wm.unlocked; i++) {
            if (wm.unlocked[i]) {
                write_end(WRITE_UNFINISHED, T("Copy complete, M+ lock not finished."));
                return;
            }
        }
        write_end(WRITE_COMPLETE, NULL);
    }
}

void wm_lock_begin(void)
{
    iso_plan_t p;
    uint32_t first = 1;

    memset(&p, 0, sizeof p);
    p.reader = wm.reader;
    p.uid_len = wm.id.uid_len;
    memcpy(p.uid, wm.id.uid, wm.id.uid_len);
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (target(s))
            set_bit(p.blocks, trailer_of(s), true);
    }
    iso_lock_open(&p);
    wm.locking = true;
    wm.selected = wm.lost = false;
    wm_reset_login();
    while (first < wm.sectors && !target(first))
        first++;
    lock_sector(first < wm.sectors ? first : 0);
}

static void sector_locked(uint32_t s, bool ok)
{
    if (!ok) {
        set_bit(wm.unlocked, s, true);
    } else {
        wm.lock0 |= !s;
        if (wm_lock_data(s))
            set_bit(wm.locked, s, true);
    }
    lock_next();
}

/* once more, the trailer read again first */
static void lock_failed(uint32_t s)
{
    wm.selected = false;
    wm.step = wm.step == K_CHECK ? K_CHECK : K_READ;
    if (++wm.fails > FAILS)
        sector_locked(s, false);
}

/* logged in with the key that may write it; now: the trailer as just read, its key B if that is data */
static void lock_write(uint32_t s, const uint8_t *now)
{
    uint8_t t[16];

    memcpy(t, wm_key_bytes(wm.key[s][0], s), 6);
    locked_access(s, wm.acc[s], t + 6);
    t[9] = wm.gpb[s];
    memcpy(t + 10, now ? now + 10 : wm_key_bytes(wm.key[s][1], s), 6);
    wm.puts++;
    iso_write(wm.reader, (uint8_t)trailer_of(s), t); /* whatever comes back, it is read */
    wm.selected = false;
    wm.step = K_CHECK;
}

/* K_READ, K_CHECK: the trailer is read with key A and judged; written at once if key A may do that,
 * else at K_WRITE with key B, from acc[] and gpb[] of that reading. Lost in between: read again */
static void lock_step(void)
{
    uint32_t s = wm.s, now = plat_millis();
    uint8_t d[16], access[3];
    bool failed;

    if (wm.step != K_CHECK && wr.stop) {
        write_end_for(WRITE_UNFINISHED, WHY_STOPPED_LOCK);
        return;
    }
    if (now - wm.t >= LOCK_LIMIT_MS || wm.key[s][0] == SRC_NONE) {
        sector_locked(s, false);
        return;
    }
    if (!wm_ready(now)) {
        if (wm.step == K_WRITE && wm.lost)
            lock_failed(s);
        return;
    }
    uint32_t slot = wm.step == K_WRITE;
    if (!wm_need_login(s, slot, wm.key[s][slot], &failed)) {
        if (failed)
            lock_failed(s);
        return;
    }
    if (slot) {
        lock_write(s, NULL);
        return;
    }
    if (!iso_read(wm.reader, (uint8_t)trailer_of(s), d)) {
        lock_failed(s);
        return;
    }
    if (!locked_access(s, d + 6, access)) {
        sector_locked(s, false);
        return;
    }
    if (!memcmp(d + 6, access, 3)) {
        sector_locked(s, true);
        return;
    }
    uint8_t c[4];
    mfc_access(d + 6, c);
    memcpy(wm.acc[s], d + 6, 3);
    wm.gpb[s] = d[9];
    wm.flag[s] = (uint8_t)((wm.flag[s] & ~F_B_DATA) | F_ACCESS | (c[3] <= 2 ? F_B_DATA : 0));
    int by = wm_trailer_slot(s, false, true, false);
    if (by < 0 || wm.puts >= 2)
        sector_locked(s, false);
    else if (by || wr.stop)
        wm.step = K_WRITE; /* a stop ends there */
    else
        lock_write(s, d);
}

/* ---- the seal ---- */

enum { P_FIND, P_SEAL, P_WAKE40, P_WAKE20, P_LAST };

/* only these two kinds, and only with exactly the settings the spec gives them */
static bool sealable(void)
{
    if (wm.wake != 1)
        return false;
    if (wm.kind == BLANK_PFUID)
        return true; /* its settings can only be read while sealing */
    return wm.kind == BLANK_UFUID && wm.cfg[0] == CFG_BYTES && iso_seal_expects(wm.config[0], false);
}

bool write_seal_offered(void)
{
    return wr.state == WRITE_DONE && wr.result == WRITE_COMPLETE && !wr.erase && !wr.magic && !wr.lf && !wr.nt &&
           !wr.nsc && !wr.phone && !wr.uid_only && !wm.sealing && sealable() && wm_same_uid() && bit(wm.equal, 0) && all_there();
}

const char *write_seal(uint32_t now, const char *uid)
{
    if (!write_seal_offered())
        return T("no blank to seal: write a complete copy first");
    if (uid) {
        const char *want = write_blank_uid();
        size_t i = 0;
        while (want[i] && uid[i] && (uid[i] | 0x20) == (want[i] | 0x20))
            i++;
        if (want[i] || uid[i])
            return T("not the UID of the blank");
    }
    if (write_readers_taken())
        return T("busy");
    if (wr.generation != memcard_generation() || wr.edits != memcard_edits())
        return T("the card in memory changed");
    if (!plat_usb_power() && screen_battery() != BATTERY_OK)
        return T("the battery is low");
    wr.state = WRITE_WRITING;
    wr.stop = wr.out = false;
    wr.why = NULL;
    wm.sealing = true;
    wm.seal = SEALED_NOT;
    wm.phase = P_FIND;
    wm.gen1a = wm.by80 = wm.selected = wm.woken = wm.lost = wm.stopped = wm.refused_sector = false;
    wm.fails = 0;
    wm.lost_at = now;
    wm_reset_login();
    wm_begin_compare(); /* everything once more: a twin may lie there */
    return NULL;
}

/* the field off, and on again for the next phase */
static void cycle(uint32_t now, uint8_t phase)
{
    iso_lock_close();
    write_fields_off();
    wm.selected = false;
    wm_reset_login();
    wm.phase = phase;
    wm.t = now;
    wm.step = S_OFF;
}

/* a comparison of the seal job is through */
void wm_seal_compared(uint32_t now)
{
    if (wm.seal == SEALED_NOT) {
        wm.lost_at = now;
        if (wm.good != wm.total)
            write_end(WRITE_UNFINISHED, T("Not sealed: the data differs."));
        else
            cycle(now, P_FIND);
    } else {
        cycle(now, P_WAKE40);
    }
}

static void seal_end(sealed_t how)
{
    wm.seal = (uint8_t)how;
    write_end(how == SEALED_DONE ? WRITE_COMPLETE : WRITE_UNFINISHED, NULL);
}

static void send_seal(void)
{
    if (wr.stop) {
        write_end(WRITE_UNFINISHED, T("Stopped. Not sealed."));
        return;
    }
    iso_lock_seal(wm.reader);
    switch (iso_seal(wm.reader, wm.kind == BLANK_PFUID)) {
    case ISO_SEAL_SENT:
        wm.seal = SEALED_UNCHECKED;
        iso_lock_close();
        write_fields_off();
        wm.selected = false;
        wm_reset_login();
        wm_begin_compare();
        break;
    case ISO_SEAL_SETTINGS:
        write_end(WRITE_UNFINISHED, T("Not sealed: unexpected settings."));
        break;
    case ISO_SEAL_REFUSED:
        write_end(WRITE_UNFINISHED, T("Not sealed: the blank refused."));
        break;
    default:
        write_end(WRITE_UNFINISHED, T("Not sealed: no answer to the wake-up."));
        break;
    }
}

static void find_step(uint32_t now)
{
    iso_found_t r = iso_find_step(&wm.find);

    if (r == ISO_MORE)
        return;
    bool same = r == ISO_CARD && wm.find.id.uid_len == wm.id.uid_len &&
                !memcmp(wm.find.id.uid, wm.id.uid, wm.id.uid_len);
    if (wm.step == S_SECOND) {
        if (r == ISO_NONE)
            cycle(now, P_SEAL);
        else
            write_end(WRITE_UNFINISHED, T("Not sealed: only the blank, please."));
    } else if (wm.phase == P_LAST) {
        if (same)
            seal_end(wm.good == wm.total ? SEALED_DONE : SEALED_DIFFERS);
        else if (now - wm.lost_at < WRITE_REMOVED_MS)
            cycle(now, P_LAST);
        else
            write_end(WRITE_UNFINISHED, T("The blank was taken away."));
    } else if (same) {
        iso_halt(wm.reader);
        iso_find_begin(&wm.find, wm.reader, false);
        wm.step = S_SECOND;
    } else if (r == ISO_NONE && now - wm.lost_at < WRITE_REMOVED_MS) {
        cycle(now, P_FIND);
    } else {
        write_end(WRITE_UNFINISHED, r == ISO_NONE ? T("Not sealed: the blank is gone.") : T("Not sealed: another card."));
    }
}

static void seal_step(uint32_t now)
{
    if (wm.step >= S_FIND) {
        find_step(now);
        return;
    }
    if (!wm_field_step(now, S_OFF))
        return;
    switch (wm.phase) {
    case P_SEAL:
        send_seal();
        break;
    case P_WAKE40:
    case P_WAKE20: {
        /* a sealed blank answers neither */
        iso_lock_look(wm.reader);
        uint32_t r = wm.phase == P_WAKE40 ? iso_gen1a_wake(wm.reader) : iso_wake20(wm.reader);
        if (r) {
            seal_end(SEALED_STILL);
        } else {
            wm.lost_at = now;
            cycle(now, wm.phase == P_WAKE40 ? P_WAKE20 : P_LAST);
        }
        break;
    }
    default:
        iso_find_begin(&wm.find, wm.reader, true);
        wm.step = S_FIND;
        break;
    }
}

void wm_after_step(uint32_t now)
{
    if (wm.step >= K_READ)
        lock_step();
    else
        seal_step(now);
}

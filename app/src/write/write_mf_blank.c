/* SPDX-License-Identifier: MIT */
/* The blank at hand: its keys and access bits, selecting it and logging in. */
#include "memcard.h"
#include "write_mf.h"

#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "keylist.h"
#include "mfc.h"
#include "text.h"
#include "write_int.h"

#define RETRY_MS 20u

/* ---- keys and access ---- */

const uint8_t *wm_key_bytes(uint32_t src, uint32_t s)
{
    static uint8_t user[6]; /* good until the next call */

    if (src >= SRC_USER) {
        if (!keylist_key(src - SRC_USER, user))
            memset(user, 0xFF, sizeof user);
        return user;
    }
    if (src >= SRC_OLD_A)
        return memcard()->data + trailer_of(s) * 16 + (src == SRC_OLD_B ? 10 : 0);
    if (src >= SRC_MEM_A)
        return data_of(trailer_of(s)) + (src == SRC_MEM_B ? 10 : 0);
    return mfc_keys[src].use == KEY_CALC ? wm.calc[src - MFC_SOURCE_LINE] : mfc_keys[src].key;
}

bool wm_src_known(uint32_t src, uint32_t s)
{
    if (src >= SRC_USER)
        return true;
    if (src < SRC_MEM_A)
        return mfc_keys[src].use != KEY_CALC || wm.id.uid_len == 4 || src == MFC_SOURCE_LINE;
    bool old = src >= SRC_OLD_A;
    /* ERASE: the image's keys are in the list, the memory card's are the old ones */
    if (old != (wr.erase || wr.phone == PHONE_CARD) || (old && (mem()->kind != CARD_CLASSIC || s >= mfc_types[mem()->type].sectors)))
        return false;
    uint32_t at = trailer_of(s) * 16 + (src == SRC_MEM_B || src == SRC_OLD_B ? 10 : 0);
    for (uint32_t i = 0; i < 6; i++) {
        if (!card_byte_known(mem(), at + i))
            return false;
    }
    return true;
}

/* C1 C2 C3 of a block's group, as the blank has it */
static uint32_t cond_of(uint32_t s, uint32_t block)
{
    uint8_t c[4];
    uint32_t at = block - first_of(s);

    if (!mfc_access(wm.acc[s], c))
        return 7;
    return c[block == trailer_of(s) ? 3 : mfc_blocks(s) == 4 ? at : at / 5];
}

bool wm_has_key(uint32_t s, uint32_t slot)
{
    return wm.key[s][slot] != SRC_NONE && !(slot && (wm.flag[s] & F_B_DATA));
}

/* the slot to read or write a data block with, -1 if there is none */
int wm_data_slot(uint32_t s, uint32_t block, bool write)
{
    uint32_t c = cond_of(s, block);
    bool a, b;

    if (write) {
        a = c == 0;
        b = c == 0 || c == 4 || c == 6 || c == 3;
    } else {
        a = c != 7 && c != 3 && c != 5;
        b = c != 7;
    }
    if (a && wm_has_key(s, 0))
        return 0;
    return b && wm_has_key(s, 1) ? 1 : -1;
}

/* the slot that may make this trailer out of the blank's; changes: key A, access bits, key B */
int wm_trailer_slot(uint32_t s, bool key_a, bool access, bool key_b)
{
    uint32_t c = cond_of(s, trailer_of(s));

    for (uint32_t w = 0; w < 2; w++) {
        bool keys = w ? c == 3 || c == 4 : c == 0 || c == 1;
        bool acc = w ? c == 3 || c == 5 : c == 1;
        if (wm_has_key(s, w) && (!(key_a || key_b) || keys) && (!access || acc))
            return (int)w;
    }
    return -1;
}

/* a key of the calculation is the only thing that opens it: bound to the blank's present UID */
bool wm_uid_bound(uint32_t s)
{
    for (uint32_t slot = 0; slot < 2; slot++) {
        uint32_t src = wm.key[s][slot];
        if (wm_has_key(s, slot) && !(src >= MFC_SOURCE_LINE && src < MFC_KEYS))
            return false;
    }
    return true;
}

/* the lock of ql88_huid.md 4.1 is on the blank: the keys of sector 0 can still change, its access
 * bits cannot */
bool wm_keep_access(uint32_t s)
{
    uint8_t c[4];

    return !s && !wm.gen1a && (wm.flag[0] & F_ACCESS) && mfc_access(wm.acc[0], c) && c[0] == 2 && !c[3];
}

static const uint8_t factory[4] = {0xFF, 0x07, 0x80, 0x69};

/* the slot that may open this sector's access bits, -1: none, or a key would be lost */
int wm_unlock_slot(uint32_t s)
{
    bool key_a = false, access, key_b = false;

    if (planned(trailer_of(s))) /* the copy's keys go in at once */
        wm_trailer_diff(s, data_of(trailer_of(s)), &key_a, &access, &key_b);
    else if (!wm_has_key(s, 0) || (!(wm.flag[s] & F_B_DATA) && !wm_has_key(s, 1)))
        return -1;
    return wm_trailer_slot(s, key_a, true, key_b);
}

/* the trailer that opens the sector: the copy's keys, else the blank's; now: as it reads */
void wm_open_trailer(uint32_t s, const uint8_t now[16], uint8_t t[16])
{
    if (planned(trailer_of(s))) {
        memcpy(t, data_of(trailer_of(s)), 16);
    } else {
        memcpy(t, wm_key_bytes(wm.key[s][0], s), 6);
        memcpy(t + 10, wm.flag[s] & F_B_DATA ? now + 10 : wm_key_bytes(wm.key[s][1], s), 6);
    }
    memcpy(t + 6, factory, 4);
}

/* M+ only: the one kind that is locked on purpose (docs/WRITE.md) */
bool wm_can_unlock(uint32_t s)
{
    return !wr.erase && !wr.phone && !wm.gen1a && (wm.kind == BLANK_MPLUS || wm.kind == BLANK_MPLUS7) && target(s) &&
           (wm.flag[s] & F_ACCESS) && !(wm.flag[s] & F_LOCKED) && wm_unlock_slot(s) >= 0;
}

/* is the trailer written first, so that data or block 0 can be? */
bool wm_unlocks(uint32_t s)
{
    return wm_can_unlock(s) && ((wm.flag[s] & F_SHUT) || (!s && wm_block0_wanted() && wm_data_slot(0, 0, true) < 0));
}

/* the trailer the sector is to get */
void wm_wanted(uint32_t s, uint8_t t[16])
{
    memcpy(t, data_of(trailer_of(s)), 16);
    if (wm_keep_access(s)) {
        memcpy(t + 6, wm.acc[s], 3);
        t[9] = wm.gpb[s];
    }
}

void wm_temp_trailer(uint32_t s, uint8_t t[16])
{
    wm_wanted(s, t);
    if (wm.temp && !wm_keep_access(s))
        memcpy(t + 6, factory, 4);
}

void wm_judge_kind(void)
{
    uint32_t w = wm.w40 ? 0 : 1; /* the wake-up that is used */
    blank_seen_t seen = {.wake = wm.wake, .uid = wm.id.uid, .uid_len = wm.id.uid_len,
                         .config = wm.wake && wm.cfg[w] == CFG_BYTES ? wm.config[w] : NULL,
                         .swapped = wm.wake && wm.cfg[w] == CFG_SWAPPED, .ask80 = wm.has80,
                         .sector17_public = wm.sector17, .mplus = wm.mplus};

    for (uint32_t slot = 0; slot < 2 && !wm.gen1a; slot++) {
        seen.key_ql88 |= wm.key[0][slot] == MFC_QL88_LINE;
        seen.key_huid |= wm.key[0][slot] == MFC_HUID_LINE;
    }
    wm.calc_line = seen.key_ql88 ? MFC_QL88_LINE : seen.key_huid ? MFC_HUID_LINE : 0;
    wm.kind = (uint8_t)blank_of(&seen);
}

/* how the kind is written, at the start of a WRITE or ERASE */
void wm_ways(void)
{
    wm.by80 = blank_table[wm.kind].access == ACCESS_80;
    wm.no80 = 0;
    wm.b0_80 = wm.b0_done80 = wm.a8_done = false;
}

/* ---- step 1 ---- */

void wm_reset_login(void)
{
    wm.logged_src = SRC_NONE;
}

/* the field comes up: true once it is */
bool wm_field_step(uint32_t now, step_t base)
{
    if (wm.step == base) {
        if (now - wm.t >= FM_RESET_MS) {
            fm_power(wm.reader, true);
            wm.t = now;
            wm.step = (step_t)(base + 1);
        }
    } else if (wm.step == (step_t)(base + 1)) {
        fm_boot_t b = fm_boot_step(wm.reader, now, wm.t, NULL);
        if (b == FM_UP) {
            fm_config(wm.reader);
            wm.t = now;
            wm.step = (step_t)(base + 2);
        } else if (b == FM_ABSENT) {
            fm_power(wm.reader, false);
            wm.missing |= (uint8_t)(1u << wm.reader);
            if (base == L_OFF)
                return true; /* step 1 goes on with the next reader */
            write_end_for(wr.state == WRITE_WRITING && (base == S_OFF || wm.resume >= W_SECTOR) ? WRITE_UNFINISHED : WRITE_NONE,
                          WHY_NO_READER);
            return false;
        }
    } else if (now - wm.t >= FM_FIELD_MS) {
        return true;
    }
    return false;
}

/* the check before block 0, or the send that follows it */
bool wm_before_block0(void)
{
    return !wm.gen1a && !uid_first() && !wm.block0_sent && (wm.precheck || wm.step == W_BLOCK0 || wm.step == W_BLOCK0_SEND);
}

/* the blank is selected, woken if it is a Gen1a; false while that takes its steps */
bool wm_ready(uint32_t now)
{
    if (wm.selected && (!wm.gen1a || wm.woken))
        return true;
    if (wm.lost && now - wm.retry_at < RETRY_MS)
        return false;
    if (!wm.selected) {
        iso_id_t id = wm.id;
        /* after block 0 it may answer with the new UID: each in turn, one a step */
        if (wm.block0_sent && !wm.uid_changed && (wm.other_uid = !wm.other_uid))
            memcpy(id.uid, data_of(0), id.uid_len);
        if (iso_reselect(wm.reader, &id)) {
            wm.uid_changed |= memcmp(id.uid, wm.id.uid, id.uid_len) != 0;
            wm.id = id;
            wm.selected = true;
            wm.woken = false;
            wm.lost = false;
            wm_reset_login();
            return false;
        }
    } else {
        if (wm.step < W_SECTOR)
            iso_halt(wm.reader);
        if (iso_gen1a_wake(wm.reader)) {
            wm.woken = true;
            return false;
        }
        wm.selected = false;
    }
    wm.key_refused = false; /* it may only have left: the same key again */
    if (wm_before_block0())
        wm.stale = true;
    if (!wm.lost) {
        wm.lost = true;
        wm.lost_at = now;
    }
    wm.retry_at = now;
    if (now - wm.lost_at < WRITE_REMOVED_MS)
        return false;
    if (wm.step < W_SECTOR)
        write_end_for(WRITE_NONE, WHY_TAKEN);
    else if (wm.sealing)
        write_end(WRITE_UNFINISHED, T("Not sealed: the blank was taken away."));
    else
        write_end_for(WRITE_UNFINISHED, WHY_NF_TAKEN);
    return false;
}

/* true: logged in to sector s with this key, so the next exchange may be made */
bool wm_need_login(uint32_t s, uint32_t slot, uint32_t src, bool *failed)
{
    *failed = false;
    if (wm.gen1a)
        return true;
    if (wm.logged_src == src && wm.logged == s && wm.logged_slot == slot)
        return true;
    if (wm.logged_src != SRC_NONE) { /* select again before another login */
        wm.selected = false;
        return false;
    }
    const uint8_t *uid4 = wm.id.uid + wm.id.uid_len - 4;
    if (src == SRC_80 ? iso_login80(wm.reader, (uint8_t)trailer_of(s), uid4)
                      : iso_login(wm.reader, slot, (uint8_t)trailer_of(s), wm_key_bytes(src, s), uid4)) {
        wm.logged = (uint8_t)s;
        wm.logged_slot = (uint8_t)slot;
        wm.logged_src = (uint16_t)src;
    } else {
        wm.selected = false; /* a refused login leaves the card silent */
        *failed = true;
    }
    return false;
}

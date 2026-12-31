/* SPDX-License-Identifier: MIT */
/* Step 2: the blank again, then writing it. */
#include "write_mf.h"

#include <string.h>

#include "iso14443a.h"
#include "mfc.h"
#include "text.h"
#include "write_int.h"

/* ---- step 2 ---- */

static void next_sector_to_write(void);
static void begin_block0(uint32_t now);

static void open_lock(void)
{
    iso_plan_t p;

    memset(&p, 0, sizeof p);
    p.reader = wm.reader;
    p.uid_len = wm.id.uid_len;
    memcpy(p.uid, wm.id.uid, wm.id.uid_len);
    p.gen1a = wm.gen1a;
    p.gen1b = wm.wake == 2;
    p.by20 = wm.wake == 3;
    p.hidden = wm.kind == BLANK_M17B;
    p.by80 = blank_table[wm.kind].access == ACCESS_80;
    for (uint32_t b = 1; b <= mfc_types[wm_type()].last_block; b++) {
        if (target(sector_of(b)) && planned(b))
            set_bit(p.blocks, b, true);
    }
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (wm_unlocks(s))
            set_bit(p.blocks, trailer_of(s), true);
    }
    iso_lock_open(&p);
}

/* step 2 selects the blank again: it has to be that one */
void wm_go_step(uint32_t now)
{
    if (wm.step != G_FIND) {
        if (!wm_field_step(now, G_OFF))
            return;
        if (wm.resume) { /* after the question */
            wm.step = wm.resume;
            wm.resume = 0;
        } else {
            iso_find_begin(&wm.find, wm.reader, true);
            wm.step = G_FIND;
        }
        return;
    }
    switch (iso_find_step(&wm.find)) {
    case ISO_CARD:
        if (wm.find.id.uid_len != wm.id.uid_len || memcmp(wm.find.id.uid, wm.id.uid, wm.id.uid_len)) {
            write_end(WRITE_NONE, T("Another card. Nothing written."));
            break;
        }
        open_lock();
        wm.lost = false;
        wm.selected = true;
        wm.woken = false;
        wm_reset_login();
        wm.s = 0; /* sectors from 1 up, 0 last */
        if (uid_first() && wm.block0)
            begin_block0(now);
        else
            next_sector_to_write();
        break;
    case ISO_NONE:
        if (now - wm.lost_at < WRITE_REMOVED_MS) { /* it may come back */
            wm.lost = true;
            iso_find_begin(&wm.find, wm.reader, true);
            break;
        }
        write_end_for(WRITE_NONE, WHY_GONE);
        break;
    case ISO_MANY:
        write_end_for(WRITE_NONE, WHY_ONLY_BLANK);
        break;
    default:
        break;
    }
}

/* ---- writing ---- */

static void sector_refused(void)
{
    wm.refused_sector = true;
    wm.refused = wm.s;
    wm_begin_compare();
}

/* something went wrong with the blank there or not: select again, and the item is read again first */
static void trouble(void)
{
    if (wm_before_block0())
        wm.stale = true;
    wm.selected = false;
    if (++wm.fails > (wr.out ? 1u : FAILS)) /* after a stop one more try */
        sector_refused();
}

static void sector_write(uint32_t s)
{
    wm.s = (uint8_t)s;
    wm.b = (uint16_t)(first_of(s) + (s ? 0 : 1));
    wm.fails = wm.round = wm.puts = 0;
    wm.temp = wm.verify = wm.dirty = false;
    wm.step = wm_unlocks(s) ? W_UTRY : W_BLOCK;
}

/* the 80 login did not do: keys from here on */
static void drop80(void)
{
    if (++wm.no80 >= 2)
        wm.by80 = false;
}

/* from 1 up, then 0 */
static void next_sector_to_write(void)
{
    uint32_t s = wm.s + 1u;

    while (s < wm.sectors && !target(s))
        s++;
    if (s < wm.sectors || target(0))
        sector_write(s < wm.sectors ? s : 0);
    else
        wm_begin_compare(); /* ERASE: sector 0 stays */
}

static void after_sector(void)
{
    if (wm.s)
        next_sector_to_write();
    else
        wm_begin_compare();
}

/* sector 0's data is in: block 0, then its trailer */
static void begin_block0(uint32_t now)
{
    if (!wm.block0) {
        wm.step = W_TCHECK;
        return;
    }
    if (!wm.gen1a && !uid_first() && wm_uid_bound(0) && !wm.temp) {
        wm.temp = true; /* keys that do not depend on the UID first */
        wm.step = W_TCHECK;
        return;
    }
    if (wm.gen1a) {
        wm.step = W_BLOCK0;
    } else {
        write_fields_off();
        wm.selected = false;
        wm.t = now;
        wm.step = W_ASK;
        wr.state = WRITE_ASKING;
        sound_play(SOUND_ASK);
    }
}

static void data_done(uint32_t now)
{
    wm.fails = 0;
    if (!wm.verify) { /* all of the sector is out: read it back */
        wm.verify = true;
        wm.b = (uint16_t)(first_of(wm.s) + (wm.s ? 0 : 1));
        wm.step = W_VERIFY;
    } else if (wm.s) {
        wm.step = W_TCHECK;
    } else {
        begin_block0(now);
    }
}

static void trailer_done(uint32_t now)
{
    uint32_t s = wm.s;
    uint8_t t[16];
    uint8_t c[4];

    wm_temp_trailer(s, t);
    wm.key[s][0] = SRC_MEM_A;
    wm.key[s][1] = SRC_MEM_B;
    memcpy(wm.acc[s], t + 6, 3);
    wm.gpb[s] = t[9];
    wm.flag[s] = (uint8_t)((wm.flag[s] | F_ACCESS) & ~F_B_DATA);
    if (mfc_access(t + 6, c) && c[3] <= 2)
        wm.flag[s] |= F_B_DATA;
    wm.fails = wm.round = wm.puts = 0;
    if (wm.temp) {
        wm.temp = false;
        set_bit(wm.equal, trailer_of(s), false);
        if (wr.out)
            wm.dirty = false; /* no question after a stop */
        else
            begin_block0(now);
    } else {
        wm.dirty = false;
        set_bit(wm.equal, trailer_of(s), true);
        after_sector();
    }
}

/* the access bits are open now: t is what the sector's trailer holds */
static void sector_opened(uint32_t s, const uint8_t t[16])
{
    if (planned(trailer_of(s))) {
        wm.key[s][0] = SRC_MEM_A;
        wm.key[s][1] = SRC_MEM_B;
    }
    memcpy(wm.acc[s], t + 6, 3);
    wm.gpb[s] = t[9];
    wm.flag[s] = (uint8_t)((wm.flag[s] | F_B_DATA) & ~(F_SHUT | F_BLIND));
    set_bit(wm.equal, trailer_of(s), false);
    wm.fails = wm.puts = 0;
    wm.step = W_BLOCK;
}

/* a locked sector: its trailer first. W_UTRY looks whether it is open, W_UPUT writes it */
static void unlock_step(uint32_t now)
{
    uint32_t s = wm.s, src = planned(trailer_of(s)) ? SRC_MEM_A : wm.key[s][0];
    uint8_t d[16], t[16];
    bool failed;

    if (wr.stop) {
        wm.stopped = true;
        wm_begin_compare();
        return;
    }
    if (!wm_ready(now))
        return;
    if (wm.step == W_UTRY) {
        if (!wm_need_login(s, 0, src, &failed)) {
            if (failed)
                wm.step = W_UPUT;
        } else if (!iso_read(wm.reader, (uint8_t)trailer_of(s), d)) {
            trouble();
        } else {
            wm_open_trailer(s, d, t);
            if (!memcmp(d + 6, t + 6, 4) && !memcmp(d + 10, t + 10, 6))
                sector_opened(s, t);
            else
                wm.step = W_UPUT;
        }
        return;
    }
    int slot = wm_unlock_slot(s);
    if (slot < 0 || wm.puts >= 3) {
        sector_refused();
        return;
    }
    if (!wm_need_login(s, (uint32_t)slot, wm.key[s][slot], &failed)) {
        if (failed) { /* it may be open already */
            wm.step = W_UTRY;
            trouble();
        }
        return;
    }
    if (!iso_read(wm.reader, (uint8_t)trailer_of(s), d)) {
        wm.step = W_UTRY;
        trouble();
        return;
    }
    wm_open_trailer(s, d, t);
    wm.puts++;
    wm.step = W_UTRY;
    if (iso_write(wm.reader, (uint8_t)trailer_of(s), t) != ISO_WRITTEN)
        trouble();
    else
        wm.selected = false; /* the keys may have changed */
}

/* Every frame pair (A0 and data, a wake-up, A8) is one step. Held on over steps: block 0 until it
 * is read back, and the trailer of a sector whose data is all out (docs/WRITE.md) */
bool wm_held(void)
{
    switch (wm.step) {
    case W_BLOCK0:
    case W_BLOCK0_SEND:
        return wm.block0_sent; /* again, another way */
    case W_BLOCK0_READ:
        return true;
    case W_VERIFY:
    case W_TCHECK:
    case W_TREAD:
    case W_TCHECK_B:
    case W_TPUT:
        /* sector 0's trailer never before a wanted block 0 */
        return wm.dirty && planned(trailer_of(wm.s)) && (wm.s || !wm.block0 || wm.block0_sent || wm.temp);
    default:
        return false;
    }
}

void wm_write_part(uint32_t now)
{
    uint32_t s = wm.s, block = wm.b, last_data = trailer_of(s);
    uint8_t d[16], t[16];
    bool failed = false;

    switch (wm.step) {
    case W_UTRY:
    case W_UPUT:
        unlock_step(now);
        break;
    case W_BLOCK: /* read: equal blocks are not written */
    case W_VERIFY: {
        if (wr.stop) {
            wm.stopped = true;
            wm_begin_compare();
            break;
        }
        if (block >= last_data) {
            data_done(now);
            break;
        }
        if (!planned(block)) {
            wm.b++;
            break;
        }
        if (!wm_ready(now))
            break;
        int slot = wm.gen1a ? 0 : wm_data_slot(s, block, false);
        if (slot < 0) { /* cannot be seen: written only if it can be, never checked */
            if (wm.step == W_BLOCK && !bit(wm.equal, block) && (wm.gen1a || wm_data_slot(s, block, true) >= 0))
                wm.step = W_PUT;
            else
                wm.b++;
            break;
        }
        if (!wm_need_login(s, (uint32_t)slot, wm.key[s][slot], &failed)) {
            if (failed)
                trouble();
            break;
        }
        if (!iso_read(wm.reader, (uint8_t)block, d)) {
            trouble();
            break;
        }
        bool same = !memcmp(d, data_of(block), 16);
        set_bit(wm.equal, block, same);
        if (wm.step == W_BLOCK && !same) {
            wm.step = W_PUT;
        } else if (wm.step == W_VERIFY && !same) {
            if (++wm.round > 1) {
                sector_refused();
            } else { /* once more from the start of the sector */
                wm.verify = false;
                wm.b = (uint16_t)(first_of(s) + (s ? 0 : 1));
                wm.step = W_BLOCK;
            }
        } else {
            wm.fails = 0;
            wm.b++;
        }
        break;
    }
    case W_PUT: {
        if (!wm_ready(now))
            break;
        int slot = wm.gen1a ? 0 : wm_data_slot(s, block, true);
        if (slot < 0) {
            sector_refused();
            break;
        }
        bool by80 = wm.by80;
        if (!wm_need_login(s, by80 ? 0 : (uint32_t)slot, by80 ? SRC_80 : wm.key[s][slot], &failed)) {
            if (failed && by80)
                drop80();
            else if (failed)
                trouble();
            break;
        }
        iso_write_t r = iso_write(wm.reader, (uint8_t)block, data_of(block));
        wm.dirty = true;
        if (r != ISO_WRITTEN) {
            wm.step = W_BLOCK;
            if (by80 && r == ISO_REFUSED) {
                wm.by80 = false;
                wm.selected = false;
            } else {
                trouble();
            }
            break;
        }
        wm.no80 = 0;
        wm.b++;
        wm.step = W_BLOCK;
        break;
    }
    case W_TCHECK: /* is the trailer already the wanted one? Read back by its new keys */
        if (!planned(trailer_of(s))) {
            if (wm.temp)
                sector_refused();
            else
                after_sector();
            break;
        }
        if (wr.stop) {
            wm.stopped = true;
            wm_begin_compare();
            break;
        }
        if (!wm_ready(now))
            break;
        if (wm.gen1a) {
            wm.step = W_TREAD;
        } else if (wm_need_login(s, 0, SRC_MEM_A, &failed)) {
            wm.step = W_TREAD;
        } else if (failed) {
            wm.step = W_TPUT;
        }
        break;
    case W_TREAD: {
        uint8_t c[4];
        if (!wm_ready(now))
            break;
        if (!wm.gen1a && !wm_need_login(s, 0, SRC_MEM_A, &failed)) {
            wm.step = failed ? W_TPUT : W_TREAD;
            break;
        }
        if (!iso_read(wm.reader, (uint8_t)trailer_of(s), t)) {
            wm.step = W_TCHECK;
            trouble();
            break;
        }
        wm_temp_trailer(s, d);
        bool readable = mfc_access(d + 6, c) && c[3] <= 2;
        if (wm.gen1a ? memcmp(t, d, 16) != 0 : memcmp(t + 6, d + 6, 4) != 0 || (readable && memcmp(t + 10, d + 10, 6)))
            wm.step = W_TPUT;
        else if (wm.gen1a || readable)
            trailer_done(now);
        else
            wm.step = W_TCHECK_B;
        break;
    }
    case W_TCHECK_B:
        if (!wm_ready(now))
            break;
        if (wm_need_login(s, 1, SRC_MEM_B, &failed))
            trailer_done(now);
        else if (failed)
            wm.step = W_TPUT;
        break;
    case W_TPUT: {
        if (!wm_ready(now))
            break;
        wm_temp_trailer(s, t);
        int slot = 0;
        if (!wm.gen1a) { /* the key that may change what differs */
            bool key_a, access, key_b;
            wm_trailer_diff(s, t, &key_a, &access, &key_b);
            slot = wm_trailer_slot(s, key_a, access, key_b);
        }
        if (slot < 0 || wm.puts >= 3) {
            sector_refused();
            break;
        }
        bool by80 = wm.by80;
        if (!wm_need_login(s, by80 ? 0 : (uint32_t)slot, by80 ? SRC_80 : wm.key[s][slot], &failed)) {
            if (failed && by80) {
                drop80();
            } else if (failed) { /* the old key does not open it any more */
                wm.step = W_TCHECK;
                trouble();
            }
            break;
        }
        wm.puts++;
        wm.step = W_TCHECK;
        iso_write_t r = iso_write(wm.reader, (uint8_t)trailer_of(s), t);
        if (r == ISO_REFUSED && by80) {
            wm.by80 = false;
            wm.puts--;
            wm.selected = false;
        } else if (r != ISO_WRITTEN) {
            trouble();
        } else {
            wm.selected = false; /* the keys may have changed */
        }
        break;
    }
    case W_BLOCK0:
        if (uid_first() && wr.stop) {
            write_end(WRITE_NONE, T("Stopped. Nothing was written."));
            break;
        }
        if (!wm_ready(now))
            break;
        if (wm.stale) {
            wm_precheck_begin();
            break;
        }
        if (!iso_lock_block0(data_of(0))) {
            sector_refused();
            break;
        }
        wm.step = W_BLOCK0_SEND;
        break;
    case W_BLOCK0_SEND: {
        if (!wm_ready(now))
            break;
        if (wm.stale) {
            wm_precheck_begin();
            break;
        }
        int slot = wm.gen1a ? 0 : wm_data_slot(0, 0, true);
        if (slot < 0) {
            wm.step = W_TCHECK;
            break;
        }
        if (wm.kind == BLANK_M17B && !wm_same_uid() && !wm.a8_done) { /* the UID first, then block 0 */
            uint8_t sak = mem()->id.sak ? mem()->id.sak : data_of(0)[7] & 0x7F;
            wm.block0_sent = wm.a8_done = wm.dirty = true;
            iso_write_t r = iso_write_uid7(wm.reader, sak);
            wm.selected = false;
            if (r != ISO_WRITTEN) {
                wm.stays = r == ISO_SILENT ? STAY_SILENT : STAY_REFUSED;
                wm.step = W_TCHECK;
            }
            break;
        }
        bool by80 = wm.by80 && !wm.b0_done80;
        if (!wm_need_login(0, by80 ? 0 : (uint32_t)slot, by80 ? SRC_80 : wm.key[0][slot], &failed)) {
            if (failed && by80)
                drop80();
            else if (failed)
                trouble();
            break;
        }
        wm.b0_80 = by80;
        wm.block0_sent = wm.dirty = true; /* once a way: whatever comes back, it is read */
        wm.block0_silent = iso_write(wm.reader, 0, data_of(0)) == ISO_SILENT;
        wm.selected = false;
        wm.step = W_BLOCK0_READ;
        break;
    }
    case W_BLOCK0_READ: {
        if (!wm_ready(now))
            break;
        int slot = wm.gen1a ? 0 : wm_data_slot(0, 0, false);
        if (slot < 0) {
            wm.step = W_TCHECK;
            break;
        }
        if (!wm_need_login(0, (uint32_t)slot, wm.key[0][slot], &failed)) {
            if (failed)
                trouble();
            break;
        }
        if (!iso_read(wm.reader, 0, d)) {
            trouble();
            break;
        }
        bool same = !memcmp(d, data_of(0), 16);
        set_bit(wm.equal, 0, same);
        if (!same && wm.gen1a && ++wm.round < FAILS) { /* a Gen1a may get it again */
            wm.selected = false;
            wm.step = W_BLOCK0;
            break;
        }
        if (!same && wm.b0_80) { /* GDM: again if unanswered, then with the key */
            wm.b0_80 = false;
            wm.b0_done80 = !wm.block0_silent || ++wm.no80 >= 2;
            wm.selected = false;
            wm.step = W_BLOCK0;
            break;
        }
        wm.stays = same ? STAY_NOT : wm.block0_silent ? STAY_SILENT : STAY_REFUSED;
        wm.fails = 0;
        wm.selected = false; /* anew: it must answer with what block 0 says */
        wm.step = W_TCHECK;
        if (uid_first() && !same) {
            write_end(WRITE_NONE, T("This card's UID cannot be changed. Nothing was written."));
        } else if (uid_first()) { /* now the rest */
            wm.block0 = false;
            next_sector_to_write();
        }
        break;
    }
    default:
        break;
    }
}

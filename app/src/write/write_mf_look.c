/* SPDX-License-Identifier: MIT */
/* Step 1: what the blank is, which keys open it and what it holds. */
#include "write_mf.h"

#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "keylist.h"
#include "mfc.h"
#include "write_int.h"

#define SRCS      (MFC_KEYS + 2u)

#define QL88_17B  7u /* line of the public key B of sector 17 */

void wm_look_reader(uint32_t now, uint32_t r)
{
    iso_lock_close();
    wm.reader = (uint8_t)r;
    if (!r)
        wm.missing = 0;
    wm.gen1a = false;
    wm.wake = 0;
    wm.wake_asked = 0;
    wm.w40 = wm.w20 = wm.cfg[0] = wm.cfg[1] = 0;
    wm.asked80 = wm.has80 = false;
    write_fields_off();
    wm.t = now;
    wm.step = L_OFF;
}

static void no_blank(write_why_t code)
{
    write_end_for(WRITE_NONE, code);
}

static void next_reader(uint32_t now)
{
    if (wm.reader + 1u < FM_READERS)
        wm_look_reader(now, wm.reader + 1u);
    else if (wr.erase)
        erase_lf_begin(now);
    else
        no_blank(wm.missing ? WHY_NO_READER : WHY_NO_BLANK);
}

static void sector_look(uint32_t s)
{
    wm.s = (uint8_t)s;
    wm.cand = wm.slot = wm.fails = 0;
    wm.key_refused = false;
    wm.key[s][0] = wm.key[s][1] = SRC_NONE;
    wm.step = L_KEY;
}

/* the trailers of memory are not what is written: its own keys are tried apart */
static bool old_keys(void)
{
    return wr.erase || wr.phone == PHONE_CARD;
}

/* the order of the keys to try: those of spec/reader_hf.md; WRITE then those of the card in memory and the list,
 * ERASE the list and then those of the card in memory */
static uint32_t candidate(uint32_t i, uint32_t s)
{
    if (wr.erase && !s) { /* first the keys that tell a HUID or QL88: never to be missed */
        if (i < 2)
            return i ? MFC_QL88_LINE : MFC_HUID_LINE;
        i -= 2;
    }
    if (i == 0 && s) /* what opened the sector before is likely to open this one */
        return wm.key[s - 1][0];
    i -= 1;
    if (wr.phone == PHONE_IMAGE) { /* the factory key and the card's, nothing else */
        static const uint16_t src[] = {0, SRC_MEM_A, SRC_MEM_B};
        return i < 3 ? src[i] : SRC_NONE;
    }
    uint32_t at = wr.erase ? MFC_KEYS : SRCS; /* where the list comes */
    if (i >= at && i - at < keylist_count())
        return SRC_USER + i - at;
    if (i >= at)
        i -= keylist_count();
    return i < SRCS + (old_keys() ? 2u : 0) ? i : SRC_NONE;
}

static void key_step(void)
{
    uint32_t s = wm.s, src = candidate(wm.cand, s);
    bool eighteen = wm.sectors == 18;

    if (wm.cand > SRCS + keylist_count() + (wr.erase ? 4u : old_keys() ? 2u : 0) || (wm_has_key(s, 0) && (wm_has_key(s, 1) || (wm.flag[s] & F_B_DATA)))) {
        wm.step = L_DATA;
        wm.b = (uint16_t)first_of(s);
        return;
    }
    if (wm.key_refused) { /* the blank is there: it was the key */
        wm.key_refused = false;
        if (++wm.slot > 1) {
            wm.slot = 0;
            wm.cand++;
        }
        return;
    }
    bool skip = src == SRC_NONE || wm.key[s][wm.slot] != SRC_NONE || (wm.slot && (wm.flag[s] & F_B_DATA)) ||
                !wm_src_known(src, s) || (src < MFC_KEYS && mfc_keys[src].use == KEY_18 && !eighteen);
    if (!skip) {
        bool failed;
        if (wm_need_login(s, wm.slot, src, &failed)) {
            wm.key[s][wm.slot] = (uint16_t)src;
            if (!s)
                wm_judge_kind();
            if (!(wm.flag[s] & F_ACCESS)) {
                wm.step = L_TRAILER;
                return;
            }
        } else {
            wm.key_refused = failed;
            return;
        }
    }
    if (++wm.slot > 1) {
        wm.slot = 0;
        wm.cand++;
    }
}

/* the blank's trailer in t: its access bits, and whether it is the wanted one */
static void trailer_seen(uint32_t s, const uint8_t t[16])
{
    uint8_t c[4];

    memcpy(wm.acc[s], t + 6, 3);
    wm.gpb[s] = t[9];
    wm.flag[s] |= F_ACCESS;
    if (mfc_access(t + 6, c) && c[3] <= 2)
        wm.flag[s] |= F_B_DATA;
}

/* what differs between the blank's keys and access bits and the wanted trailer, as far as known */
void wm_trailer_diff(uint32_t s, const uint8_t *want, bool *key_a, bool *access, bool *key_b)
{
    *key_a = !wm_has_key(s, 0) || memcmp(wm_key_bytes(wm.key[s][0], s), want, 6) != 0;
    *access = memcmp(wm.acc[s], want + 6, 3) != 0;
    *key_b = !(wm.flag[s] & F_B_DATA) && (!wm_has_key(s, 1) || memcmp(wm_key_bytes(wm.key[s][1], s), want + 10, 6) != 0);
}

/* does the trailer need writing, and can it be? */
static void trailer_judge(uint32_t s, const uint8_t t[16])
{
    uint32_t block = trailer_of(s);
    uint8_t want[16];

    if (!planned(block))
        return;
    wm_wanted(s, want);
    bool key_a, access, key_b;
    if (wm.gen1a) {
        key_a = memcmp(t, want, 6) != 0;
        access = memcmp(t + 6, want + 6, 4) != 0;
        key_b = memcmp(t + 10, want + 10, 6) != 0;
    } else {
        wm_trailer_diff(s, want, &key_a, &access, &key_b);
        access |= t[9] != want[9];
        if (wm.flag[s] & F_B_DATA)
            key_b = memcmp(t + 10, want + 10, 6) != 0;
    }
    if (!key_a && !access && !key_b) {
        set_bit(wm.equal, block, true);
        return;
    }
    wm.flag[s] |= F_DIFF;
    if (!wm.gen1a && wm_trailer_slot(s, key_a, access, key_b) < 0)
        wm.flag[s] |= F_LOCKED;
}

static void block_seen(uint32_t s, uint32_t block, const uint8_t d[16])
{
    bool zero = true;

    for (uint32_t i = 0; i < 16; i++)
        zero &= !d[i];
    if (block && !zero)
        wm.holds_data = true;
    if (planned(block) && !memcmp(d, data_of(block), 16))
        set_bit(wm.equal, block, true);
    else if (planned(block) && block && !wm.gen1a && wm_data_slot(s, block, true) < 0)
        wm.flag[s] |= F_SHUT;
}

static void next_look_sector(void);

static void data_look(void)
{
    uint32_t s = wm.s, block = wm.b;
    uint8_t d[16];
    bool failed;

    if (block > trailer_of(s) || (!wm.gen1a && block == trailer_of(s))) {
        next_look_sector();
        return;
    }
    if (!wm_sector_opens(s)) {
        next_look_sector();
        return;
    }
    int slot = wm.gen1a ? 0 : wm_data_slot(s, block, false);
    if (slot < 0) { /* cannot be seen: done if the sector already is the wanted one */
        if (planned(block)) {
            wm.flag[s] |= F_BLIND;
            if (!(wm.flag[s] & F_DIFF) && !wr.erase)
                set_bit(wm.equal, block, true);
            else
                wm.flag[s] |= F_SHUT;
        }
        wm.b++;
        return;
    }
    if (!wm_need_login(s, (uint32_t)slot, wm.key[s][slot], &failed))
        return;
    if (!iso_read(wm.reader, (uint8_t)block, d)) {
        wm.selected = false;
        if (++wm.fails >= FAILS)
            no_blank(WHY_UNREADABLE);
        return;
    }
    wm.fails = 0;
    if (block == trailer_of(s)) { /* a Gen1a shows all of it */
        trailer_seen(s, d);
        trailer_judge(s, d);
    } else {
        block_seen(s, block, d);
    }
    wm.b++;
}

static void look_done(void)
{
    if (wr.erase) {
        erase_hf_ready();
        return;
    }
    iso_lock_close();
    write_fields_off();
    wr.state = WRITE_READY;
}

/* an M+ shows block 255 after any login: asked of the first sector that opens */
static void sectors_done(void)
{
    for (uint32_t s = 0; !wm.gen1a && wm.kind != BLANK_QL88 && wr.phone != PHONE_IMAGE && s < wm.sectors; s++) {
        if (wm_has_key(s, 0) || wm_has_key(s, 1)) {
            wm.probe = (uint8_t)s;
            wm.step = L_MPLUS;
            return;
        }
    }
    look_done();
}

static void next_look_sector(void)
{
    uint32_t s = wm.s + 1u;

    while (s < wm.sectors && !target(s))
        s++;
    if (s >= wm.sectors) {
        sectors_done();
        return;
    }
    if (wm.gen1a) {
        wm.s = (uint8_t)s;
        wm.b = (uint16_t)first_of(s);
        wm.key[s][0] = wm.key[s][1] = SRC_NONE;
        wm.step = L_DATA;
    } else {
        sector_look(s);
    }
}

static void begin_sectors(void)
{
    for (uint32_t i = 0; i < MFC_CALC; i++)
        mfc_uid_key(wm.id.uid + wm.id.uid_len - 4, mfc_keys[MFC_SOURCE_LINE + i].key, wm.calc[i]);
    wm.s = 0;
    if (wr.erase) {
        wm_judge_kind(); /* sector 17 tells a QL88 */
        /* 2K; 18 sectors that can be no M+ */
        if (wm.type == MFC_2K || (wm.type == MFC_18 && (wm.gen1a || wm.kind == BLANK_QL88))) {
            look_done();
            return;
        }
    }
    if (wm.gen1a) {
        wm.b = 0;
        wm.key[0][0] = wm.key[0][1] = SRC_NONE;
        wm.step = L_DATA;
    } else {
        sector_look(0);
    }
    wm_judge_kind();
}

uint32_t wm_percent(void)
{
    /* sector 0 is written last */
    uint32_t done = wr.state == WRITE_LOOKING ? wm.s : wm.s ? wm.s - 1u : wm.sectors - 1u;
    uint32_t in = 0, keys = keylist_count(); /* of the sector: a long list takes its time */

    if (wr.state == WRITE_LOOKING && keys && wm.step >= L_KEY && wm.step <= L_MPLUS)
        in = wm.step == L_DATA || wm.step == L_MPLUS ? 100u : wm.cand * 100u / (MFC_KEYS + 6u + keys);
    return (done * 100u + in) / wm.sectors;
}

void wm_look_step(uint32_t now)
{
    switch (wm.step) {
    case L_OFF:
    case L_BOOT:
    case L_CONFIG:
        if (wm_field_step(now, L_OFF)) {
            if (wm.missing >> wm.reader & 1) { /* left out, as by READ */
                next_reader(now);
                break;
            }
            iso_find_begin(&wm.find, wm.reader, true);
            wm.step = L_FIND;
        }
        break;
    case L_WAKE:
    case L_WAKE20: {
        /* each once, E0 00 after an answer; then the field off and on */
        uint32_t w = wm.step == L_WAKE ? 0 : 1;
        iso_lock_look(wm.reader);
        if (!w)
            wm.w40 = (uint8_t)iso_gen1a_wake(wm.reader);
        else
            wm.w20 = (uint8_t)iso_wake20(wm.reader);
        if ((w ? wm.w20 : wm.w40) == 1) /* 40 alone: 43 ended the wake-up, or may have */
            wm.cfg[w] = (uint8_t)iso_config(wm.reader, wm.config[w]);
        if (!w)
            wm.wake = wm.w40;
        else if (!wm.wake && wm.w20 == 1)
            wm.wake = 3;
        wm.gen1a = wm.wake != 0;
        /* 20 only where 40 said nothing; mf magic asks both */
        wm.wake_asked = !w && (!wm.wake || wr.magic) ? 1 : 2;
        fm_power(wm.reader, false);
        wm.t = now;
        wm.step = G_OFF;
        break;
    }
    case L_FIND:
        switch (iso_find_step(&wm.find)) {
        case ISO_CARD:
            wm.id = wm.find.id;
            iso_halt(wm.reader);
            iso_find_begin(&wm.find, wm.reader, false);
            wm.step = L_SECOND;
            break;
        case ISO_MANY:
            no_blank(WHY_ONLY_BLANK);
            break;
        case ISO_NONE:
            next_reader(now);
            break;
        default:
            break;
        }
        break;
    case L_SECOND:
        switch (iso_find_step(&wm.find)) {
        case ISO_CARD:
        case ISO_MANY:
            no_blank(WHY_ONLY_BLANK);
            break;
        case ISO_NONE:
            if (!wm.id.sak) { /* an Ultralight or NTAG gets no wake-up and no login */
                no_blank(WHY_NOT_MIFARE);
                break;
            }
            wm.selected = false;
            if (wr.phone == PHONE_IMAGE)
                wm.wake_asked = 2; /* a phone gets no wake-up */
            write_fields_off(); /* the wake-up wants a card that is not selected */
            wm.t = now;
            wm.step = G_OFF;
            break;
        default:
            break;
        }
        break;
    case L_SIZE: {
        if (wr.magic) { /* the last question, then the end */
            wm.gen1a = false;
            if (wm_ready(now)) {
                iso_lock_look(wm.reader);
                wm.has80 = iso_ask80(wm.reader, wm.nt80);
                wm_judge_kind();
                write_end(WRITE_NONE, NULL);
            }
            break;
        }
        if (wr.erase) {
            erase_size_step(now);
            break;
        }
        bool gen1a = wm.gen1a;
        wm.gen1a = false; /* this one is asked the ordinary way */
        if (wm_ready(now)) {
            wm.smaller = !iso_block_exists(wm.reader, mfc_types[wm_type()].last_block);
            wm.selected = false;
            wm.step = L_QL88;
        }
        if (wr.state == WRITE_LOOKING)
            wm.gen1a = gen1a;
        if (wm.step == L_QL88 && wm.smaller) {
            wm.key[0][0] = wm.key[0][1] = SRC_NONE;
            wm_judge_kind();
            look_done();
        }
        break;
    }
    case L_QL88: {
        if (!wm.gen1a && !wm.asked80) { /* is the 80 login on? */
            if (wm_ready(now)) {
                iso_lock_look(wm.reader);
                wm.has80 = iso_ask80(wm.reader, wm.nt80);
                iso_lock_close();
                wm.asked80 = true;
                wm.selected = false;
            }
            break;
        }
        bool gen1a = wm.gen1a, failed = false;
        wm.gen1a = false;
        if (wm.id.uid_len != 4 || gen1a) {
            wm.gen1a = gen1a;
            wm.selected = false;
            begin_sectors();
            break;
        }
        if (wm_ready(now) && (wm_need_login(17, 1, QL88_17B, &failed) || failed)) {
            wm.sector17 = !failed;
            wm.selected = false;
            begin_sectors();
        }
        break;
    }
    case L_KEY:
        if (wm_ready(now))
            key_step();
        break;
    case L_TRAILER: {
        uint8_t t[16];
        if (!wm_ready(now))
            break;
        if (!iso_read(wm.reader, (uint8_t)trailer_of(wm.s), t)) {
            wm.selected = false;
            wm.step = L_KEY;
            if (++wm.fails >= FAILS)
                no_blank(WHY_UNREADABLE);
            break;
        }
        wm.fails = 0;
        trailer_seen(wm.s, t);
        wm.step = L_KEY;
        break;
    }
    case L_DATA:
        if (!wm_ready(now))
            break;
        /* the trailer's judgement needs both keys, and the data blocks need it */
        if (!wm.gen1a && wm.b == first_of(wm.s) && (wm.flag[wm.s] & F_ACCESS)) {
            uint8_t t[16];
            if (wm.flag[wm.s] & F_B_DATA) {
                uint32_t slot = wm_has_key(wm.s, 0) ? 0 : 1;
                bool failed;
                if (!wm_need_login(wm.s, slot, wm.key[wm.s][slot], &failed))
                    break;
                if (!iso_read(wm.reader, (uint8_t)trailer_of(wm.s), t)) {
                    wm.selected = false;
                    break;
                }
            } else {
                memset(t, 0, sizeof t);
                memcpy(t + 6, wm.acc[wm.s], 3);
                t[9] = wm.gpb[wm.s];
            }
            trailer_judge(wm.s, t);
        }
        data_look();
        break;
    case L_MPLUS: {
        uint32_t s = wm.probe, slot = wm_has_key(s, 0) ? 0 : 1;
        uint8_t d[16];
        bool failed;
        if (!wm_ready(now))
            break;
        if (wm_need_login(s, slot, wm.key[s][slot], &failed)) {
            if (iso_read(wm.reader, 255, d))
                wm.mplus = (uint8_t)blank_mplus(d);
            wm.selected = false;
            wm_judge_kind();
            look_done();
        } else if (failed) {
            look_done();
        }
        break;
    }
    default:
        break;
    }
}

/* the field up again: for the wake-up, and after it */
void wm_again_step(uint32_t now)
{
    if (!wm_field_step(now, G_OFF))
        return;
    if (wr.phone == PHONE_IMAGE)
        begin_sectors(); /* logins and reads only */
    else
        wm.step = !wm.wake_asked ? L_WAKE : wm.wake_asked == 1 ? L_WAKE20 : L_SIZE;
}

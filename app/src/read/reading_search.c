/* SPDX-License-Identifier: MIT */
/* A pass: looking for a card, the list of what was found, reading it. */
#include "reading_int.h"

#include <string.h>

#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "lf_rhythm.h"
#include "iso14443b.h"
#include "mfc.h"
#include "nsc.h"
#include "ntag.h"
#include "plat.h"
#include "t5577.h"

#define LF_LISTEN_MS  250u
#define LF_MORE_MS    250u
#define RETRY_MS      20u
#define B_LOW_MS      2u    /* NPD low, 1 ms */
#define B_FIELD_MS    11u   /* 10 ms before REQB */
#define LF_FIND       (3u * 4096u + 1024u) /* in carrier periods: time for 3 frames */

static iso_find_t find;
/* EM4100 numbers and the carriers each answered at; a READ keeps to the first */
static struct {
    uint8_t id[EM4100_ID];
    uint16_t periods, low, high;
} cand[4];

uint32_t rd_khz_of(uint32_t round)
{
    return round == FM_READERS ? LF_FDXB_KHZ : lf_carriers[round - ROUND_EM];
}

void rd_new_card(card_kind_t kind)
{
    memcard_begin(kind);
    rd.removed = rd.partial = false;
}

static bool in_where(uint32_t round)
{
    switch (rd.where) {
    case WHERE_BACK:
        return round == 0;
    case WHERE_FRONT:
        return round == 1;
    case WHERE_LF:
        return round >= FM_READERS;
    default:
        return true;
    }
}

void rd_em_entry(const uint8_t id[EM4100_ID], uint32_t khz, uint32_t periods)
{
    if (rd_listed < READ_FOUND_MAX) {
        read_found_t *f = rd_add(FOUND_EM4100);
        memcpy(f->em_id, id, EM4100_ID);
        f->khz = (uint16_t)khz;
        f->periods = (uint16_t)periods;
        f->side = 0;
    }
}

static void em_card(uint32_t i)
{
    rd_new_card(CARD_EM4100);
    memcpy(memcard_writable()->em_id, cand[i].id, EM4100_ID);
    memcard_writable()->periods = cand[i].periods;
    memcard_writable()->khz_low = cand[i].low;
    memcard_writable()->khz_high = cand[i].high;
    memcard_writable()->khz = (uint16_t)lf_made_for(cand[i].low, cand[i].high);
}

/* a number came at this carrier; false if it is not one that counts */
bool rd_note(uint32_t khz, const uint8_t id[EM4100_ID], uint32_t periods)
{
    uint32_t i = 0;

    if (rd.chosen && (rd_wanted.kind != FOUND_EM4100 || memcmp(id, rd_wanted.em_id, EM4100_ID)))
        return false;
    while (i < rd_cands && memcmp(cand[i].id, id, EM4100_ID))
        i++;
    if (i == rd_cands) {
        if (rd_cands == (rd.detect ? sizeof cand / sizeof cand[0] : 1u))
            return false;
        memcpy(cand[i].id, id, EM4100_ID);
        cand[i].periods = (uint16_t)periods;
        cand[i].low = cand[i].high = (uint16_t)khz;
        rd_cands++;
    }
    if (khz < cand[i].low)
        cand[i].low = (uint16_t)khz;
    if (khz > cand[i].high)
        cand[i].high = (uint16_t)khz;
    return true;
}

/* everything has been looked at, or the time is up */
void rd_pass_over(void)
{
    if (rd_cands && rd.detect) {
        for (uint32_t i = 0; i < rd_cands; i++)
            rd_em_entry(cand[i].id, cand[i].high, cand[i].periods);
    } else if (rd_cands) {
        em_card(0);
        rd_cands = 0;
        rd_finish(END_CARD);
        return;
    }
    rd_cands = 0;
    rd_finish(rd.chosen ? END_NOT_FOUND : rd.detect && rd_listed ? END_FOUND : END_NOTHING);
}

static void next_in_round(void)
{
    rd_carrier_off(plat_millis());
    if (rd.chosen) {
        if (!rd_cands) {
            rd_pass_over();
            return;
        }
        if (!rd.ranging) { /* heard at its own carrier: now all the others */
            rd.ranging = true;
            rd.round = ROUND_EM - 1;
        }
        rd.round++;
        if (rd.round < ROUNDS && rd_khz_of(rd.round) == rd_wanted.khz)
            rd.round++;
    } else {
        rd.round++;
    }
    rd.step = S_NEXT;
}

read_found_t *rd_add(found_kind_t kind)
{
    read_found_t *f = &rd_list[rd_listed++];

    memset(f, 0, sizeof *f);
    f->kind = (uint8_t)kind;
    f->side = (uint8_t)rd.reader;
    return f;
}

static void card_begin(const iso_id_t *id)
{
    ntag_keep(memcard_writable());
    rd_new_card(CARD_UNTYPED);
    memcard_writable()->id = *id;
    memcard_writable()->side = (uint8_t)rd.reader;
    if (ntag_like(id))
        ntag_begin(&rd_ntag, memcard_writable(), true);
    else
        mfc_begin(&rd_mfc, memcard_writable());
    rd.lost = false;
    rd.cycle = 0;
    rd.step = S_CARD;
}

/* a written NSCK may still answer as a card: its signal is listened for before anything is read */
static bool blank_there(void)
{
    if (rd.reader || rd.nsc_done)
        return false;
    for (uint32_t i = rd.first; i < rd_listed; i++) {
        if (rd_list[i].kind == FOUND_SEVERAL || nsc_blank_like(&rd_list[i].id))
            return true;
    }
    return false;
}

static bool several_there(void)
{
    for (uint32_t i = rd.first; i < rd_listed; i++) {
        if (rd_list[i].kind == FOUND_SEVERAL)
            return true;
    }
    return false;
}

/* the reader has no more cards to show */
static void reader_done(void)
{
    if (blank_there()) {
        rd.nsc_done = rd.nsc_first = true;
        rd.nsc_again = false;
        nsc_listen_begin(plat_millis(), NSC_BLANK_MS);
        rd.step = S_NSC;
        return;
    }
    uint32_t n = rd_listed - rd.first;

    if (!rd.detect && n == 1 && rd_list[rd.first].kind == FOUND_CARD) {
        rd_wanted = rd_list[rd.first];
        rd.step = S_PICK;
        return;
    }
    if (!rd.detect && n)
        rd.detect = true; /* several: they are listed, none is picked */
    rd.typing = rd.first;
    rd.typed = false;
    rd.step = S_TYPE;
}

/* one entry of the list after the other that may be an Ultralight or NTAG */
static void type_step(uint32_t now)
{
    while (rd.typing < rd_listed && (rd_list[rd.typing].kind != FOUND_CARD || !ntag_like(&rd_list[rd.typing].id)))
        rd.typing++;
    if (rd.typing >= rd_listed) {
        fm_power(rd.reader, false);
        next_in_round();
        return;
    }
    if (!rd.typed) {
        ntag_identify(&rd_ntag, rd.reader, &rd_list[rd.typing].id);
        rd.typed = true;
    }
    mfc_result_t r = ntag_step(&rd_ntag, NULL, now);
    if (r == MFC_MORE)
        return;
    if (r == MFC_DONE)
        rd_list[rd.typing].nt = (uint8_t)(rd_ntag.type + 1u);
    rd.typing++;
    rd.typed = false;
}

/* after the two readers and before 125 kHz, so that no Mifare card waits for it. Not where a
 * card answered on the back. */
static bool nsc_due(void)
{
    if (rd.nsc_done || rd.round < FM_READERS || rd.missing[0])
        return false;
    if (rd.chosen)
        return rd_wanted.kind == FOUND_NSC;
    if ((rd.where != WHERE_ALL && rd.where != WHERE_BACK) || (!rd.detect && rd_listed))
        return false;
    for (uint32_t i = 0; i < rd_listed; i++) {
        if (!rd_list[i].side && (rd_list[i].kind == FOUND_CARD || rd_list[i].kind == FOUND_SEVERAL))
            return false;
    }
    return rd_listed < READ_FOUND_MAX;
}

/* ISO 14443-B: once, after both readers brought no Type A card */
static bool b_due(void)
{
    if (rd.b_done || rd.round < FM_READERS)
        return false;
    if (rd.chosen)
        return rd_wanted.kind == FOUND_14443B;
    return rd.where != WHERE_LF && !rd_listed;
}

/* the first reader from r on that is to be asked; false: none */
static bool b_begin(uint32_t now, uint32_t r)
{
    while (r < FM_READERS && (rd.missing[r] || (rd.chosen ? r != rd_wanted.side : !in_where(r))))
        r++;
    if (r >= FM_READERS)
        return false;
    rd.reader = r;
    fm_power(r, false);
    rd.t = now;
    rd.step = S_B_LOW;
    return true;
}

/* this reader is done: the other one, and then on with the pass */
static void b_next(uint32_t now)
{
    fm_power(rd.reader, false);
    if (b_begin(now, rd.reader + 1u))
        return;
    if (rd_listed)
        rd.nsc_done = true; /* the first kind that answers wins */
    if (rd.chosen)
        rd_finish(END_NOT_FOUND);
    else
        rd.step = S_NEXT;
}

/* what answered on this reader; the PUPI of a chosen one is not compared: it may be random */
static void b_found(uint32_t now)
{
    const iso_b_t *b = &rd_b[rd.reader];

    if (rd.detect) {
        read_found_t *f = rd_add(FOUND_14443B);
        f->id.uid_len = ISO_B_PUPI;
        memcpy(f->id.uid, b->atqb + 1, ISO_B_PUPI);
        b_next(now);
        return;
    }
    rd_new_card(CARD_14443B);
    memcard_writable()->b = *b;
    memcard_writable()->side = (uint8_t)rd.reader;
    memcard_writable()->id.uid_len = ISO_B_PUPI;
    memcpy(memcard_writable()->id.uid, b->atqb + 1, ISO_B_PUPI);
    rd_finish(END_CARD);
}

/* one exchange a step */
static void b_step(uint32_t now)
{
    iso_b_t *b = &rd_b[rd.reader];

    switch (rd.step) {
    case S_B_LOW:
        if (now - rd.t >= B_LOW_MS) {
            fm_power(rd.reader, true);
            rd.t = now;
            rd.step = S_B_BOOT;
        }
        break;
    case S_B_BOOT:
        if (now - rd.t >= FM_BOOT_MS) {
            fm_config_b(rd.reader);
            rd.t = now;
            rd.step = S_B_REQUEST;
        }
        break;
    case S_B_REQUEST:
        if (now - rd.t < B_FIELD_MS)
            break;
        memset(b, 0, sizeof *b);
        if (iso_b_request(rd.reader, b->atqb))
            rd.step = S_B_ATTRIB;
        else
            b_next(now);
        break;
    case S_B_ATTRIB:
        if (iso_b_attrib(rd.reader, b->atqb))
            rd.step = S_B_NUMBER;
        else
            b_found(now);
        break;
    default:
        b->has_number = iso_b_number(rd.reader, b->number);
        if (!b->has_number)
            memset(b->number, 0, sizeof b->number);
        b_found(now);
    }
}

static void nsc_step(uint32_t now)
{
    uint8_t id[NSC_ID];
    nsc_result_t r = nsc_listen_step(now, id);

    if (r == NSC_BUSY)
        return;
    /* an NSC card's signal can pass for colliding cards: a second chance before that is said */
    if (rd.nsc_first && r == NSC_NOTHING && !rd.nsc_again && several_there()) {
        rd.nsc_again = true;
        nsc_listen_begin(now, NSC_BLANK_MS);
        return;
    }
    if (rd.nsc_first) {
        rd.nsc_first = false;
        if (r != NSC_CARD) { /* the card as it answered: the field again */
            rd.resume = true;
            rd.t = now;
            rd.step = S_RF_LOW;
            return;
        }
        rd_listed = rd.first; /* what answered was the written blank */
    }
    if (r == NSC_CARD && rd.detect) {
        rd.reader = 0;
        memcpy(rd_add(FOUND_NSC)->em_id, id, NSC_ID);
    } else if (r == NSC_CARD && (!rd.chosen || !memcmp(id, rd_wanted.em_id, NSC_ID))) {
        rd_new_card(CARD_NSC);
        memcpy(memcard_writable()->em_id, id, NSC_ID);
        rd_finish(END_CARD);
        return;
    }
    if (rd.chosen) {
        rd_finish(END_NOT_FOUND);
    } else if (r == NSC_CARD) { /* the back is done; the listening left the reader off */
        next_in_round();
    } else {
        rd.step = S_NEXT;
    }
}

static void find_step(void)
{
    switch (iso_find_step(&find)) {
    case ISO_CARD: {
        for (uint32_t i = rd.first; i < rd_listed; i++) { /* it did not halt */
            if (rd_list[i].id.uid_len == find.id.uid_len && !memcmp(rd_list[i].id.uid, find.id.uid, find.id.uid_len)) {
                reader_done();
                return;
            }
        }
        rd_add(FOUND_CARD)->id = find.id;
        if (rd_listed >= READ_FOUND_MAX || rd_listed - rd.first >= READ_FOUND_MAX) {
            reader_done();
            return;
        }
        iso_halt(rd.reader);
        iso_find_begin(&find, rd.reader, false);
        break;
    }
    case ISO_MANY:
        rd_add(FOUND_SEVERAL);
        reader_done();
        break;
    case ISO_NONE:
        reader_done();
        break;
    default:
        break;
    }
}

void rd_search_step(uint32_t now)
{
    uint32_t khz = rd.round >= FM_READERS && rd.round < ROUNDS ? rd_khz_of(rd.round) : 125;

    switch (rd.step) {
    case S_NEXT:
        while (!rd.chosen && rd.round < ROUNDS && (!in_where(rd.round) || (rd.round < FM_READERS && rd.missing[rd.round])))
            rd.round++;
        if (b_due()) {
            rd.b_done = true;
            if (b_begin(now, 0))
                break;
            if (rd.chosen) { /* its reader has gone */
                rd_finish(END_NOT_FOUND);
                break;
            }
        }
        if (rd_felica_due()) {
            rd_felica_begin(now);
            break;
        }
        if (nsc_due()) {
            rd.nsc_done = true;
            nsc_listen_begin(now, NSC_LISTEN_MS);
            rd.step = S_NSC;
        } else if (rd.round >= ROUNDS || (!rd.detect && !rd.chosen && rd_listed)) {
            rd_pass_over();
        } else if (rd.round < FM_READERS) {
            if (!rd.chosen && rd_listed >= READ_FOUND_MAX) {
                rd.round++;
                break;
            }
            rd.reader = rd.round;
            rd.first = rd_listed;
            fm_power(rd.reader, false);
            rd.t = now;
            rd.step = S_RF_LOW;
        } else {
            rd.step = S_LF_OFF;
        }
        break;
    case S_RF_LOW:
        if (now - rd.t >= FM_RESET_MS) {
            fm_power(rd.reader, true);
            rd.t = now;
            rd.step = S_RF_BOOT;
        }
        break;
    case S_RF_BOOT: {
        fm_boot_t b = fm_boot_step(rd.reader, now, rd.t, rd.reader ? NULL : &rd_back_version);
        if (b == FM_UP) {
            fm_config(rd.reader);
            rd.t = now;
            rd.step = S_RF_FIELD;
        } else if (b == FM_ABSENT) {
            rd.missing[rd.reader] = true;
            rd.resume = rd.nsc_first = rd.nsc_again = false;
            rd_listed = rd.first; /* seen before the listening: the pass goes on without them */
            fm_power(rd.reader, false);
            next_in_round();
        }
        break;
    }
    case S_RF_FIELD:
        if (now - rd.t < FM_FIELD_MS)
            break;
        if (rd.resume) {
            rd.resume = false;
            reader_done();
        } else if (rd.chosen) {
            rd.step = S_PICK;
        } else {
            iso_find_begin(&find, rd.reader, true);
            rd.step = S_FIND;
        }
        break;
    case S_FIND:
        find_step();
        break;
    case S_NSC:
        nsc_step(now);
        break;
    case S_B_LOW:
    case S_B_BOOT:
    case S_B_REQUEST:
    case S_B_ATTRIB:
    case S_B_NUMBER:
        b_step(now);
        break;
    case S_TYPE:
        type_step(now);
        break;
    case S_F_LOW:
    case S_F_BOOT:
    case S_F_FIELD:
        rd_felica_step(now);
        break;
    case S_PICK:
        rd.reader = rd_wanted.side;
        if (iso_reselect(rd.reader, &rd_wanted.id))
            card_begin(&rd_wanted.id);
        else
            rd_finish(END_NOT_FOUND);
        break;
    case S_LF_OFF:
        if (now - rd.lf_off_at >= LF_GAP_MS) {
            rd_carrier_on(khz);
            rd.t = now;
            rd.step = S_LF_SETTLE;
        }
        break;
    case S_ASK:
    case S_ANSWER:
        rd_ask_step(now);
        break;
    case S_LF_SETTLE:
        lf_drain_all();
        if (now - rd.t >= LF_SETTLE_MS) {
            if (khz == LF_FDXB_KHZ) {
                fdxb_init(&rd_lfm.fdx);
            } else {
                em4100_init(&rd_lfm.at.em, khz);
                hid_init(&rd_lfm.at.hid);
                lfid_init(&rd_lfm.at.id);
            }
            rd_sg.n = 0;
            lf_rhythm_init(&rd_rhythm);
            t55_rx_id(&rd_t55);
            rd.numbered = rd.spoke = false;
            rd.t = now;
            rd.step = S_LF_LISTEN;
        }
        break;
    default: {
        heard_t what = rd_heard(khz);
        if (what == HEARD_EM) {
            if (rd.detect && khz == 125)
                rd_pass_over();
            else
                next_in_round();
        } else if (what != HEARD_NONE) {
            break; /* the pass is over */
        } else if (!rd_cands && (khz == 125 || rd.chosen)) { /* the first look for it */
            /* a long SID or GID takes more than two passes */
            bool more = khz == 125 && !rd_sg.n && now - rd.t < LF_LISTEN_MS + LF_MORE_MS && lfid_more(&rd_lfm.at.id);
            if (now - rd.t >= LF_LISTEN_MS && !more && !rd_heard_rhythm(now, khz))
                next_in_round();
        } else if (now - rd.t >= (LF_FIND + khz - 1) / khz) {
            next_in_round();
        }
    }
    }
}

/* field off and on, so that a card woken by the backdoor is an ordinary one again */
static void cycle_step(uint32_t now)
{
    if (rd.cycle == 1 && now - rd.t >= FM_RESET_MS) {
        fm_power(memcard_writable()->side, true);
    } else if (rd.cycle == 2 && now - rd.t >= FM_BOOT_MS) {
        fm_config(memcard_writable()->side);
    } else if (rd.cycle != 3 || now - rd.t < FM_FIELD_MS) {
        return;
    }
    rd.t = now;
    rd.cycle = rd.cycle < 3 ? (uint8_t)(rd.cycle + 1) : 0;
}

void rd_card_step(uint32_t now)
{
    if (rd.cycle) {
        cycle_step(now);
        return;
    }
    if (rd.lost && now - rd.retry_at < RETRY_MS)
        return;
    card_kind_t kind = memcard_writable()->kind;
    mfc_result_t r = kind == CARD_ULTRALIGHT ? ntag_step(&rd_ntag, memcard_writable(), now)
                     : kind == CARD_FELICA   ? rd_felica_card()
                                             : mfc_step(&rd_mfc, memcard_writable());

    if (r == MFC_UNSUPPORTED && memcard_writable()->kind == CARD_ULTRALIGHT) { /* a copy with a wrong SAK, say */
        memcard_writable()->kind = CARD_UNTYPED;
        memset(&memcard_writable()->nt, 0, sizeof memcard_writable()->nt);
        mfc_begin(&rd_mfc, memcard_writable());
        return;
    }
    switch (r) {
    case MFC_CYCLE:
        fm_power(memcard_writable()->side, false);
        rd.t = now;
        rd.cycle = 1;
        break;
    case MFC_GONE:
        if (!rd.lost) {
            rd.lost = true;
            rd.lost_at = now;
        }
        rd.retry_at = now;
        if (now - rd.lost_at >= READ_REMOVED_MS) {
            rd.removed = true;
            rd_finish(END_CARD);
        }
        break;
    case MFC_UNSUPPORTED:
        memcard_writable()->kind = CARD_OTHER;
        rd_finish(END_CARD);
        break;
    case MFC_DONE:
        rd_finish(END_CARD);
        break;
    default:
        rd.lost = false;
    }
}

/* SPDX-License-Identifier: MIT */
/* At 125 to 500 kHz: what was heard, and asking a T5577. */
#include "reading_int.h"

#include <string.h>

#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "lf_rhythm.h"
#include "plat.h"
#include "t5577.h"

/* edges to the decoders of this carrier; what one of them accepted, in got */
static heard_t listen(uint32_t khz)
{
    lf_drain_t d;
    uint16_t e;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (khz == LF_FDXB_KHZ) {
            if (fdxb_edge(&rd_lfm.fdx, e & ~LF_HIGH, &rd_got.data, &rd_got.app))
                return HEARD_FDXB;
            continue;
        }
        if (khz == 125) {
            uint32_t word;
            lf_rhythm_edge(&rd_rhythm, e & ~LF_HIGH);
            /* a tag that says this by itself has not been asked */
            rd.spoke |= t55_rx_edge(&rd_t55, e, &word);
            if (hid_edge(&rd_lfm.at.hid, e, &rd_got.data))
                return HEARD_HID;
            /* only told if the tag is no number and no T5577 that answers */
            if (!rd_sg.n)
                lfid_edge(&rd_lfm.at.id, e, &rd_sg);
        }
        if (em4100_edge(&rd_lfm.at.em, e & ~LF_HIGH, rd_got.id, &rd_got.periods))
            return HEARD_EM;
    }
    return HEARD_NONE;
}

/* a HID or FDX-B tag as an entry of the list */
static read_found_t entry_of(heard_t what, uint32_t khz)
{
    read_found_t f = {0};

    f.khz = (uint16_t)khz;
    if (what == HEARD_HID) {
        f.kind = FOUND_HID;
        f.id.uid_len = 6;
        for (uint32_t i = 0; i < 6; i++)
            f.id.uid[i] = (uint8_t)(rd_got.data >> (8 * (5 - i)));
    } else {
        f.kind = FOUND_FDXB;
        f.id.uid_len = 8;
        for (uint32_t i = 0; i < 8; i++)
            f.id.uid[i] = (uint8_t)(rd_got.data >> (8 * i));
        for (uint32_t i = 0; i < 3; i++)
            f.em_id[i] = (uint8_t)(rd_got.app >> (8 * i));
    }
    return f;
}

/* to the list, or into memory; HEARD_NONE: not yet, or another tag than the one wanted.
 * A HID or FDX-B tag ends the pass here. */
heard_t rd_heard(uint32_t khz)
{
    heard_t what = listen(khz);

    if (what == HEARD_NONE)
        return what;
    rd.numbered = true;
    if (what == HEARD_EM) {
        if (rd.detect && khz == 125) { /* made for it or close: nothing else is looked at */
            rd_em_entry(rd_got.id, khz, rd_got.periods);
            return what;
        }
        return rd_note(khz, rd_got.id, rd_got.periods) ? what : HEARD_NONE;
    }
    read_found_t f = entry_of(what, khz);
    if (rd.chosen && (f.kind != rd_wanted.kind || memcmp(f.id.uid, rd_wanted.id.uid, f.id.uid_len) ||
                     memcmp(f.em_id, rd_wanted.em_id, EM4100_ID)))
        return HEARD_NONE;
    if (rd.detect) {
        if (rd_listed < READ_FOUND_MAX)
            *rd_add((found_kind_t)f.kind) = f;
        rd_pass_over();
    } else {
        rd_new_card(what == HEARD_HID ? CARD_HID : CARD_FDXB);
        memcard_writable()->khz = (uint16_t)khz;
        if (what == HEARD_HID)
            memcard_writable()->hid = rd_got.data;
        else
            card_fdxb_take(memcard_writable(), rd_got.data, rd_got.app);
        rd_cands = 0;
        rd_finish(END_CARD);
    }
    return what;
}

/* a tag that sends SID or GID and does not answer as a T5577 */
static void tell_id(void)
{
    uint32_t n = 4u * rd_sg.n;
    read_found_t f = {0};

    f.kind = rd_sg.mark ? FOUND_SID : FOUND_GID;
    f.khz = 125;
    f.periods = rd_sg.periods;
    f.id.uid_len = (uint8_t)(n < ISO_UID_MAX ? n : ISO_UID_MAX);
    for (uint32_t i = 0; i < f.id.uid_len; i++)
        f.id.uid[i] = (uint8_t)(rd_sg.w[i / 4] >> (24 - 8 * (i % 4)));
    if (rd.chosen && (f.kind != rd_wanted.kind || memcmp(f.id.uid, rd_wanted.id.uid, f.id.uid_len))) {
        rd_finish(END_NOT_FOUND);
    } else if (rd.detect) {
        if (rd_listed < READ_FOUND_MAX) {
            read_found_t *to = rd_add((found_kind_t)f.kind);
            *to = f;
        }
        rd_pass_over();
    } else {
        rd_new_card(rd_sg.mark ? CARD_SID : CARD_GID);
        lfid_card(memcard_writable(), &rd_sg);
        rd_cands = 0;
        rd_finish(END_CARD);
    }
}

void rd_tell_rhythm(void)
{
    bool blank = rd_ask.rhythm == RHYTHM_BLANK;

    if (rd_sg.n && !(rd.chosen && rd_wanted.kind == FOUND_T5577)) {
        tell_id();
    } else if (rd.chosen && (rd_wanted.kind == FOUND_T5577 || rd_wanted.kind == FOUND_SID || rd_wanted.kind == FOUND_GID)) {
        rd_finish(END_NOT_FOUND);
    } else if (!rd.detect) {
        rd_finish(blank ? END_BLANK : END_UNKNOWN);
    } else {
        if (rd_listed < READ_FOUND_MAX) {
            read_found_t *f = rd_add(blank ? FOUND_BLANK : FOUND_UNKNOWN);
            f->side = 0;
            f->khz = 125;
        }
        rd_pass_over();
    }
}

/* the listening time is over without a number: is there a tag all the same? */
bool rd_heard_rhythm(uint32_t now, uint32_t khz)
{
    /* a number wins, also one that was not the number wanted */
    if (khz != 125 || rd.numbered ||
        (rd.chosen && (rd_wanted.kind == FOUND_EM4100 || rd_wanted.kind == FOUND_HID || rd_wanted.kind == FOUND_FDXB)))
        return false;
    rd_ask.rhythm = lf_rhythm_found(&rd_rhythm);
    if (rd_ask.rhythm == RHYTHM_NONE && !rd_sg.n)
        return false;
    if (rd.spoke) {
        rd_tell_rhythm();
    } else {
        rd_ask.word = rd_ask.tries = 0;
        rd_ask.known = 0;
        rd_ask.said = rd_t55.said;
        rd_ask.has_said = rd_t55.has_said;
        rd_ask.said_terminator = rd_t55.said_terminator;
        rd_ask.again = false;
        rd_ask.from = now;
        rd.step = S_ASK;
    }
    return true;
}

/* ---- asking a T5577 ---- */

static uint32_t page_of(uint32_t word)
{
    return word < T55_PAGE0;
}

static uint32_t block_of(uint32_t word)
{
    return word < T55_PAGE0 ? word + 1 : word - T55_PAGE0;
}

bool rd_window_over(uint32_t now)
{
    return now - rd.t >= T55_WINDOW_MS + (t55_rx_coming(&rd_t55) ? T55_LATE_MS : 0);
}

static void keep_raw(uint16_t e)
{
    hts_heard_t *h = &rd_lfm.hts.heard[0];

    if (!h->edges)
        h->first = e & ~LF_HIGH;
    else if (h->edges <= HTS_RAW)
        h->raw[h->edges - 1] = e;
    h->edges++;
}

/* drains the edges; true with the word when one is complete */
bool rd_answered(uint32_t *word)
{
    lf_drain_t d;
    uint16_t e;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (e && !rd_one.edge_us)
            rd_one.edge_us = e & ~LF_HIGH;
        if (rd_ask.raw && rd.step == B_ANSWER)
            keep_raw(e);
        if (t55_rx_edge(&rd_t55, e, word) && !rd_t55.untimed)
            return true;
    }
    return false;
}

void rd_t55_memory(void)
{
    rd_new_card(CARD_T5577);
    memcard_writable()->khz = 125;
    memcard_writable()->periods = (uint16_t)(rd_ask.ref.half / 4);
    memcpy(memcard_writable()->t55, rd_lfm.t55, sizeof memcard_writable()->t55);
    memcard_writable()->t55_known = rd_ask.known | (rd_ask.ref.terminator ? T55_TERMINATOR : 0);
    rd_finish(END_CARD);
}

/* the production word came */
static void is_t55(void)
{
    uint32_t w = rd_lfm.t55[0];
    uint8_t id[4] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w};

    if (rd.chosen && rd_wanted.kind == FOUND_T5577 && memcmp(id, rd_wanted.id.uid, sizeof id)) {
        rd_finish(END_NOT_FOUND);
    } else if (rd.detect) {
        if (rd_listed < READ_FOUND_MAX) {
            read_found_t *f = rd_add(FOUND_T5577);
            f->side = 0;
            f->khz = 125;
            f->periods = (uint16_t)(rd_ask.ref.half / 4);
            memcpy(f->id.uid, id, sizeof id);
        }
        rd_pass_over();
    } else {
        rd_ask.word = 1;
        rd_ask.tries = 0;
        rd_ask.from = plat_millis();
        rd.step = S_ASK;
    }
}

void rd_ask_step(uint32_t now)
{
    uint32_t word;

    if (rd.step == S_ASK) {
        if (rd_ask.word)
            t55_rx_block(&rd_t55, &rd_ask.ref);
        else
            t55_rx_id(&rd_t55);
        if (!plat_lf_read(page_of(rd_ask.word), block_of(rd_ask.word))) {
            rd_tell_rhythm();
            return;
        }
        rd.t = now;
        rd.step = S_ANSWER;
        return;
    }
    bool rd_got = rd_answered(&word);
    /* It may be what the tag sends anyway, the question unheard: only twice the same counts.
     * With marks that takes a tag that sends one block by itself. */
    bool own = rd_got && rd_ask.word && rd_ask.has_said &&
               (rd_ask.ref.terminator ? rd_ask.said_terminator && word == rd_ask.said : word && t55_same(word, rd_ask.said));
    if (own && !(rd_ask.again && rd_lfm.t55[rd_ask.word] == word)) {
        rd_lfm.t55[rd_ask.word] = word;
        if (!rd_ask.again) { /* a second answer that differs leaves it unknown */
            rd_ask.again = true;
            rd.step = S_ASK;
            return;
        }
    } else if (rd_got) {
        rd_lfm.t55[rd_ask.word] = word;
        /* a word behind a mark is an answer. Without: a tag that missed the question goes on with
         * what it sends, zeros on a blank one, and no lot and no settings are all zeros */
        if (rd_ask.ref.terminator || word || (rd_ask.word != 1 && rd_ask.word != T55_PAGE0))
            rd_ask.known |= (uint16_t)(1u << rd_ask.word);
    } else if (!rd_window_over(now)) {
        return;
    } else if (++rd_ask.tries < (rd_ask.word ? 2u : 3u)) {
        rd.step = S_ASK;
        return;
    } else if (!rd_ask.word) {
        rd_tell_rhythm();
        return;
    }
    if (!rd_ask.word) {
        rd_ask.ref = rd_t55.ref;
        is_t55();
    } else if (++rd_ask.word < T55_WORDS) {
        rd_ask.tries = 0;
        rd_ask.again = false;
        rd.step = S_ASK;
    } else {
        rd_t55_memory();
    }
}

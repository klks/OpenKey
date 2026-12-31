/* SPDX-License-Identifier: MIT */
/* docs/READ.md, docs/CARD.md. A pass: back, front, 134.2, 125 to 500 kHz, one field at a time, once. */
#include "reading.h"

#include <stdio.h>
#include <string.h>

#include "em4305.h"
#include "freq_hw.h"
#include "hitags.h"
#include "id82.h"
#include "keymem.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "lf_rhythm.h"
#include "mfc.h"
#include "nsc.h"
#include "ntag.h"
#include "pcraw.h"
#include "plat.h"
#include "sound.h"
#include "t5577.h"
#include "text.h"
#include "write.h"
#include "reading_int.h"

rd_t rd;
iso_b_t rd_b[FM_READERS];
mfc_t rd_mfc;
ntag_t rd_ntag;
rd_lfm_t rd_lfm;
rd_got_t rd_got;
lf_rhythm_t rd_rhythm;
lfid_found_t rd_sg;
t55_rx_t rd_t55;
rd_ask_t rd_ask;
read_block_t rd_one;
uint32_t rd_cands;
bool rd_em_adc;
bool rd_card_mode;
read_found_t rd_list[READ_FOUND_MAX], rd_wanted;
uint32_t rd_listed;

/* the one place told how a pass ended, with the fields off: for the sound */
static void pass_ended(read_result_t how)
{
    if (how != RESULT_CANCELLED)
        sound_play(how == RESULT_GOOD ? SOUND_GOOD : SOUND_BAD);
}

void rd_carrier_off(uint32_t now)
{
    if (rd.lf_on) {
        plat_lf_off();
        rd.lf_on = false;
        rd.lf_off_at = now;
    }
}

void rd_carrier_on(uint32_t khz)
{
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
    plat_lf_on(khz);
    rd.lf_on = true;
}

void rd_all_off(void)
{
    if (rd_card_mode) {
        plat_sim_stop();
        rd_card_mode = false;
    }
    if (rd_em_adc) {
        freq_hw_adc(false);
        rd_em_adc = false;
    }
    nsc_listen_abort();
    rd_carrier_off(plat_millis());
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
}

void rd_finish(read_end_t end)
{
    rd_all_off();
    if (rd.step == S_CARD)
        keymem_note(memcard_writable()); /* also of a card that left, or a pass cut short */
    rd.step = S_IDLE;
    rd.lost = false;
    rd.end = (uint8_t)end;
    pass_ended(end == END_CANCELLED                      ? RESULT_CANCELLED
               : end == END_CARD && !rd.removed            ? RESULT_GOOD
               : end == END_FOUND                         ? RESULT_GOOD
                                                          : RESULT_BAD);
}

void reading_stop(void)
{
    write_drop(); /* whatever else starts */
    pcraw_stop();
    if (!write_busy()) { /* else they are the writer's */
        iso_lock_close();
        t55_lock_close();
        em4305_lock_close();
        id82_lock_close();
        hts_lock_close();
    }
    if (rd.step == S_IDLE)
        return;
    if (rd.step == S_CARD)
        rd.partial = true;
    if (rd.step >= T_LOW) {
        rd.ok = false;
        rd_all_off();
        rd.step = S_IDLE;
        return;
    }
    rd_finish(END_CANCELLED);
}

void reading_cancel(void)
{
    if (reading_active())
        reading_stop();
}

void reading_init(void)
{
    memcard_clear();
    memset(&rd, 0, sizeof rd);
    ntag_init();
    rd_listed = 0;
    rd.lf_off_at = plat_millis();
    rd_all_off();
}

static void begin(uint32_t now)
{
    reading_stop();
    rd.step = S_NEXT;
    rd.started = now;
    rd.round = 0;
    rd.end = END_NONE;
    rd.missing[0] = rd.missing[1] = false;
    rd.chosen = false;
    rd.nsc_done = rd.nsc_first = rd.nsc_again = false;
    rd.resume = false;
    rd.b_done = rd.f_done = false;
    rd_cands = 0;
    rd.ranging = false;
}

void reading_detect(uint32_t now, read_where_t where)
{
    begin(now);
    rd.where = (uint8_t)where;
    rd.detect = true;
    rd_listed = 0;
}

void reading_read(uint32_t now, read_where_t where)
{
    begin(now);
    rd.where = (uint8_t)where;
    rd.detect = false;
    rd_listed = 0;
}

bool reading_read_found(uint32_t now, uint32_t i)
{
    if (i >= rd_listed || rd_list[i].kind == FOUND_SEVERAL)
        return false;
    begin(now);
    rd_wanted = rd_list[i];
    rd.chosen = true;
    rd.detect = false;
    if (rd_wanted.kind == FOUND_CARD) {
        rd.round = rd_wanted.side;
    } else if (rd_wanted.kind == FOUND_NSC || rd_wanted.kind == FOUND_14443B || rd_wanted.kind == FOUND_FELICA) {
        rd.round = FM_READERS;
    } else {
        rd.round = FM_READERS;
        while (rd.round + 1 < ROUNDS && rd_khz_of(rd.round) != rd_wanted.khz)
            rd.round++;
    }
    return true;
}

void reading_step(uint32_t now)
{
    if (rd.step == S_IDLE)
        return;
    if (rd.step < S_CARD) {
        bool asking = rd.step == S_ASK || rd.step == S_ANSWER;
        if (asking && rd_ask.word) { /* the blocks of a T5577 have their own time */
            if (now - rd_ask.from >= T55_READ_MS)
                rd_t55_memory();
            else
                rd_search_step(now);
        } else if (now - rd.started < READ_PASS_MS) {
            rd_search_step(now);
        } else if (asking) {
            rd_tell_rhythm();
        } else {
            rd_pass_over();
        }
    } else if (rd.step == S_CARD) {
        rd_card_step(now);
    } else {
        rd_check_step(now);
    }
}

bool reading_active(void)
{
    return rd.step != S_IDLE && rd.step <= S_CARD;
}

read_state_t reading_state(void)
{
    if (reading_active())
        return rd.step == S_CARD ? READ_READING : READ_SEARCHING;
    if (memcard_writable()->kind == CARD_NONE)
        return READ_NONE;
    return rd.removed ? READ_REMOVED : READ_DONE;
}

read_end_t reading_end(void)
{
    return (read_end_t)rd.end;
}

bool reading_detecting(void)
{
    return rd.detect;
}

uint32_t reading_found_count(void)
{
    return rd_listed;
}

const read_found_t *reading_found(uint32_t i)
{
    return i < rd_listed ? &rd_list[i] : NULL;
}

/* by SAK and ATQA only; a read may say otherwise */
static const char *type_of(const iso_id_t *id)
{
    const char *bare = card_bare_name(id);

    if (bare && !(card_cpu_bit(id) && (id->sak & 0x08)))
        return bare;
    if (card_cpu_bit(id))
        return id->sak & 0x10 ? T("Mifare 4K + CPU") : T("Mifare 1K + CPU");
    switch (id->sak) {
    case 0x08:
        return T("Mifare 1K");
    case 0x18:
        return T("Mifare 4K");
    case 0x09:
        return T("Mifare Mini");
    case 0x10:
    case 0x11:
        return T("Mifare Plus");
    case 0x00:
        return id->atqa[0] == 0x44 ? T("Ultralight") : NULL;
    default:
        return NULL;
    }
}

void reading_describe(const read_found_t *f, char *type, size_t size, char id[2 * ISO_UID_MAX + 1])
{
    id[0] = 0;
    if (f->kind == FOUND_SEVERAL) {
        ok_snprintf(type, size, T("Several cards"));
    } else if (f->kind == FOUND_BLANK) {
        ok_snprintf(type, size, T("125 kHz blank?"));
    } else if (f->kind == FOUND_T5577) {
        ok_snprintf(type, size, "T5577");
    } else if (f->kind == FOUND_UNKNOWN) {
        ok_snprintf(type, size, T("125 kHz unknown"));
    } else if (f->kind == FOUND_HID) {
        uint64_t bits = 0;
        for (uint32_t i = 0; i < 6; i++)
            bits = bits << 8 | f->id.uid[i];
        ok_snprintf(type, size, T("HID"));
        if (hid_is_26(bits))
            ok_snprintf(id, 2 * ISO_UID_MAX + 1, "%u,%u", (unsigned)hid_facility(bits), (unsigned)hid_number(bits));
        else
            hid_hex(id, bits);
    } else if (f->kind == FOUND_FDXB) {
        uint64_t data = 0;
        char number[FDXB_DIGITS + 1];
        for (uint32_t i = 0; i < 8; i++)
            data |= (uint64_t)f->id.uid[i] << (8 * i);
        uint32_t country = (uint32_t)(data >> 38) & 0x3FFu;
        card_fdxb_digits(number, data & FDXB_NUMBER_MOST);
        ok_snprintf(type, size, T("FDX-B"));
        ok_snprintf(id, 2 * ISO_UID_MAX + 1, "%03u %s", (unsigned)country, number);
    } else if (f->kind == FOUND_SID || f->kind == FOUND_GID) {
        ok_snprintf(type, size, "%s", lfid_name(f->kind == FOUND_SID ? CARD_SID : CARD_GID));
        card_hex(id, f->id.uid, 4, 0);
        if (f->id.uid_len > 4)
            memcpy(id + 8, "..", 3);
    } else if (f->kind == FOUND_14443B) {
        ok_snprintf(type, size, T("ISO 14443-B"));
        card_hex(id, f->id.uid, f->id.uid_len, 0);
    } else if (f->kind == FOUND_FELICA) {
        ok_snprintf(type, size, "FeliCa");
        card_hex(id, f->id.uid, f->id.uid_len, 0);
    } else if (f->kind == FOUND_NSC) {
        ok_snprintf(type, size, T("NSC"));
        card_hex(id, f->em_id, EM4100_ID, 0);
    } else if (f->kind == FOUND_EM4100) {
        ok_snprintf(type, size, "EM4100");
        card_hex(id, f->em_id, EM4100_ID, 0);
    } else {
        const char *name = f->nt ? nt_types[f->nt - 1].brief : type_of(&f->id);
        if (name)
            ok_snprintf(type, size, "%s", name);
        else
            ok_snprintf(type, size, T("SAK %02X"), f->id.sak);
        card_hex(id, f->id.uid, f->id.uid_len, 0);
    }
}

const iso_b_t *reading_found_b(const read_found_t *f)
{
    return &rd_b[f->side];
}

bool reading_partial(void)
{
    return rd.partial;
}

bool reading_lost(void)
{
    return rd.lost;
}

uint32_t reading_percent(void)
{
    if (memcard_writable()->kind == CARD_FELICA)
        return rd_felica_percent();
    return memcard_writable()->kind == CARD_ULTRALIGHT ? ntag_percent(&rd_ntag, memcard_writable()) : mfc_percent(&rd_mfc, memcard_writable());
}

void reading_forget(void)
{
    reading_stop();
    rd.removed = rd.partial = false;
    rd.end = END_NONE;
}

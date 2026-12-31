/* SPDX-License-Identifier: MIT */
/* docs/WRITE.md. One exchange with the blank a step. The plan and the comparison go block by
 * block; the card in memory is only read, and there is no second image of anything.
 * What may be written is named to the lowest layer (iso14443a.h) before the first frame. */
#include "write.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hitags.h"
#include "iso14443a.h"
#include "felica.h"
#include "keylist.h"
#include "memcard.h"
#include "mfc.h"
#include "nsc.h"
#include "plat.h"
#include "reading.h"
#include "screen.h"
#include "settings.h"
#include "lf_id.h"
#include "text.h"
#include "write_int.h"
#include "write_lfx.h"
#include "write_mf.h"

wm_t wm;

write_t wr;

/* ---- what both kinds share ---- */

void write_fields_off(void)
{
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
}

const char *write_why_text(write_why_t code, bool erase)
{
    TEXTS static const char text[WHY_COUNT][2][TEXT_ROW(44)] = {
        [WHY_STOPPED] = {"Stopped. Not finished.", "Stopped. Not finished."},
        [WHY_STOPPED_LOCK] = {"Stopped. M+ lock not finished.", "Stopped. M+ lock not finished."},
        [WHY_NOT_MIFARE] = {"Not a Mifare blank.", "Not erased by this unit."},
        [WHY_CANT_ERASE] = {"This card cannot be erased.", "This card cannot be erased."},
        [WHY_UNREADABLE] = {"The blank cannot be read.", "The card cannot be read."},
        [WHY_ONLY_BLANK] = {"Only the blank, please.", "Only the card, please."},
        [WHY_NO_BLANK] = {"No blank found.", "No card found."},
        [WHY_NO_BLANK_BACK] = {"No blank found on the back.", "No card found on the back."},
        [WHY_GONE] = {"The blank is gone. Nothing written.", "The card is gone. Nothing written."},
        [WHY_TAKEN] = {"The blank was taken away.", "The card was taken away."},
        [WHY_NF_TAKEN] = {"Not finished: the blank was taken away.", "Not finished: the card was taken away."},
        [WHY_NOT_LOOKED] = {"Not the blank looked at. Press WRITE again.", "Not the card looked at. Press OK again."},
        [WHY_NF_NOT_LOOKED] = {"Not finished: not the blank looked at.", "Not finished: not the card looked at."},
        [WHY_NF_REFUSED] = {"Not finished: the blank refused.", "Not finished: the card refused."},
        [WHY_NO_READER] = {"The reader does not answer.", "The reader does not answer."},
    };

    return code > WHY_OTHER && code < WHY_COUNT ? text[code][erase] : NULL;
}

static void end(write_result_t result, write_why_t code, const char *why)
{
    if (wr.erase && wr.state == WRITE_LOOKING && !(why = erase_look_ended(code, why)))
        return; /* the other chip of the card is looked at, or shown */
    iso_lock_close();
    fel_lock_close();
    lfx_abort();
    nsc_listen_abort();
    write_fields_off();
    wr.state = WRITE_DONE;
    wr.result = result;
    wr.why = why;
    wr.code = (uint8_t)code;
    wr.confirm = false;
    if (!wr.magic)
        sound_play(result == WRITE_COMPLETE ? SOUND_GOOD : result == WRITE_DATA_ONLY ? SOUND_ASK : SOUND_BAD);
}

void write_end(write_result_t result, const char *why)
{
    end(result, WHY_OTHER, why);
}

void write_end_for(write_result_t result, write_why_t code)
{
    end(result, code, write_why_text(code, wr.erase));
}

void write_end_stopped(void)
{
    if (wr.why)
        write_end(WRITE_UNFINISHED, wr.why);
    else
        write_end_for(WRITE_UNFINISHED, WHY_STOPPED);
}

bool write_held(void)
{
    if (wr.state != WRITE_WRITING)
        return false;
    if (wr.lf)
        return lfx_held();
    if (wr.nt)
        return write_nt_held();
    if (wr.nsc)
        return write_nsc_held();
    if (wr.fel)
        return write_fel_held();
    /* Mifare writes out of the card in memory: another one there ends it */
    return wr.generation == memcard_generation() && wr.edits == memcard_edits() && wm_held();
}

/* the job ends where it may: LF sees to that itself, HF by write_step() */
static void stop_outside(void)
{
    if (wr.lf)
        wr.stop = true;
    else
        wr.out = true;
}

void write_kill(void)
{
    iso_lock_close();
    fel_lock_close();
    lfx_abort();
    nsc_listen_abort();
    if (wr.state != WRITE_IDLE)
        write_fields_off();
    wr.state = WRITE_IDLE;
}

void write_abort(void)
{
    if (write_held()) {
        stop_outside(); /* after the frame or block, and what belongs to it */
        return;
    }
    write_kill();
}

void write_drop(void)
{
    if (!write_busy())
        write_abort();
}

void write_say(write_line_t line, void *ctx, bool red, const char *fmt, ...)
{
    char s[100];
    va_list ap;

    va_start(ap, fmt);
    ok_vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    line(ctx, s, red);
}

/* of a CPU or SM7 card: UID, check byte of 4, SAK, ATQA, zeros */
static void own_block0(void)
{
    const iso_id_t *id = &mem()->id;
    uint32_t n = id->uid_len;

    memcpy(wm.own0, id->uid, n);
    if (n == 4)
        wm.own0[n++] = (uint8_t)(id->uid[0] ^ id->uid[1] ^ id->uid[2] ^ id->uid[3]);
    wm.own0[n++] = id->sak;
    memcpy(wm.own0 + n, id->atqa, 2);
}

bool write_readers_taken(void)
{
    return reading_active() || reading_checking() || plat_lf_held();
}

const char *write_look(uint32_t now)
{
    if (write_readers_taken() || write_busy())
        return T("busy");
    bool low = mem()->kind == CARD_EM4100 || mem()->kind == CARD_HID || mem()->kind == CARD_FDXB ||
               card_is_t55_content(mem());
    bool uid_only = card_uid_only(mem());
    if (mem()->kind == CARD_14443B)
        return T("An ISO 14443-B card cannot be copied.");
    if (mem()->kind == CARD_FELICA && mem()->fel.ic != FEL_IC_LITE_S)
        return T("Only a FeliCa Lite-S can be copied.");
    bool fel = mem()->kind == CARD_FELICA;
    if (mem()->kind != CARD_CLASSIC && mem()->kind != CARD_ULTRALIGHT && mem()->kind != CARD_NSC && !low && !uid_only && !fel)
        return mem()->kind == CARD_NONE ? T("no card in memory") : T("this card cannot be written yet");
    reading_stop();
    memset(&wr, 0, sizeof wr);
    memset(&wm, 0, sizeof wm);
    wr.state = WRITE_LOOKING;
    wr.generation = memcard_generation();
    wr.edits = memcard_edits();
    wr.lf = low;
    wr.nt = mem()->kind == CARD_ULTRALIGHT;
    wr.nsc = mem()->kind == CARD_NSC;
    wr.fel = fel;
    wm.list = keylist_generation();
    wm_reset_login();
    if (wr.lf) {
        lfx_look(now);
    } else if (wr.nt) {
        write_nt_look(now);
    } else if (wr.nsc) {
        write_nsc_look(now);
    } else if (wr.fel) {
        write_fel_look(now);
    } else {
        wr.uid_only = uid_only;
        wm.mlock = (uint8_t)settings_get(SET_MLOCK);
        if (uid_only)
            own_block0();
        wm.sectors = uid_only ? 1 : mfc_types[mem()->type].sectors;
        wm_look_reader(now, 0);
    }
    return NULL;
}

const char *phone_check(void)
{
    const card_t *c = mem();

    if (c->kind != CARD_CLASSIC)
        return T("Only Mifare Classic goes onto a phone.");
    if (mfc_types[c->type].sectors != 16 || c->id.uid_len != 4)
        return T("Only Classic 1K with a 4-byte UID.");
    for (uint32_t i = 0; i < 64 * 16; i++) {
        if (!card_byte_known(c, i))
            return T("Not all 16 sectors and both keys are known.");
    }
    const uint8_t *d = c->data;
    if ((uint8_t)(d[0] ^ d[1] ^ d[2] ^ d[3]) != d[4] || memcmp(d, c->id.uid, 4))
        return T("Block 0 does not fit the UID.");
    for (uint32_t s = 0; s < 16; s++) {
        uint8_t cond[4];
        if (!mfc_access(d + trailer_of(s) * 16 + 6, cond))
            return T("A trailer has wrong access bits.");
    }
    return NULL;
}

const char *write_look_phone(uint32_t which, uint32_t now)
{
    const char *why = phone_check();

    if (!why)
        why = write_look(now);
    if (!why) {
        wr.phone = (uint8_t)which; /* no step has been taken yet */
        wm.mlock = MLOCK_NONE;     /* a stand-in card is never locked */
    }
    return why;
}

uint32_t write_phone(void)
{
    return wr.phone;
}

bool write_phone_has_keys(void)
{
    static const uint8_t factory[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    for (uint32_t s = 0; wr.phone == PHONE_IMAGE && s < wm.sectors; s++) {
        for (uint32_t slot = 0; slot < 2; slot++) {
            if (wm_has_key(s, slot) && memcmp(wm_key_bytes(wm.key[s][slot], s), factory, 6))
                return true;
        }
    }
    return false;
}

const char *write_magic(uint32_t now)
{
    if (write_readers_taken() || write_busy())
        return T("busy");
    reading_stop();
    memset(&wr, 0, sizeof wr);
    memset(&wm, 0, sizeof wm);
    wr.state = WRITE_LOOKING;
    wr.magic = true;
    wr.generation = memcard_generation();
    wr.edits = memcard_edits();
    wm_reset_login();
    wm_look_reader(now, 0);
    return NULL;
}

const char *write_probe(uint32_t now)
{
    if (write_readers_taken() || write_busy())
        return T("busy");
    reading_stop();
    memset(&wr, 0, sizeof wr);
    wr.state = WRITE_LOOKING;
    wr.generation = memcard_generation();
    wr.edits = memcard_edits();
    wr.nt = true;
    write_nt_probe(now);
    return NULL;
}

const char *write_look_at(uint32_t khz, uint32_t now)
{
    if (!hts_carrier_wait(khz))
        return T("not a carrier: 125, 175, 250, 300, 375 or 500");
    if (mem()->kind != CARD_EM4100)
        return T("only for an EM4100 card");
    const char *why = write_look(now);
    if (!why)
        lfx_look_only(khz, now);
    return why;
}

const char *write_go(uint32_t now, const char *uid)
{
    if (wr.state != WRITE_READY || wr.erase || wr.magic)
        return T("write look first");
    if (uid) {
        const char *want = write_blank_uid();
        size_t i = 0;
        while (want[i] && uid[i] && (uid[i] | 0x20) == (want[i] | 0x20))
            i++;
        if (want[i] || uid[i])
            return T("not the UID of the blank");
    }
    if (wr.generation != memcard_generation() || wr.edits != memcard_edits()) {
        wr.state = WRITE_IDLE;
        return T("the card in memory changed, write look again");
    }
    if (!wr.lf && !wr.nt && !wr.nsc && !wr.fel && wm.list != keylist_generation()) {
        wr.state = WRITE_IDLE;
        return T("the key list changed, write look again");
    }
    if (!plat_usb_power() && screen_battery() != BATTERY_OK)
        return T("the battery is low");
    hts_trace_clear(); /* of the write before */
    wr.out = false;
    if (wr.lf)
        return lfx_go(now);
    if (wr.nt)
        return write_nt_go(now);
    if (wr.nsc)
        return write_nsc_go(now);
    if (wr.fel)
        return write_fel_go(now);
    if (wm_forbidden())
        return T("this blank cannot be written");
    /* a phone cannot be told from the original: always asked */
    if ((wr.phone == PHONE_IMAGE || wm_same_uid()) && !wr.confirm) {
        wr.confirm = true;
        return wr.phone == PHONE_IMAGE ? T("if this is the original card it gets the data from memory back; again to write")
                                       : T("is this the original? again to write");
    }
    write_fields_off();
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    wm.lost = wm.compared = wm.stopped = wm.refused_sector = false;
    wm.block0 = wm_block0_wanted();
    wm_ways();
    wm.stays = wm_same_uid() ? STAY_NOT : (uint8_t)wm_block0_stays();
    wm.fails = 0;
    wm.resume = 0;
    wm.t = wm.lost_at = now;
    wm.step = G_OFF;
    return NULL;
}

const char *write_answer(uint32_t now, const char *uid)
{
    if (wr.state != WRITE_ASKING)
        return T("no question open");
    if (uid) {
        char want[2 * ISO_UID_MAX + 1];
        size_t i = 0;
        card_hex(want, wr.nt ? mem()->id.uid : wm_memory_uid(), wr.nt ? mem()->id.uid_len : wm.id.uid_len, 0);
        while (want[i] && uid[i] && (uid[i] | 0x20) == (want[i] | 0x20))
            i++;
        if (want[i] || uid[i])
            return T("not the UID that would be written");
    }
    if (wr.nt) {
        write_nt_answer(uid != NULL);
        return NULL;
    }
    if (!uid && uid_first()) {
        write_end(WRITE_NONE, T("The UID is kept. Nothing was written."));
        return NULL;
    }
    wr.state = WRITE_WRITING;
    wm.fails = 0;
    wm.selected = wm.lost = false;
    wm_reset_login();
    if (uid_first()) { /* nothing written yet, so nothing to compare first */
        wm.resume = W_BLOCK0;
    } else if (uid) {
        wm.checks = 0;
        wm_precheck_begin();
        wm.resume = wm.step;
    } else {
        wm.block0 = false;
        wm.stays = STAY_CHOSEN;
        wm.resume = W_TCHECK;
    }
    wm.t = now;
    wm.step = G_OFF;
    return NULL;
}

void write_stop(void)
{
    if (wr.state == WRITE_LOOKING || wr.state == WRITE_READY) {
        write_abort();
    } else if (wr.state == WRITE_WRITING) {
        wr.stop = true; /* after the block, or the frame, in work */
    } else if (wr.state == WRITE_ASKING) {
        write_end(WRITE_UNFINISHED, T("Stopped. Not finished."));
    } else {
        wr.state = WRITE_IDLE;
    }
}

void write_step(uint32_t now)
{
    /* the plan is read out of the card in memory as it goes: it must not change under it */
    if (write_busy() && (wr.generation != memcard_generation() || wr.edits != memcard_edits())) {
        static const char changed[] = "The card in memory changed.";
        if (!write_held()) {
            write_end(wr.state == WRITE_LOOKING ? WRITE_NONE : WRITE_UNFINISHED, changed);
            return;
        }
        stop_outside();
        wr.why = changed;
    }
    /* nothing new is started after a stop from outside */
    if (wr.state == WRITE_WRITING && wr.out && !write_held()) {
        write_end_stopped();
        return;
    }
    if (wr.state == WRITE_ASKING) {
        if (now - (wr.nt ? wr.asked_at : wm.t) >= WRITE_ASK_MS)
            write_end(uid_first() ? WRITE_NONE : WRITE_UNFINISHED,
                      uid_first() ? T("No answer about the UID. Nothing was written.")
                                  : T("Not finished: no answer about the UID."));
        return;
    }
    if (wr.state != WRITE_LOOKING && wr.state != WRITE_WRITING)
        return;
    if (wr.lf && wr.erase) {
        erase_lf_step(now);
        return;
    }
    if (wr.lf) {
        lfx_step(now);
        return;
    }
    if (wr.nt) {
        write_nt_step(now);
        return;
    }
    if (wr.nsc) {
        write_nsc_step(now);
        return;
    }
    if (wr.fel) {
        write_fel_step(now);
        return;
    }
    if (wr.state == WRITE_LOOKING) {
        if (wm.step >= G_OFF && wm.step <= G_CONFIG)
            wm_again_step(now);
        else
            wm_look_step(now);
    } else if (wm.step >= S_OFF) {
        wm_after_step(now);
    } else if (wm.step <= G_FIND) {
        wm_go_step(now);
    } else if (wm.step >= C_SECTOR) {
        wm_compare_step(now);
    } else {
        wm_write_part(now);
    }
}

bool write_busy(void)
{
    return wr.state == WRITE_LOOKING || wr.state == WRITE_WRITING || wr.state == WRITE_ASKING;
}

write_state_t write_state(void)
{
    return wr.erase || wr.magic ? WRITE_IDLE : wr.state; /* neither is the page of WRITE */
}

write_result_t write_result(void)
{
    return wr.result;
}

bool write_stopping(void)
{
    return wr.stop || wr.out;
}

bool write_lf(void)
{
    return wr.lf;
}

bool write_confirming(void)
{
    return wr.confirm;
}

bool write_allowed(void)
{
    if (wr.state != WRITE_READY || wr.erase)
        return false;
    return wr.lf || wr.nt || wr.nsc || wr.fel ? !wr.forbidden : !wm_forbidden();
}

uint32_t write_percent(void)
{
    if (wr.lf)
        return lfx_percent();
    if (wr.nt)
        return write_nt_percent();
    if (wr.nsc)
        return write_nsc_percent();
    if (wr.fel)
        return write_fel_percent();
    if (!wm.sectors || wm.compared)
        return 99;
    if (uid_first() && wm.block0) /* block 0 goes first */
        return 0;
    return wm_percent();
}

const char *write_blank_uid(void)
{
    static char s[2 * ISO_UID_MAX + 1];

    s[0] = 0;
    if (wr.erase || wr.magic)
        return s;
    if (wr.lf)
        return write_lf_uid();
    if (wr.nt)
        return write_nt_uid();
    if (wr.nsc)
        return write_nsc_uid();
    if (wr.fel)
        return write_fel_uid();
    if (wr.state != WRITE_IDLE && wm.id.uid_len)
        card_hex(s, wm.id.uid, wm.id.uid_len, 0);
    return s;
}

/* write_lines() of write_mf_plan.c, with the FeliCa write beside it */
void write_page_lines(write_line_t line, void *ctx)
{
    if (!wr.fel || wr.erase || wr.magic) {
        write_lines(line, ctx);
        return;
    }
    switch (wr.state) {
    case WRITE_LOOKING:
        write_say(line, ctx, false, T("Hold the blank to the back."));
        break;
    case WRITE_READY:
        write_fel_lines(line, ctx);
        break;
    case WRITE_WRITING:
        write_say(line, ctx, false, write_stopping() ? T("Stopping...") : T("Writing. Leave the blank."));
        if (write_fel_lost())
            write_say(line, ctx, false, T("Put the blank back."));
        break;
    case WRITE_DONE:
        if (wr.result == WRITE_NONE)
            write_say(line, ctx, false, "%s", wr.why ? wr.why : "");
        else
            write_fel_finish_lines(line, ctx);
        break;
    default:
        break;
    }
}

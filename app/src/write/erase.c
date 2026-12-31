/* SPDX-License-Identifier: MIT */
/* docs/ERASE.md. Nothing here sends a frame: step 1, the lock, the writing and the comparison are
 * WRITE's. Mifare gets its empty blocks from write_mf.h, the 125 kHz side a card lent to
 * memcard() around each call. */
#include "erase.h"

#include <stdio.h>
#include <string.h>

#include "blank.h"
#include "iso14443a.h"
#include "keylist.h"
#include "memcard.h"
#include "mfc.h"
#include "plat.h"
#include "reading.h"
#include "screen.h"
#include "t5577.h"
#include "text.h"
#include "work.h"
#include "write_em.h"
#include "write_int.h"
#include "write_lfx.h"
#include "write_mf.h"

#define SIZE_TRIES       2u          /* a probe unanswered may be a lost answer */

const uint8_t erase_zero[16];
const uint8_t erase_trailer[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x07, 0x80, 0x69,
                                   0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
/* the number of a new K8678, lf_125k.md "EM4100 at 175 to 500 kHz" */
static const uint8_t new_number[EM4100_ID] = {0x00, 0x00, 0x00, 0x21, 0xE6};

/* 125 kHz: 0: looked at as a K8678; 1: it answered as a T5577, looked at again for its blocks */
static uint8_t stage;

/* the chips found; hf_why: the 13.56 MHz one is refused before it could be judged */
static bool have_hf, have_lf, lf_forbidden;
static const char *hf_why;

/* ---- the card lent to the 125 kHz side ---- */

static void lend(void)
{
    card_kind_t kind = stage ? CARD_T5577 : CARD_EM4100;
    bool mine = work_mine(WORK_ERASE);
    card_t *c = work_take(WORK_ERASE);

    if (!mine || c->kind != kind) {
        memset(c, 0, sizeof *c);
        c->kind = kind;
        if (stage) {
            c->periods = 32;
            c->t55[T55_PAGE0] = T55_EMPTY_CONFIG; /* blocks 1..7 stay zero */
            c->t55_known = (uint16_t)(0xFFu << T55_PAGE0 | T55_TERMINATOR);
        } else {
            memcpy(c->em_id, new_number, EM4100_ID);
            c->periods = 64;
            c->khz = 125;
        }
    }
    memcard_lend(c);
}

static void give_back(void)
{
    memcard_lend(NULL);
}

/* with a 13.56 MHz chip found, 125 kHz only: tags of other carriers are refused anyway */
static void lf_look(uint32_t now)
{
    if (have_hf)
        lfx_look_near(now);
    else
        lfx_look(now);
}

void erase_lf_begin(uint32_t now)
{
    write_fields_off();
    wr.lf = true;
    stage = 0;
    lend();
    lf_look(now);
    give_back();
}

void erase_lf_step(uint32_t now)
{
    lend();
    lfx_step(now);
    if (wr.state == WRITE_READY && !stage && write_lf_found() == LFT_T55) {
        stage = 1;
        wr.state = WRITE_LOOKING;
        wr.forbidden = false;
        lend();
        lf_look(now);
    } else if (wr.state == WRITE_READY && have_hf && wr.lf) { /* two chips: 13.56 MHz shown first */
        have_lf = true;
        lf_forbidden = wr.forbidden;
        wr.lf = wr.forbidden = false;
    }
    give_back();
}

const char *erase_look_ended(write_why_t code, const char *why)
{
    if (wr.generation != memcard_generation() || wr.edits != memcard_edits())
        return why;
    if (!wr.lf) {
        /* a chip that answered and is refused; not two cards, nor one taken away */
        if (code != WHY_NOT_MIFARE && code != WHY_CANT_ERASE && code != WHY_UNREADABLE)
            return why;
        have_hf = true;
        hf_why = why;
        iso_lock_close();
        erase_lf_begin(plat_millis());
        return NULL;
    }
    if (!have_hf)
        return why;
    bool lf = code != WHY_NO_BLANK_BACK; /* something is there, refused */
    wr.lf = false;
    if (!lf && hf_why)
        return hf_why; /* as with that chip alone */
    lfx_abort();
    write_fields_off();
    have_lf = lf;
    lf_forbidden = true;
    wr.forbidden = false;
    wr.state = WRITE_READY;
    return NULL;
}

/* ---- Mifare: step 1's two hooks ---- */

/* the size, by what the card has, largest first as in reading */
void erase_size_step(uint32_t now)
{
    bool gen1a = wm.gen1a;

    wm.gen1a = false; /* asked the ordinary way */
    if (wm_ready(now)) {
        if (iso_block_exists(wm.reader, mfc_types[wm.probe].last_block)) {
            wm.type = wm.probe;
            wm.sectors = mfc_types[wm.type].sectors;
            wm.fails = 0;
            wm.step = L_QL88;
        } else if (++wm.fails >= SIZE_TRIES) {
            wm.fails = 0;
            if (++wm.probe >= MFC_TYPES)
                write_end_for(WRITE_NONE, WHY_CANT_ERASE);
        }
        wm.selected = false;
    }
    if (wr.state == WRITE_LOOKING)
        wm.gen1a = gen1a;
}

static bool mplus(void)
{
    return wm.kind == BLANK_MPLUS || wm.kind == BLANK_MPLUS7;
}

/* why the whole card is left alone, NULL: it is not */
static const char *refusal(void)
{
    static const uint8_t unused_fuid[4] = {0xAA, 0x55, 0xC3, 0x96};

    switch (wm.kind) {
    case BLANK_QL88:
        return T("QL88 blank: not erased.");
    case BLANK_HUID:
        return T("HUID blank: not erased.");
    case BLANK_MPLUS:
    case BLANK_MPLUS7:
        if (wm.type != MFC_18) /* an M+ has 18 sectors: nothing past block 71 */
            return T("M+ blank: not erased.");
        break;
    default:
        break;
    }
    if (wm.id.uid_len == 4 && !memcmp(wm.id.uid, unused_fuid, 4))
        return T("Unused FUID blank: not erased.");
    if (wm.type == MFC_2K)
        return T("2K cards are not erased.");
    if (wm.type == MFC_18 && !mplus())
        return T("18-sector cards are not erased.");
    return NULL;
}

static void judge(void)
{
    if (refusal())
        return;
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (!wm_sector_opens(s) || (wm.flag[s] & (F_LOCKED | F_SHUT)) || wm_keep_access(s))
            set_bit(wm.skip, s, true);
    }
}

void erase_hf_ready(void)
{
    judge();
    have_hf = true;
    iso_lock_close();
    erase_lf_begin(plat_millis());
}

static bool anything_to_erase(void)
{
    for (uint32_t b = 1; b <= mfc_types[wm.type].last_block; b++) {
        if (target(sector_of(b)) && !bit(wm.equal, b))
            return true;
    }
    return false;
}

static bool nothing_opens(void)
{
    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (target(s))
            return false;
    }
    return true;
}

/* ---- the job ---- */

/* a 125 kHz kind that has a blank state */
static bool lf_erasable(lf_found_t found)
{
    /* stage 0, LFT_OTHER: it may be a T5577 with a password */
    return stage ? found == LFT_T55 : found == LFT_HITAG || found == LFT_EM4305 || found == LFT_OTHER;
}

const char *erase_look(uint32_t now)
{
    if (write_readers_taken() || write_busy())
        return T("busy");
    reading_stop();
    memset(&wr, 0, sizeof wr);
    memset(&wm, 0, sizeof wm);
    wr.erase = true;
    wr.state = WRITE_LOOKING;
    wr.generation = memcard_generation();
    wr.edits = memcard_edits();
    stage = 0;
    have_hf = have_lf = false;
    hf_why = NULL;
    wm.list = keylist_generation();
    wm_reset_login();
    wm_look_reader(now, 0); /* 13.56 MHz first; nothing there: 125 kHz */
    return NULL;
}

write_state_t erase_state(void)
{
    return wr.erase ? wr.state : WRITE_IDLE;
}

const char *erase_uid(void)
{
    static char s[2 * ISO_UID_MAX + 1];

    s[0] = 0;
    if (erase_state() == WRITE_IDLE)
        return s;
    if (wr.lf)
        return write_lf_uid();
    if (wm.id.uid_len)
        card_hex(s, wm.id.uid, wm.id.uid_len, 0);
    return s;
}

bool erase_allowed(void)
{
    if (erase_state() != WRITE_READY)
        return false;
    if (wr.lf)
        return !wr.forbidden && !lfx_far_khz() && lf_erasable(write_lf_found());
    return !hf_why && !refusal() && anything_to_erase();
}

bool erase_two(void)
{
    return erase_state() == WRITE_READY && have_hf && have_lf;
}

bool erase_shows_lf(void)
{
    return erase_state() != WRITE_IDLE && wr.lf;
}

bool erase_show(bool lf)
{
    if (!erase_two())
        return false;
    wr.lf = lf;
    wr.forbidden = lf && lf_forbidden;
    return true;
}

const char *erase_go(uint32_t now, const char *uid)
{
    if (erase_state() != WRITE_READY)
        return T("erase look first");
    if (uid) {
        const char *want = erase_uid();
        size_t i = 0;
        while (want[i] && uid[i] && (uid[i] | 0x20) == (want[i] | 0x20))
            i++;
        if (want[i] || uid[i])
            return T("not the UID of the card");
    }
    if (wr.generation != memcard_generation() || wr.edits != memcard_edits()) {
        wr.state = WRITE_IDLE;
        return T("the card in memory changed, erase look again");
    }
    if (!wr.lf && wm.list != keylist_generation()) {
        wr.state = WRITE_IDLE;
        return T("the key list changed, erase look again");
    }
    if (!plat_usb_power() && screen_battery() != BATTERY_OK)
        return T("the battery is low");
    if (!erase_allowed())
        return T("this card cannot be erased");
    if (wr.lf) {
        lend();
        write_as(false); /* never the ID8265 way: that blank cannot be proven */
        const char *why = lfx_go(now);
        give_back();
        return why;
    }
    write_fields_off();
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = wr.out = false;
    wm.lost = wm.compared = wm.stopped = wm.refused_sector = false;
    wm.block0 = false; /* block 0 is never written */
    wm_ways();
    wm.stays = STAY_NOT;
    wm.fails = 0;
    wm.resume = 0;
    wm.t = wm.lost_at = now;
    wm.step = G_OFF;
    return NULL;
}

uint32_t erase_percent(void)
{
    if (wr.lf)
        return lfx_percent();
    if (wm.compared || !wm.sectors)
        return wm.sectors ? 99 : 0;
    return wm_percent();
}

/* ---- the lines ---- */

/* "Sector 3 stays: no known key." of the sectors the test takes */
static void stay_line(write_line_t line, void *ctx, bool (*test)(uint32_t s), const char *why)
{
    uint8_t map[5] = {0};
    char list[48];
    bool several, any = false;

    for (uint32_t s = 0; s < wm.sectors; s++) {
        if (!target(s) && test(s)) {
            set_bit(map, s, true);
            any = true;
        }
    }
    if (!any)
        return;
    wm_ranges(map, wm.sectors, list, sizeof list, &several);
    write_say(line, ctx, false, "%s %s %s: %s", several ? T("Sectors") : T("Sector"), list, several ? T("stay") : T("stays"), why);
}

static bool t_no_key(uint32_t s) { return !wm_sector_opens(s); }

static bool t_forbid(uint32_t s) { return wm_sector_opens(s); }

static void stay_lines(write_line_t line, void *ctx)
{
    stay_line(line, ctx, t_no_key, T("no known key."));
    stay_line(line, ctx, t_forbid, T("access bits forbid it."));
}

static void mifare_ready(write_line_t line, void *ctx)
{
    const card_t *c = memcard();
    char uid[3 * ISO_UID_MAX + 1];

    card_hex(uid, wm.id.uid, wm.id.uid_len, ' ');
    if (hf_why) {
        write_say(line, ctx, false, T("13.56 MHz, %s"), card_side_name(wm.reader));
        write_say(line, ctx, false, T("UID %s"), uid);
        write_say(line, ctx, true, "%s", hf_why);
        return;
    }
    write_say(line, ctx, false, T("Mifare %s, %s"), mfc_types[wm.type].name, card_side_name(wm.reader));
    if (wm.gen1a || wm.kind == BLANK_GDM)
        write_say(line, ctx, false, "%s", blank_table[wm.kind].name);
    write_say(line, ctx, false, T("UID %s"), uid);
    if (c->kind != CARD_NONE && c->id.uid_len == wm.id.uid_len && !memcmp(c->id.uid, wm.id.uid, wm.id.uid_len))
        write_say(line, ctx, false, T("It is also in memory."));
    if (refusal()) {
        write_say(line, ctx, true, "%s", refusal());
        return;
    }
    stay_lines(line, ctx);
    if (nothing_opens()) {
        write_say(line, ctx, true, T("No sector can be erased."));
    } else if (!anything_to_erase()) {
        write_say(line, ctx, false, T("Already empty. Nothing to erase."));
    } else {
        write_say(line, ctx, false, T("Erased: data to zero,"));
        write_say(line, ctx, false, T("keys FF, access FF078069."));
        write_say(line, ctx, false, T("Stays: block 0 with the UID."));
    }
}

/* why a 125 kHz tag is left alone: one line, ERASE's own */
static const char *lf_refusal(lf_found_t found)
{
    if (lfx_far_khz())
        return found == LFT_HITAG || lfx_unchecked() ? T("K8678 made for another carrier: erase works at 125 kHz only.")
                                  : T("No T5577 or K8678 answered at 125 kHz: not erased.");
    switch (found) {
    case LFT_EM4305:
        return T("This EM4x05 chip is not erased.");
    case LFT_HITAG:
        return T("Its pages 4 and 5 cannot be changed: not erased.");
    case LFT_PASSWORD:
        return T("K8678 password not known: not erased.");
    case LFT_KIND:
        return T("This Hitag tag is not a K8678: not erased.");
    case LFT_UNCLEAR:
        return T("No clear answer. Move it a little and look again.");
    default:
        return T("Not a T5577 or K8678, or it has a password.");
    }
}

static void lf_ready(write_line_t line, void *ctx, bool in_memory)
{
    lf_found_t found = write_lf_found();
    const uint8_t *number = write_lf_number();

    uint32_t far = lfx_far_khz();

    if (stage && found == LFT_T55)
        write_say(line, ctx, false, T("T5577, back"));
    else if (found == LFT_EM4305)
        write_say(line, ctx, false, T("%s blank, back"), write_em_type() == 9 ? "EM4305"
                                                      : write_em_type() == 8 ? "EM4205"
                                                                             : T("EM4x05"));
    else if (found == LFT_HITAG)
        write_say(line, ctx, false, T("K8678 or ID8211, back"));
    else if (far)
        write_say(line, ctx, false, T("Tag, back"));
    else
        write_say(line, ctx, false, T("125 kHz tag, back"));
    if (number) {
        char id[2 * EM4100_ID + 1];
        card_hex(id, number, EM4100_ID, 0);
        write_say(line, ctx, false, T("Now EM4100 %s"), id);
    }
    if (in_memory)
        write_say(line, ctx, false, T("It is also in memory."));
    lend();
    if (!far && lf_erasable(found) && write_lf_already()) {
        write_say(line, ctx, false, T("Already empty. Nothing to erase."));
    } else if (erase_allowed()) {
        if (stage) {
            write_say(line, ctx, false, T("Erased: blocks 1 to 7 to zero,"));
            write_say(line, ctx, false, T("block 0 to 00 08 80 E8."));
            write_say(line, ctx, false, T("Stays: page 1. No password."));
        } else if (found == LFT_EM4305) {
            write_say(line, ctx, false, T("Erased: the number, to"));
            write_say(line, ctx, false, T("the factory setting."));
            write_say(line, ctx, false, T("Stays: password, other words."));
        } else if (found == LFT_OTHER) {
            write_say(line, ctx, false, T("It may have a password. The known"));
            write_say(line, ctx, false, T("ones are tried: a T5577 they"));
            write_say(line, ctx, false, T("open is erased, no password."));
        } else {
            write_say(line, ctx, false, T("Erased: the number, to"));
            write_say(line, ctx, false, "00000021E6.");
            write_say(line, ctx, false, T("Stays: settings and password."));
        }
    } else {
        write_say(line, ctx, true, "%s", lf_refusal(found));
    }
    give_back();
}

static void done_lines(write_line_t line, void *ctx)
{
    uint32_t password;
    if (wr.lf && write_lf_opened(&password))
        write_say(line, ctx, false, T("Opened with password %08lX"), (unsigned long)password);
    if (wr.result == WRITE_NONE) {
        write_say(line, ctx, false, "%s", wr.why ? wr.why : "");
        return;
    }
    if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, T("Erased."));
    } else if (!wr.lf && wm.refused_sector) {
        write_say(line, ctx, true, T("Not finished: sector %u refused."), wm.refused);
    } else {
        write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
    }
    if (write_cut_short())
        write_say(line, ctx, false, T("Erase again to finish."));
    if (wr.lf) {
        if (wr.result == WRITE_COMPLETE && write_lf_found() == LFT_EM4305)
            write_say(line, ctx, false, T("Read back factory setting."));
        else if (wr.result == WRITE_COMPLETE && (stage || write_lf_found() == LFT_T55))
            write_say(line, ctx, false, T("Blocks 0 to 7 read back equal."));
        else if (wr.result == WRITE_COMPLETE)
            write_say(line, ctx, false, T("Read back EM4100 00000021E6"));
        else
            write_say(line, ctx, false, T("The card may be half erased."));
        return;
    }
    if (wm.compared) {
        write_say(line, ctx, false, T("%u of %u blocks read back empty."), wm.good, wm.total);
        stay_lines(line, ctx);
    } else {
        write_say(line, ctx, false, T("The card may be half erased."));
    }
}

void erase_lines(write_line_t line, void *ctx)
{
    switch (erase_state()) {
    case WRITE_LOOKING:
        write_say(line, ctx, false, wr.lf ? T("Looking at 125 kHz, on the back.") : T("Hold the card to the unit."));
        break;
    case WRITE_READY:
        if (erase_two())
            write_say(line, ctx, false, T("Two chips: %s (< >)"), wr.lf ? T("125 kHz") : T("13.56 MHz"));
        if (wr.lf) {
            const card_t *c = memcard(); /* the one in memory: before lending */
            const uint8_t *n = write_lf_number();
            lf_ready(line, ctx, n && c->kind == CARD_EM4100 && !memcmp(c->em_id, n, EM4100_ID));
        } else {
            mifare_ready(line, ctx);
        }
        break;
    case WRITE_WRITING:
        write_say(line, ctx, false, write_stopping() ? T("Stopping...") : T("Erasing. Leave the card."));
        if (wm.lost)
            write_say(line, ctx, false, T("Put the card back."));
        break;
    case WRITE_DONE:
        done_lines(line, ctx);
        break;
    default:
        break;
    }
}

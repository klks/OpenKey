/* SPDX-License-Identifier: MIT */
/* docs/WRITE.md. EM4100 only: the look at 175 to 500 kHz, where only write_lf.c writes, and only
 * a K8678 or ID8211, and the ID8265/ID8210. Nothing answers a write: what counts is the number heard after the field has been
 * off. docs/spec/lf_125k.md section 4, id8265_id8210.md */
#include "write_lfx.h"

#include <string.h>

#include "em4100.h"
#include "lf_buffers.h"
#include "lf_edges.h"
#include "id82.h"
#include "lf_rhythm.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "t5577.h"
#include "text.h"

#define GAP_MS        10u /* carrier off */
#define SETTLE_MS     100u
#define SEARCH_MS     150u /* a carrier of the search */
#define LISTEN_MS     250u
#define ASK_TRIES     3u
#define ID82_ROUNDS   4u /* the two passwords, twice */
#define RELOOKS       3u /* at 125, before a tag counts as heard only far */
#define ID82_FRAMES   4u /* login, blocks 0 and 1, setting */

typedef enum { X_PLAIN, X_FAR, X_ID82 } mode_t_;
typedef enum { P_LOOK, P_GO, P_CHECK } purpose_t;
typedef enum { X_OFF, X_SETTLE, X_LISTEN, X_ASK, X_ANSWER, X_FRAME, X_SENT, X_KNOW, X_FARGO, X_PROVE } step_t;

static const uint16_t far_khz[] = {175, 250, 300, 375, 500};
#define FAR_CARRIERS (sizeof far_khz / sizeof far_khz[0])

static struct {
    uint8_t mode, step, purpose;
    bool on, lost, tried, anything, seen, near;
    bool got, rhythm_found, blank_number;
    bool wrote, again; /* frames went out; a blank that was lost is recognised anew */
    uint8_t search; /* carriers looked at */
    uint8_t frame, tries, round, khz_first;
    uint16_t khz, found_khz; /* found: the first where a tag was heard, 0: none */
    uint16_t only;           /* the one carrier asked for by script, 0: all as usual */
    bool found_number, unclear; /* unclear: a Hitag at 125 that could not be made out */
    bool unchecked;             /* a K8678 at 500 kHz that cannot be checked */
    uint8_t asked; /* carriers asked for a K8678, one bit each */
    uint8_t relooks;
    uint8_t found[EM4100_ID];
    uint32_t t, lost_at;
    uint8_t id[EM4100_ID], blank[EM4100_ID]; /* heard now; heard in step 1 */
    uint32_t periods, blank_periods;
} x;

/* the decoders are in rd_lfm: a write and a read are never on together */
static lf_rhythm_t rhythm;

/* the look before a frame */
static struct {
    uint8_t at, step;
    uint32_t t;
} again;

static void carrier(bool on, uint32_t now)
{
    if (on == x.on)
        return;
    if (on) {
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        plat_lf_on(x.khz);
    } else {
        plat_lf_off();
        x.t = now;
    }
    x.on = on;
}

void lfx_abort(void)
{
    t55_lock_close();
    id82_lock_close();
    if (x.on)
        plat_lf_off();
    x.on = false;
    write_lf_abort(); /* also the Hitag question's field */
}

bool lfx_held(void)
{
    if (x.mode != X_ID82) /* between its frames too */
        return x.mode == X_PLAIN && write_lf_held();
    return x.step == X_SENT || (x.step == X_FRAME && x.frame);
}

static void listen_for(purpose_t p, uint32_t now)
{
    carrier(false, now);
    x.purpose = p;
    x.got = x.rhythm_found = false;
    x.t = now;
    x.step = X_OFF;
}

static bool is_wanted(void)
{
    return x.got && x.periods == 64 && !memcmp(x.id, memcard()->em_id, EM4100_ID);
}

static bool is_blank(void)
{
    return x.got ? x.blank_number && x.periods == x.blank_periods && !memcmp(x.id, x.blank, EM4100_ID)
                 : !x.blank_number && x.rhythm_found;
}

/* ---- step 1 ---- */

uint32_t lfx_far_khz(void)
{
    return x.found_khz;
}

void lfx_look(uint32_t now)
{
    memset(&x, 0, sizeof x);
    write_lf_look(now);
}

void lfx_look_near(uint32_t now)
{
    lfx_look(now);
    x.near = true;
}

void lfx_look_only(uint32_t khz, uint32_t now)
{
    lfx_abort();
    lfx_look(now);
    write_lf_abort(); /* its state is set up, its listening is not wanted */
    x.tried = true;
    x.mode = X_FAR;
    x.only = x.khz = (uint16_t)khz;
    listen_for(P_LOOK, now);
}

bool lfx_only(void)
{
    return x.only != 0;
}

/* carriers in turn: the one the card is made for, then 175 to 500 kHz */
static bool search_next(void)
{
    while (x.search <= FAR_CARRIERS) {
        uint32_t i = x.search++;
        uint32_t at;
        if (!i) {
            if (!x.khz_first)
                continue;
            at = x.khz_first - 1u;
        } else {
            at = i - 1u;
            if (at + 1u == x.khz_first)
                continue;
        }
        x.khz = far_khz[at];
        return true;
    }
    return false;
}

bool lfx_far_look(bool anything, bool unclear, uint32_t now)
{
    const card_t *c = memcard();

    /* what was heard at 125 may be a tag for another carrier, whatever the card. Nothing heard
     * there: only an EM4100 card has another place to go */
    if (x.tried || (!anything && (x.near || c->kind != CARD_EM4100 || (c->periods && c->periods != 64))))
        return false;
    write_lf_abort();
    x.tried = true;
    x.anything = anything;
    x.unclear = unclear;
    x.mode = X_FAR;
    for (uint32_t i = 0; i < FAR_CARRIERS; i++) {
        if (far_khz[i] == c->khz)
            x.khz_first = (uint8_t)(i + 1u);
    }
    search_next();
    listen_for(P_LOOK, now);
    return true;
}

static void prove(const uint8_t *id, uint32_t periods, uint32_t now)
{
    for (uint32_t i = 0; i < FAR_CARRIERS; i++) {
        if (far_khz[i] == x.khz)
            x.asked |= (uint8_t)(1u << i);
    }
    carrier(false, now);
    x.step = X_PROVE;
    write_lf_prove(x.khz, id, periods, now);
}

/* a tag was heard and none proven: the carriers not asked yet, in case it was not heard there */
static bool prove_next(uint32_t now)
{
    for (uint32_t i = 0; i < FAR_CARRIERS; i++) {
        if (!(x.asked >> i & 1u)) {
            x.khz = far_khz[i];
            prove(x.found_number ? x.found : NULL, 64, now);
            return true;
        }
    }
    return false;
}

/* no carrier more to try, or the next one */
static void look_on(uint32_t now)
{
    if (!x.only && search_next()) {
        listen_for(P_LOOK, now);
    } else if (!x.only && (x.found_khz || x.unclear) && prove_next(now)) {
    } else if (x.unclear && !x.unchecked) { /* what 125 kHz said */
        x.found_khz = 0;
        carrier(false, now);
        x.mode = X_PLAIN;
        write_lf_far_none(now);
    } else if (x.found_khz && !x.only && !x.unchecked && x.relooks < RELOOKS && write_lf_unheard()) {
        x.relooks++; /* one listen at 125 may miss */
        carrier(false, now);
        x.step = X_PROVE;
        write_lf_relook(now);
    } else if (x.found_khz && !x.only && !x.unchecked && write_lf_far_password()) {
        x.found_khz = 0; /* heard at 125 too: it may have a password */
        carrier(false, now);
        x.mode = X_PLAIN;
        write_lf_far_none(now);
    } else if (x.found_khz) { /* heard, and no K8678 */
        x.khz = x.found_khz;
        x.blank_number = x.found_number;
        memcpy(x.blank, x.found, EM4100_ID);
        carrier(false, now);
        wr.forbidden = true;
        wr.state = WRITE_READY;
    } else if (x.anything) { /* back to what was heard at 125 kHz */
        carrier(false, now);
        x.mode = X_PLAIN;
        write_lf_far_none(now);
    } else {
        write_end_for(WRITE_NONE, WHY_NO_BLANK_BACK);
    }
}

/* heard here: asked whether it is a blank that can be written here */
static void looked(uint32_t now)
{
    if (!x.got && !x.rhythm_found && !x.only) { /* asked for by script: a silent one too */
        look_on(now);
        return;
    }
    if (!x.found_khz) {
        x.found_khz = x.khz;
        x.found_number = x.got;
        memcpy(x.found, x.id, EM4100_ID);
    }
    prove(x.got ? x.id : NULL, x.periods, now);
}

void lfx_relooked(bool heard, uint32_t now)
{
    if (!heard) {
        look_on(now);
        return;
    }
    x.found_khz = 0; /* a tag at 125 after all */
    x.mode = X_PLAIN;
    write_lf_far_password();
    write_lf_far_none(now);
}

void lfx_far_unchecked(void)
{
    x.unchecked = true;
    if (!x.found_khz)
        x.found_khz = 500;
}

bool lfx_unchecked(void)
{
    return x.unchecked;
}

void lfx_far_proved(bool proven, uint32_t now)
{
    if (proven)
        x.mode = X_PLAIN;
    else
        look_on(now);
}

/* ---- the choice of an ID8265 or ID8210 ---- */

bool write_as_offered(void)
{
    return wr.state == WRITE_READY && wr.lf && x.mode != X_FAR && write_lf_unasked() != NULL;
}

bool write_as(bool id82)
{
    if (!write_as_offered())
        return false;
    x.mode = id82 ? X_ID82 : X_PLAIN;
    return true;
}

/* ---- step 2 ---- */

/* before an ID82's frames: heard at no other carrier */
static void elsewhere(uint32_t now)
{
    carrier(false, now);
    lfx_far_begin(now);
    x.step = X_FARGO;
}

static void know(uint32_t now)
{
    carrier(false, now);
    write_lf_ask(now);
    x.step = X_KNOW;
}

static void not_looked(void)
{
    write_end_for(x.wrote ? WRITE_UNFINISHED : WRITE_NONE, x.wrote ? WHY_NF_NOT_LOOKED : WHY_NOT_LOOKED);
}

const char *lfx_go(uint32_t now)
{
    if (x.mode == X_PLAIN)
        return write_lf_go(now);
    if (wr.forbidden || x.mode != X_ID82)
        return T("nothing to write");
    const uint8_t *id = write_lf_unasked();
    if (!id)
        return T("not possible on this blank");
    memcpy(x.blank, id, EM4100_ID);
    x.blank_number = true;
    x.blank_periods = 64;
    x.khz = 125;
    uint64_t frame = em4100_frame(memcard()->em_id);
    id82_lock_open((uint32_t)(frame >> 32), (uint32_t)frame);
    x.lost = x.seen = x.wrote = x.again = false;
    x.frame = x.round = 0;
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    x.purpose = P_GO;
    elsewhere(now);
    return NULL;
}

static void hear(bool decode)
{
    lf_drain_t d;
    uint16_t e;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (!decode || x.got)
            continue;
        uint32_t us = e & ~LF_HIGH, as125 = us * x.khz / 125u;
        lf_rhythm_edge(&rhythm, (uint16_t)(as125 > 0x7FFFu ? 0x7FFFu : as125));
        x.got = em4100_edge(&rd_lfm.at.em, (uint16_t)us, x.id, &x.periods);
    }
}

void lfx_far_begin(uint32_t now)
{
    memset(&again, 0, sizeof again);
    again.t = now;
}

int lfx_far_asked(uint32_t now)
{
    switch (again.step) {
    case 0:
        if (now - again.t >= GAP_MS) {
            x.khz = far_khz[again.at];
            x.got = false;
            carrier(true, now);
            again.t = now;
            again.step = 1;
        }
        break;
    case 1:
        hear(false);
        if (now - again.t >= SETTLE_MS) {
            em4100_init(&rd_lfm.at.em, x.khz);
            lf_rhythm_init(&rhythm);
            again.t = now;
            again.step = 2;
        }
        break;
    default: {
        hear(true);
        if (!x.got && now - again.t < SEARCH_MS)
            break;
        bool heard = x.got || lf_rhythm_found(&rhythm) != RHYTHM_NONE;
        carrier(false, now);
        x.khz = 125; /* where the writes are */
        if (heard)
            return -1;
        if (++again.at >= FAR_CARRIERS)
            return 1;
        again.t = now;
        again.step = 0;
    }
    }
    return 0;
}

/* the frames of one round, from the field coming on */
static void begin_frames(uint32_t now)
{
    x.frame = 0;
    carrier(false, now);
    x.purpose = P_CHECK;
    x.step = X_FRAME;
    x.t = now;
}

static bool send(uint32_t now)
{
    carrier(true, now);
    return plat_lf_id82(x.frame ? (id82_op_t)(ID82_BLOCK_0 + x.frame - 1u)
                                : (id82_op_t)(ID82_LOGIN_0 + x.round % ID82_PASSWORDS));
}

/* the field has been off and the tag listened to */
static void checked(uint32_t now)
{
    if (is_wanted()) {
        write_end(WRITE_COMPLETE, NULL);
    } else if (x.got && !is_blank()) {
        write_end(WRITE_UNFINISHED, T("Not finished: another tag."));
    } else if (!x.got && !x.rhythm_found) { /* it may come back */
        if (!x.lost) {
            x.lost = true;
            x.lost_at = now;
        }
        if (now - x.lost_at >= WRITE_REMOVED_MS)
            write_end_for(WRITE_UNFINISHED, WHY_NF_TAKEN);
        else
            listen_for(P_CHECK, now);
    } else if (x.lost) { /* something is there again: is it the blank? */
        x.again = true;
        x.purpose = P_GO;
        elsewhere(now);
    } else if (++x.round < ID82_ROUNDS) {
        begin_frames(now);
    } else {
        write_end(WRITE_UNFINISHED, T("Not finished: the number did not change."));
    }
}

static void listened(uint32_t now)
{
    switch (x.purpose) {
    case P_LOOK:
        looked(now);
        break;
    case P_GO:
        /* one that was lost may be half written */
        if (x.again && !x.got && !x.rhythm_found) {
            listen_for(P_CHECK, now);
        } else if (!x.again && !is_blank()) {
            not_looked();
        } else { /* these frames go to no T5577, and to no Hitag */
            x.tries = 0;
            x.step = X_ASK;
        }
        break;
    default:
        checked(now);
    }
}

void lfx_step(uint32_t now)
{
    if (x.mode == X_PLAIN) {
        write_lf_step(now);
        return;
    }
    /* an ID82 is not left between its frames */
    if (wr.stop && !(x.mode == X_ID82 && x.step == X_FRAME) && x.step != X_SENT) {
        write_end_stopped();
        return;
    }
    switch (x.step) {
    case X_PROVE:
        write_lf_step(now);
        break;
    case X_OFF:
        if (now - x.t >= GAP_MS) {
            carrier(true, now);
            x.t = now;
            x.step = X_SETTLE;
        }
        break;
    case X_SETTLE:
        hear(false);
        if (now - x.t >= SETTLE_MS) {
            em4100_init(&rd_lfm.at.em, x.khz);
            lf_rhythm_init(&rhythm);
            x.t = now;
            x.step = X_LISTEN;
        }
        break;
    case X_LISTEN:
        hear(true);
        if (!x.got && now - x.t < (x.purpose == P_LOOK ? SEARCH_MS : LISTEN_MS))
            break;
        x.rhythm_found = lf_rhythm_found(&rhythm) != RHYTHM_NONE;
        listened(now);
        break;
    case X_ASK:
        t55_rx_id(&rd_lfm.t55_rx);
        if (!plat_lf_read(1, 1)) {
            write_end(WRITE_NONE, T("Nothing written."));
            break;
        }
        x.t = now;
        x.step = X_ANSWER;
        break;
    case X_ANSWER: {
        uint32_t word;
        if (lf_t55_answered(&rd_lfm.t55_rx, &word)) {
            not_looked();
        } else if (now - x.t >= T55_WINDOW_MS + (t55_rx_coming(&rd_lfm.t55_rx) ? T55_LATE_MS : 0)) {
            if (++x.tries < ASK_TRIES)
                x.step = X_ASK;
            else
                know(now);
        }
        break;
    }
    case X_FARGO: {
        int none = lfx_far_asked(now);
        if (none > 0)
            listen_for(P_GO, now);
        else if (none < 0)
            not_looked();
        break;
    }
    case X_KNOW: {
        int silent = write_lf_asked(now);
        if (silent < 0) {
            not_looked();
        } else if (silent > 0) {
            x.lost = x.again = false;
            begin_frames(now);
        }
        break;
    }
    case X_FRAME:
        if (!x.frame && now - x.t < GAP_MS)
            break;
        if (!send(now)) {
            write_end(WRITE_UNFINISHED, T("Not finished."));
            break;
        }
        x.wrote = true;
        x.t = now;
        x.step = X_SENT;
        break;
    default:
        hear(false);
        if (plat_lf_busy()) {
            x.t = now;
        } else if (now - x.t > ID82_GAP_MS) {
            if (++x.frame < ID82_FRAMES)
                x.step = X_FRAME;
            else
                listen_for(P_CHECK, now);
        }
    }
}

/* ---- the lines ---- */

uint32_t lfx_percent(void)
{
    if (x.mode == X_PLAIN)
        return write_lf_percent();
    if (x.mode == X_ID82)
        return 20u + x.round * 18u + x.frame * 3u;
    return 10u + x.search * 14u;
}

static void number_line(write_line_t line, void *ctx, const char *what, const uint8_t *id)
{
    char text[2 * EM4100_ID + 1];

    card_hex(text, id, EM4100_ID, 0);
    write_say(line, ctx, false, "%s EM4100 %s", what, text);
}

void lfx_lines(write_line_t line, void *ctx)
{
    const uint8_t *now_id;

    if (x.mode == X_PLAIN) {
        write_lf_lines(line, ctx);
        if (write_as_offered())
            write_say(line, ctx, false, T("ID8265/ID8210: RIGHT."));
        return;
    }
    if (x.mode == X_ID82) {
        now_id = write_lf_unasked();
        write_say(line, ctx, false, T("ID8265 or ID8210, back"));
        if (now_id)
            number_line(line, ctx, T("Now"), now_id);
        number_line(line, ctx, T("New"), memcard()->em_id);
        write_say(line, ctx, false, T("Not checked before writing."));
        write_say(line, ctx, false, T("Overwrites a real Hitag mu."));
        write_say(line, ctx, false, T("Password kept. LEFT: T5577."));
        return;
    }
    if (x.unchecked)
        write_say(line, ctx, false, T("K8678 at 500 kHz, back"));
    else
        write_say(line, ctx, false, T("Tag at %u kHz, back"), (unsigned)x.khz);
    if (x.blank_number)
        number_line(line, ctx, T("Now"), x.blank);
    else
        write_say(line, ctx, false, T("No number on it"));
    if (x.unchecked)
        write_say(line, ctx, true, T("Its pages cannot be read, and its login or number was not heard. Not written."));
    else if (x.only)
        write_say(line, ctx, true, T("No K8678 at %u kHz. Not written."), (unsigned)x.only);
    else
        write_say(line, ctx, true, T("No K8678 at 175, 250, 300, 375 or 500 kHz. Not written."));
}

void lfx_finish_lines(write_line_t line, void *ctx)
{
    if (x.mode == X_PLAIN) {
        write_lf_finish_lines(line, ctx);
        if (wr.result != WRITE_UNFINISHED)
            return;
        if (wr.stop && wr.code == WHY_STOPPED)
            write_say(line, ctx, false, T("WRITE again to finish."));
        else if (!wr.stop && write_lf_unasked())
            write_say(line, ctx, false, T("ID8265/ID8210: WRITE again, then RIGHT."));
        return;
    }
    if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, T("Copy complete."));
        number_line(line, ctx, T("Read back"), memcard()->em_id);
    } else {
        write_say(line, ctx, wr.result == WRITE_UNFINISHED, "%s", wr.why ? wr.why : T("Not finished."));
        if (wr.stop && wr.code == WHY_STOPPED)
            write_say(line, ctx, false, T("WRITE again to finish."));
    }
}

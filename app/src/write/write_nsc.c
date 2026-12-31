/* SPDX-License-Identifier: MIT */
/* NSC onto an NSCK blank: two commands, then read back as NSC. docs/WRITE.md, docs/spec/nsck.md
 * section 4. The blank goes on the back, where NSC is read. */
#include <stdio.h>
#include <string.h>

#include "fm17580.h"
#include "iso14443a.h"
#include "memcard.h"
#include "nsc.h"
#include "ntag.h"
#include "plat.h"
#include "reading.h"
#include "text.h"
#include "write_int.h"

#define BACK       0u
#define TRIES      3u   /* both halves, the field left on */
#define PAIRS      10u  /* most answers kept */
#define ROUNDS     3u   /* sessions while the blank still answers */
#define PAUSE_MS   10u  /* after each A2 */
#define ON_MS      7u   /* field before REQA */
#define LOOKS      5u   /* sessions that bring nothing to write to, before it is given up */
#define OFF_MS     100u /* before the check */
#define SETTLE_MS  15u  /* then before REQA */
#define CHECK_MS   300u /* the NSC signal after the writes */
#define NSCK_READ  0x51u /* 4 pages from the one given: docs/spec/nsck.md section 9 */
#define FRAME_PAGE 3u   /* and 4: where the frame is stored */
#define READ_TRIES 2u   /* each read */

typedef enum {
    N_HEAR, N_FIND,                                     /* the look */
    S_OFF, S_ON, S_BOOT, S_FIELD, S_FIND,               /* a session up to the selection */
    G_PRE, G_PUT0, G_PUT1, G_HOLD, G_BACK,              /* writing */
    C_OFF, C_HEAR, C_LOOK                               /* the check */
} step_t;

/* what pages 3 and 4 gave against the bytes to write; no clean read: B_NONE */
typedef enum { B_NONE, B_SAME, B_OTHER } back_t;

static struct {
    step_t step;
    uint8_t reader, tries, round;
    iso_rats_t rats;
    bool asked;         /* RATS: ATQA, SAK and UID fit */
    bool found, blank;  /* a card; it is an NSCK */
    bool several;
    one_card_t one;
    bool heard;         /* an NSC signal at the look */
    bool acked[2], sent, lost;
    bool failing, unclear;   /* the check saw neither blank nor signal; something answered */
    back_t back;
    bool stored;             /* complete by the read-back alone */
    uint8_t page[NSC_FRAME]; /* pages 3 and 4 as read */
    uint8_t pairs;           /* of the two writes, sent */
    iso_answer_t answer[PAIRS][2];
    uint8_t attempt;
    uint32_t wait;
    uint32_t t, lost_at;
    uint8_t heard_id[NSC_ID];
    uint8_t data[NSC_FRAME]; /* scrambled */
    iso_id_t id;
} w;

static const uint8_t *memory_id(void)
{
    return memcard()->em_id;
}

static void data_make(void)
{
    uint8_t frame[NSC_FRAME];

    nsc_frame(memory_id(), frame);
    nsc_scramble(frame, w.id.uid, w.data);
}

static bool forbidden(void)
{
    return w.several || !w.blank || w.reader != BACK || w.back == B_SAME;
}

/* the signal first: a written blank may still answer as a card */
void write_nsc_look(uint32_t now)
{
    memset(&w, 0, sizeof w);
    nsc_listen_begin(now, NSC_BLANK_MS);
}

static void look_over(void)
{
    write_fields_off();
    wr.forbidden = forbidden();
    wr.state = WRITE_READY;
}

static bool is_nsck(const iso_rats_t *r)
{
    return r->how == RATS_ATS && r->len == NSCK_ATS && !memcmp(r->ats, nsck_ats, NSCK_ATS);
}

/* 4 pages from this one, behind the open lock; false: no clean answer */
static bool pages_read(uint8_t page, uint8_t out[16])
{
    uint8_t tx[2] = {NSCK_READ, page};
    iso_raw_t a;

    if (!iso_frame_nsck(BACK, tx, 2, true, false, &a) || a.end != FM_DONE || a.errors || a.bits || a.len != 18 || a.crc != 1)
        return false;
    memcpy(out, a.data, 16);
    return true;
}

/* pages 3 and 4 against w.data */
static void frame_read(void)
{
    uint8_t p[16];

    w.back = B_NONE;
    for (uint32_t i = 0; i < READ_TRIES && w.back == B_NONE; i++) {
        if (pages_read(FRAME_PAGE, p)) {
            memcpy(w.page, p, NSC_FRAME);
            w.back = memcmp(p, w.data, NSC_FRAME) ? B_OTHER : B_SAME;
        }
    }
}

static void lock_open(void)
{
    iso_plan_t plan;

    memset(&plan, 0, sizeof plan);
    plan.reader = BACK;
    plan.uid_len = w.id.uid_len;
    memcpy(plan.uid, w.id.uid, sizeof plan.uid);
    iso_lock_nsck(&plan);
}

/* the one card found: the selection, RATS and the ATS tell a blank */
static void identify(void)
{
    w.found = true;
    if (nsc_blank_like(&w.id)) {
        w.asked = true;
        w.rats = w.one.rats;
        w.blank = is_nsck(&w.rats);
    }
    if (w.blank && w.reader == BACK) { /* still selected: what it holds */
        data_make();
        lock_open();
        frame_read();
        iso_lock_close();
    }
    look_over();
}

static void look_step(uint32_t now)
{
    if (w.step == N_HEAR) {
        nsc_result_t r = nsc_listen_step(now, w.heard_id);
        if (r == NSC_CARD) {
            w.heard = true;
            look_over();
        } else if (r != NSC_BUSY) {
            one_begin(&w.one, 0);
            w.step = N_FIND;
        }
        return;
    }
    one_t r = one_step(&w.one, now);
    if (r == ONE_BUSY)
        return;
    w.reader = w.one.reader;
    w.id = w.one.id;
    if (r == ONE_CARD) {
        identify();
    } else if (r == ONE_SEVERAL) {
        w.several = true;
        w.found = w.id.uid_len != 0;
        look_over();
    } else { /* the other reader */
        write_fields_off();
        if (w.reader + 1u < 2u)
            one_begin(&w.one, w.reader + 1u);
        else
            write_end(WRITE_NONE, T("No blank found."));
    }
}

static void session_begin(uint32_t now)
{
    w.attempt = 0;
    w.t = now;
    w.step = S_OFF;
}

const char *write_nsc_go(uint32_t now)
{
    if (forbidden())
        return T("this blank cannot be written");
    data_make();
    write_fields_off();
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    w.round = w.tries = 0;
    w.acked[0] = w.acked[1] = w.sent = w.lost = w.failing = false;
    w.pairs = 0;
    session_begin(now);
    return NULL;
}

/* not finished; the read-back says more than `why` where it differs */
static const char *not_looked(void)
{
    return write_why_text(WHY_NOT_LOOKED, false);
}

static void unfinished(const char *why)
{
    write_end(WRITE_UNFINISHED, w.back == B_OTHER ? T("Not finished: the blank holds other data.") : why);
}

static void session_end(const char *why)
{
    if (w.sent)
        unfinished(why);
    else
        write_end(WRITE_NONE, why);
}

/* nothing came of this session: another, from the chip's reset on, or the end */
static void session_again(uint32_t now, const char *why)
{
    if (++w.attempt >= LOOKS) {
        session_end(why);
        return;
    }
    w.t = now;
    w.step = S_OFF;
}

/* REQA and the selection are over: the one UID, then RATS, and only then the lock opens */
static void selected_one(uint32_t now, const iso_find_t *f)
{
    if (f->id.uid_len != w.id.uid_len || memcmp(f->id.uid, w.id.uid, w.id.uid_len) || !nsc_blank_like(&f->id)) {
        session_end(not_looked());
        return;
    }
    if (wr.stop) {
        if (w.sent && w.back != B_OTHER)
            write_end_stopped();
        else
            session_end(T("Stopped. Nothing written."));
        return;
    }
    iso_rats(BACK, &w.rats);
    if (!is_nsck(&w.rats)) {
        session_again(now, not_looked());
        return;
    }
    lock_open();
    w.tries = 0;
    w.wait = 0;
    w.t = now;
    /* a read first only after a write, or where the look got none */
    w.step = w.sent || w.back == B_NONE ? G_PRE : G_PUT0;
}

static void session_step(uint32_t now)
{
    static iso_find_t find;

    switch (w.step) {
    case S_OFF:
        fm_power(BACK, false);
        w.t = now;
        w.step = S_ON;
        break;
    case S_ON:
        if (now - w.t >= FM_RESET_MS) {
            fm_power(BACK, true);
            w.t = now;
            w.step = S_BOOT;
        }
        break;
    case S_BOOT: {
        fm_boot_t b = fm_boot_step(BACK, now, w.t, NULL);
        if (b == FM_UP) {
            fm_config(BACK);
            w.t = now;
            w.step = S_FIELD;
        } else if (b == FM_ABSENT) {
            session_end(T("The reader does not answer."));
        }
        break;
    }
    case S_FIELD:
        if (now - w.t < ON_MS)
            break;
        iso_find_begin(&find, BACK, false);
        find.once = true;
        w.t = now;
        w.step = S_FIND;
        break;
    default: { /* S_FIND */
        iso_found_t r = iso_find_step(&find);
        if (r == ISO_MORE)
            break;
        if (r == ISO_NONE)
            session_again(now, not_looked());
        else if (r == ISO_MANY || find.collided)
            session_again(now, T("Only the blank, please."));
        else
            selected_one(now, &find);
    }
    }
}

static void check_begin(uint32_t now)
{
    iso_lock_close();
    write_fields_off();
    w.t = now;
    w.step = C_OFF;
}

/* no clean blank and no signal: check again, for a while */
static void not_there(uint32_t now)
{
    w.lost = !w.unclear;
    if (!w.failing) {
        w.failing = true;
        w.lost_at = now;
    }
    if (now - w.lost_at >= WRITE_REMOVED_MS)
        unfinished(w.unclear ? T("Not finished: the blank answers badly.") : T("Not finished: the blank does not answer."));
    else
        check_begin(now);
}

/* what the check's look found */
static void check_look(uint32_t now, one_t r)
{
    bool same = w.one.id.uid_len == w.id.uid_len && !memcmp(w.one.id.uid, w.id.uid, w.id.uid_len);

    if (r == ONE_NO_CHIP) {
        write_end(WRITE_UNFINISHED, T("Not checked: the reader does not answer."));
    } else if ((r == ONE_SEVERAL && w.one.why == SEVERAL_OTHER) || (r == ONE_CARD && !same)) {
        write_end(WRITE_UNFINISHED, T("Not finished: another card is there."));
    } else if (r == ONE_CARD && is_nsck(&w.one.rats)) { /* still a blank, and selected */
        w.lost = w.failing = false;
        if (wr.stop)
            write_end_stopped();
        else if (++w.round >= ROUNDS)
            unfinished(T("Not finished: it still answers as a blank."));
        else
            session_begin(now);
    } else {
        w.unclear = r != ONE_NONE;
        not_there(now);
    }
}

static void write_part(uint32_t now)
{
    switch (w.step) {
    case S_OFF:
    case S_ON:
    case S_BOOT:
    case S_FIELD:
    case S_FIND:
        session_step(now);
        break;
    case G_PRE:
        frame_read();
        if (w.back != B_SAME)
            w.step = G_PUT0;
        else if (w.sent)
            check_begin(now);
        else
            write_end(WRITE_NONE, T("Already holds this frame."));
        break;
    case G_PUT0:
    case G_PUT1: {
        if (now - w.t < w.wait)
            break;
        uint32_t half = w.step == G_PUT1;
        iso_answer_t a;
        iso_write_t r = iso_write_nsck(BACK, half, w.data + 4 * half, &a);
        if (r == ISO_LOCKED) {
            session_end(not_looked());
            break;
        }
        w.sent = true;
        w.back = B_NONE;
        if (w.pairs < PAIRS) {
            w.answer[w.pairs][half] = a;
            w.pairs += (uint8_t)half;
        }
        w.acked[half] = r == ISO_WRITTEN;
        w.t = now;
        w.wait = PAUSE_MS;
        w.step = half ? G_HOLD : G_PUT1; /* and while the blank stores */
        break;
    }
    case G_HOLD:
        if (now - w.t >= w.wait)
            w.step = G_BACK;
        break;
    case G_BACK: /* a pair that reads back is not sent again */
        frame_read();
        if (w.back != B_SAME && !(w.acked[0] && w.acked[1]) && ++w.tries < TRIES) {
            w.wait = 0;
            w.step = G_PUT0; /* the field stays on */
        } else {
            check_begin(now);
        }
        break;
    case C_OFF:
        if (now - w.t < OFF_MS)
            break;
        nsc_listen_begin(now, CHECK_MS);
        w.step = C_HEAR;
        break;
    case C_LOOK: {
        one_t r = one_step(&w.one, now);
        if (r != ONE_BUSY)
            check_look(now, r);
        break;
    }
    default: { /* C_HEAR */
        nsc_result_t r = nsc_listen_step(now, w.heard_id);
        if (r == NSC_CARD) {
            write_end(memcmp(w.heard_id, memory_id(), NSC_ID) ? WRITE_UNFINISHED : WRITE_COMPLETE,
                      T("Not finished: it sends another ID."));
        } else if (r != NSC_BUSY && w.back == B_SAME) { /* NSCK-III sends no frame */
            w.stored = true;
            write_end(WRITE_COMPLETE, NULL);
        } else if (r != NSC_BUSY) {
            one_begin(&w.one, BACK);
            w.one.req = true;
            w.one.settle = SETTLE_MS;
            w.step = C_LOOK;
        }
    }
    }
}

bool write_nsc_held(void)
{
    switch (w.step) {
    case G_PUT0:
        return w.sent; /* the pair again */
    case G_PUT1:
    case G_HOLD:
    case G_BACK:
        return true;
    default:
        return false;
    }
}

void write_nsc_step(uint32_t now)
{
    if (wr.state == WRITE_LOOKING)
        look_step(now);
    else
        write_part(now);
}

bool write_nsc_lost(void)
{
    return w.lost;
}

uint32_t write_nsc_percent(void)
{
    if (wr.state == WRITE_LOOKING)
        return w.step == N_HEAR ? 20u : 60u;
    return w.step >= C_OFF ? 70u : w.step >= G_PRE ? 40u : 10u;
}

const char *write_nsc_uid(void)
{
    static char s[2 * ISO_UID_MAX + 1];

    s[0] = 0;
    if (wr.state != WRITE_IDLE && w.found)
        card_hex(s, w.id.uid, w.id.uid_len, 0);
    return s;
}

static void bytes_say(write_line_t line, void *ctx, bool red, const char *fmt, const uint8_t *d, uint32_t n)
{
    char hex[3 * 16 + 1];

    card_hex(hex, d, n, ' ');
    write_say(line, ctx, red, fmt, hex);
}

typedef struct {
    write_line_t line;
    void *ctx;
} sink_t;

static void rats_line(void *ctx, const char *s)
{
    sink_t *to = ctx;

    write_say(to->line, to->ctx, false, "%s", s);
}

void write_nsc_lines(write_line_t line, void *ctx)
{
    if (w.heard) {
        write_say(line, ctx, false, T("NSC signal, back"));
        bytes_say(line, ctx, false, "ID %s", w.heard_id, NSC_ID);
        write_say(line, ctx, true, T("An NSC card or a written blank. It cannot be written."));
        if (!memcmp(w.heard_id, memory_id(), NSC_ID))
            write_say(line, ctx, false, T("It has the ID in memory."));
        return;
    }
    if (w.several) {
        write_say(line, ctx, true, T("Only the blank, please."));
        if (w.found)
            bytes_say(line, ctx, false, T("UID %s"), w.id.uid, w.id.uid_len);
        if (w.one.why == SEVERAL_OTHER)
            bytes_say(line, ctx, false, T("Also %s"), w.one.other.uid, w.one.other.uid_len);
        else
            write_say(line, ctx, false, T("A collision."));
        return;
    }
    write_say(line, ctx, false, "%s, %s", w.blank ? T("NSCK blank") : T("Not an NSCK"), card_side_name(w.reader));
    bytes_say(line, ctx, false, T("UID %s"), w.id.uid, w.id.uid_len);
    sink_t to = {line, ctx};
    if (w.asked)
        iso_rats_say(&w.rats, rats_line, &to);
    if (!w.blank) {
        write_say(line, ctx, true, T("Only an NSCK blank takes this card."));
        return;
    }
    if (w.reader != BACK) {
        write_say(line, ctx, true, T("Put the blank on the back."));
        return;
    }
    bytes_say(line, ctx, false, T("ID to write %s"), memory_id(), NSC_ID);
    static const uint8_t none[NSC_FRAME];
    if (w.back != B_NONE && memcmp(w.page, none, NSC_FRAME))
        bytes_say(line, ctx, false, T("Holds frame bytes %s"), w.page, NSC_FRAME);
    if (w.back == B_SAME)
        write_say(line, ctx, true, T("Already holds this frame."));
    else
        write_say(line, ctx, false, T("A blank can be written once."));
}

static void answer_lines(write_line_t line, void *ctx)
{
    write_say(line, ctx, false, T("Tries %u"), w.pairs);
    for (uint32_t i = 0; i < w.pairs; i++) {
        char first[24], second[24];

        iso_answer_say(&w.answer[i][0], first, sizeof first);
        iso_answer_say(&w.answer[i][1], second, sizeof second);
        write_say(line, ctx, false, "%u: 03 %s, 04 %s", (unsigned)(i + 1), first, second);
    }
}

void write_nsc_finish_lines(write_line_t line, void *ctx)
{
    if (wr.result == WRITE_COMPLETE) {
        if (w.stored) {
            write_say(line, ctx, false, T("Frame stored. NSCK-III: not confirmed on a reader."));
        } else {
            write_say(line, ctx, false, T("Copy complete."));
            bytes_say(line, ctx, false, T("ID %s read back."), w.heard_id, NSC_ID);
        }
        answer_lines(line, ctx);
        return;
    }
    write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
    if (write_cut_short())
        write_say(line, ctx, false, T("WRITE again to finish."));
    if (w.back == B_OTHER)
        bytes_say(line, ctx, false, T("Read %s"), w.page, NSC_FRAME);
    if (w.sent && !(w.acked[0] && w.acked[1]))
        write_say(line, ctx, false, T("Not both halves were acknowledged."));
    if (w.sent)
        answer_lines(line, ctx);
}

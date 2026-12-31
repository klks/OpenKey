/* SPDX-License-Identifier: MIT */
/* 125 kHz tags onto a T5577, EM4100 also onto a K8678, ID8211 or EM4305. docs/WRITE.md,
 * docs/spec/lf_125k.md section 5, lf_formats.md, k8678.md. Nothing answers a write to a T5577:
 * what counts is the number heard after the field has been off, or for T5577 content the blocks
 * read back. A K8678 or ID8211 for another carrier is written there, by the same sessions. */
#include <string.h>

#include "em4100.h"
#include "em4305.h"
#include "hitags.h"
#include "lf_fdxb.h"
#include "lf_buffers.h"
#include "lf_edges.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "lf_rhythm.h"
#include "memcard.h"
#include "plat.h"
#include "reading.h"
#include "settings.h"
#include "t5577.h"
#include "text.h"
#include "write_em.h"
#include "write_int.h"
#include "write_lfx.h"

#define GAP_MS         6u   /* carrier off */
#define SETTLE_MS      100u
#define LISTEN_MS      250u
#define FDXB_LISTEN_MS 130u /* more than three frames */
#define PROGRAM_MS     25u  /* carrier after a write frame */
#define ASK_TRIES      3u
#define HTS_OFF_MS     21u   /* 20 whole ms: a K8678 restarts, 5 ms did not do */
#define HTS_END_MS     1000u /* no session takes so long */
#define HTS_TRIES      3u
#define HTS_TRIES_FAR  5u    /* of step 2 elsewhere than at 125 */
#define BLIND_LISTENS 3u /* for the number, before anything is written */
#define BLIND_CHECKS  3u /* times the new one has to be heard */
#define GO_LISTENS     3u    /* before a T5577 counts as not the one looked at */
#define HTS_ASKS       3u    /* sessions without a UID before it is no Hitag */
#define HTS_PASSWORDS  4u    /* sessions of step 1 with a password refused */
#define SEAL_TRIES     3u
#define OPEN_MOST      (T55_PASSWORDS + 1u) /* the known ones and the user's own */

typedef enum { F_OFF, F_SETTLE, F_LISTEN, F_ASK, F_ANSWER, F_BLOCK, F_BLOCK_ANSWER, F_WRITE, F_SENT, F_HTS_OFF, F_HTS_RUN, F_FAR, F_KNOW, F_WARM, F_EM } step_t;
/* why a tag that answered as a Hitag is not written */
typedef enum { HT_NONE, HT_FITS, HT_OTHER_KIND, HT_PASSWORD, HT_SILENT, HT_UNCLEAR } hitag_t;
typedef enum { FOR_LOOK, FOR_GO, FOR_CHECK } purpose_t;

/* what a tag sends, or is to send; compared whole */
typedef struct {
    uint8_t kind; /* card_kind_t, CARD_NONE: no number */
    uint8_t b[11];
    uint16_t periods; /* EM4100 */
} number_t;

/* locking, after the data: block 7, then block 0 with the password bit */
typedef enum { SEAL_NONE, SEAL_WORD, SEAL_BIT, SEAL_UNDO } seal_t;

static struct {
    step_t step;
    purpose_t purpose;
    uint32_t t, lost_at, frame, tries, khz;
    bool on, lost;
    /* a T5577 with a password: 0: written or opened without; else open[round - 1] goes first */
    uint8_t round, nopen;
    uint32_t open[OPEN_MOST];
    bool opening, opened; /* opening: only block 0, plain then with passwords, until the tag answers */
    /* a tag was heard at another carrier: as a Hitag there; it goes the password way all the same */
    bool far_hitag, far_heard;
    bool relook; /* listening at 125 again, the far look done */
    uint32_t opened_with;
    /* the password it is to get */
    bool lock, sealable, locked;
    uint8_t seal, seal_tries; /* seal_t */
    bool standin, bit_sent;   /* block 0 may be T55_TEMP_CONFIG; the password bit went out */
    number_t want;            /* wanted() at the start: the card may change */
    uint32_t password;
    /* of the listening under way */
    number_t got;
    bool signal; /* HID or FDX-B waves, a number or not */
    /* T5577 content: it is compared block by block */
    bool raw, equal; /* equal: blocks 0..n of the tag are those below */
    uint8_t at;      /* block being read */
    t55_ref_t ref;
    /* step 1 */
    bool t55, had_t55, had_signal;
    number_t blank;
    uint32_t word; /* its production data */
    uint32_t block[1 + T55_DATA_MOST], n;
    bool em, em_asked, em_unread; /* an EM4305; step 1 has asked; it may be one, not read */
    /* a Hitag blank: as step 1 found it */
    uint8_t hitag, hts_tries, unheard; /* hitag_t; sessions without a UID */
    bool second, seen, sent;           /* password; a UID came; data went out */
    bool answered;                     /* something did, no UID decoded */
    uint32_t uid, config, proof;
    uint16_t hk;                       /* carrier of the Hitag sessions */
    bool once;                         /* elsewhere than at 125: one session was whole */
    uint32_t old[2];                   /* its pages 4 and 5 */
    uint8_t hitag125;                  /* an unclear one at 125, while the others are asked */
    number_t blank125;                 /* and what it sends there */
    /* blind (hitags.h): listens of one kind so far, and a K8678's configuration was heard */
    uint8_t listens;
    bool selected;
    bool wrote, again; /* T5577 frames went out; a blank that was lost is recognised anew */
    uint8_t gos;       /* listens of step 2 before the frames */
} f;

static struct {
    bool run;
    uint8_t n;
    uint32_t t;
} ask;

/* the decoders are in rd_lfm: a write and a read are never on together */
static lf_rhythm_t rhythm;

static void number_em(number_t *n, const uint8_t *id, uint32_t periods)
{
    memset(n, 0, sizeof *n);
    n->kind = CARD_EM4100;
    memcpy(n->b, id, EM4100_ID);
    n->periods = (uint16_t)periods;
}

static void number_hid(number_t *n, uint64_t bits)
{
    memset(n, 0, sizeof *n);
    n->kind = CARD_HID;
    memcpy(n->b, &bits, sizeof bits);
}

static void number_fdxb(number_t *n, uint64_t data, uint32_t app)
{
    memset(n, 0, sizeof *n);
    n->kind = CARD_FDXB;
    memcpy(n->b, &data, sizeof data);
    memcpy(n->b + sizeof data, &app, 3);
}

static bool same(const number_t *a, const number_t *b)
{
    return a->kind == b->kind && a->periods == b->periods && !memcmp(a->b, b->b, sizeof a->b);
}

static uint32_t wanted_periods(void)
{
    return memcard()->periods ? memcard()->periods : 64u;
}

/* what the card in memory is to send */
static number_t wanted(void)
{
    const card_t *c = memcard();
    number_t n;

    if (c->kind == CARD_HID)
        number_hid(&n, c->hid);
    else if (c->kind == CARD_FDXB)
        number_fdxb(&n, card_fdxb_data(c), c->fdx_app);
    else
        number_em(&n, c->em_id, wanted_periods());
    return n;
}

static void carrier(bool on, uint32_t now)
{
    if (on == f.on)
        return;
    if (on) {
        for (uint32_t r = 0; r < FM_READERS; r++)
            fm_power(r, false);
        plat_lf_on(f.khz);
    } else {
        plat_lf_off();
        f.t = now;
    }
    f.on = on;
}

bool write_lf_held(void)
{
    return (f.step == F_HTS_RUN && plat_lf_held()) || f.step == F_SENT || f.standin ||
           (f.step == F_EM && f.purpose == FOR_GO && write_em_sending());
}

void write_lf_abort(void)
{
    write_em_abort();
    t55_lock_close();
    hts_lock_close();
    if (f.on)
        plat_lf_off();
    f.on = false;
}

/* one session, from a field that has been off */
static void hts_start(bool write, bool second, uint32_t khz, uint32_t now)
{
    hts_write_begin(&rd_lfm.hts_write, write, second);
    rd_lfm.hts_write.khz = (uint16_t)khz;
    for (uint32_t r = 0; r < FM_READERS; r++)
        fm_power(r, false);
    plat_lf_hts_write(&rd_lfm.hts_write);
    f.on = true;
    f.t = now;
}

void write_lf_ask(uint32_t now)
{
    memset(&ask, 0, sizeof ask);
    ask.t = now;
}

int write_lf_asked(uint32_t now)
{
    if (!ask.run) {
        if (now - ask.t >= HTS_OFF_MS) {
            hts_start(false, false, 125, now);
            ask.run = true;
            ask.t = now;
        }
        return 0;
    }
    if (plat_lf_hts_busy()) {
        if (now - ask.t < HTS_END_MS)
            return 0;
        plat_lf_kill();
        f.on = false;
        return -1;
    }
    plat_lf_off();
    f.on = false;
    if (rd_lfm.hts_write.end != HTW_NO_TAG || rd_lfm.hts_write.answered)
        return -1;
    if (++ask.n >= HTS_ASKS)
        return 1;
    ask.run = false;
    ask.t = now;
    return 0;
}

static bool known(uint32_t block)
{
    return memcard()->t55_known >> (T55_PAGE0 + block) & 1;
}

/* blocks 0..n of a T5577 in memory; n stays 0 if they may not or cannot be written */
static void take_content(void)
{
    const card_t *c = memcard();
    uint32_t n = known(0) ? t55_content(c->t55[T55_PAGE0]) : 0;

    for (uint32_t i = 1; i <= n; i++) {
        if (!known(i))
            return;
    }
    f.n = n;
    memcpy(f.block, c->t55 + T55_PAGE0, (n + 1) * sizeof f.block[0]);
}

/* why not, one line each */
static void content_lines(write_line_t line, void *ctx)
{
    const card_t *c = memcard();
    uint32_t block0 = c->t55[T55_PAGE0];

    if (!known(0)) {
        write_say(line, ctx, true, T("Block 0 is unknown."));
        return;
    }
    if (block0 & T55_PWD_MODE)
        write_say(line, ctx, true, T("Password mode: not copied."));
    if (block0 & ~T55_NAMED)
        write_say(line, ctx, true, T("Unknown settings bits."));
    if (!t55_periods(block0))
        write_say(line, ctx, true, T("Coding or rate not copied."));
    if (!(block0 >> 5 & 7))
        write_say(line, ctx, true, T("It sends no data blocks."));
    for (uint32_t i = 1; i <= (block0 >> 5 & 7); i++) {
        if (!known(i))
            write_say(line, ctx, true, T("Block %u is unknown."), (unsigned)i);
    }
}

/* carrier off and on, then listen: at 134.2 kHz first, then at 125 */
static void listen_for(purpose_t p, uint32_t now)
{
    carrier(false, now);
    f.purpose = p;
    /* content has no number; a tag for another carrier is heard there only */
    f.khz = f.hk != 125 ? f.hk : (f.raw || f.opening || f.seal == SEAL_WORD) && p == FOR_CHECK ? 125 : LF_FDXB_KHZ;
    memset(&f.got, 0, sizeof f.got);
    f.signal = f.equal = false;
    f.t = now;
    f.step = F_OFF;
}

void write_lf_look(uint32_t now)
{
    reading_lend_lf();
    memset(&f, 0, sizeof f);
    f.hk = 125;
    f.raw = card_is_t55_content(memcard()); /* T5577, SID, GID */
    if (f.raw)
        take_content();
    listen_for(FOR_LOOK, now);
}

/* the blank already sends what is in memory, at the same rate */
static bool right(const number_t *n)
{
    number_t w = f.want.kind != CARD_NONE ? f.want : wanted();

    return same(n, &w);
}

/* why this card does not go onto the blank found; NULL: it does */
static const char *hitag_refusal(void)
{
    const card_t *c = memcard();

    switch (f.hitag) {
    case HT_PASSWORD:
        return T("Its password is not known.");
    case HT_SILENT:
        return T("It does not answer steadily.");
    case HT_OTHER_KIND:
        return T("This Hitag tag cannot be written.");
    case HT_UNCLEAR:
        return T("It did not answer clearly.");
    default:
        break;
    }
    if (c->kind != CARD_EM4100)
        return T("Only EM4100 numbers fit this blank.");
    if (wanted_periods() != 64)
        return T("Only 64 periods per bit fit it.");
    if (hts_config_locked(f.config))
        return T("Its pages 4 and 5 are locked.");
    if (!hts_config_sends(f.config))
        return T("Its settings do not send it.");
    return NULL;
}

/* why this card does not go onto the EM4305 found; NULL: it does */
static const char *em_refusal(void)
{
    uint32_t type = write_em_type();

    if (type != 9 && type != 8)
        return T("This EM4x05 chip is not written.");
    if (memcard()->kind != CARD_EM4100)
        return T("Only EM4100 numbers fit this blank.");
    if (wanted_periods() != 64)
        return T("Only 64 periods per bit fit it.");
    return NULL;
}

/* the password a written T5577 is to get; false: none */
static bool lock_wanted(uint32_t *password)
{
    uint32_t mode = settings_get(SET_PASSWORD), own;

    settings_own(&own);
    *password = mode == PASSWORD_OWN ? own : PASSWORD_MAKER_VALUE;
    return !wr.erase && mode != PASSWORD_OFF;
}

static bool already(void)
{
    uint32_t password;

    if (f.em && wr.erase)
        return write_em_blank();
    if (wr.erase && !f.t55 && !f.hitag) /* it may have a password */
        return false;
    bool same_already = f.raw ? f.t55 && f.equal : f.blank.kind != CARD_NONE && right(&f.blank);
    /* one that answers as a T5577 has no password yet */
    return same_already && !(f.t55 && lock_wanted(&password) && !(f.raw && f.n >= T55_DATA_MOST));
}

const uint8_t *write_lf_unasked(void)
{
    return !f.raw && !f.t55 && !f.had_t55 && !f.far_heard && !f.hitag && !f.em && !f.em_unread && !f.had_signal && memcard()->kind == CARD_EM4100 && wanted_periods() == 64 &&
                   f.blank.kind == CARD_EM4100 && f.blank.periods == 64 && !already()
               ? f.blank.b
               : NULL;
}

/* a blank that answers no T5577 question: heard at no other carrier; then it is listened to, and
 * last asked as a Hitag */
static void elsewhere(uint32_t now)
{
    if (f.far_heard) { /* it is heard there itself */
        listen_for(FOR_GO, now);
        return;
    }
    carrier(false, now);
    f.purpose = FOR_GO;
    lfx_far_begin(now);
    f.step = F_FAR;
}

static void hitag_again(uint32_t now);

/* the lock for f.block, with the passwords to open with and to set; false: not written */
static bool lock_target(void)
{
    if (!t55_lock_open(f.block[0], f.block + 1, f.n))
        return false; /* no setting for its rate */
    /* to open with: the maker's, the user's own, the other known ones */
    f.nopen = 0;
    f.open[f.nopen++] = t55_passwords[0];
    uint32_t own;
    if (settings_get(SET_PASSWORD) == PASSWORD_OWN && settings_own(&own)) {
        t55_lock_own(own);
        uint32_t i = 0;
        while (i < T55_PASSWORDS && t55_passwords[i] != own)
            i++;
        if (i == T55_PASSWORDS)
            f.open[f.nopen++] = own;
    }
    for (uint32_t i = 1; i < T55_PASSWORDS; i++)
        f.open[f.nopen++] = t55_passwords[i];
    f.lock = lock_wanted(&f.password);
    f.sealable = f.lock && t55_lock_seal(f.password);
    return true;
}

/* the same for the one frame that opens: block 0 of the blank read */
static void lock_opening(void)
{
    static const uint32_t zero[T55_DATA_MOST];
    uint32_t own;

    t55_lock_open(T55_EMPTY_CONFIG, zero, T55_DATA_MOST);
    if (settings_get(SET_PASSWORD) == PASSWORD_OWN && settings_own(&own))
        t55_lock_own(own);
}

const char *write_lf_go(uint32_t now)
{
    const card_t *c = memcard();

    if (wr.forbidden)
        return f.hitag || (f.raw && !f.n) ? T("this content cannot be written") : T("nothing to write");
    f.want = wanted();
    f.standin = f.bit_sent = false;
    if (f.em) {
        uint64_t frame = em4100_frame(c->em_id);
        if (wr.erase)
            write_em_erase(now);
        else
            write_em_go((uint32_t)(frame >> 32), (uint32_t)frame, now);
        f.lost = false;
        f.gos = 0;
        f.purpose = FOR_GO;
        f.step = F_EM;
        wr.state = WRITE_WRITING;
        wr.confirm = wr.stop = false;
        return NULL;
    }
    if (f.hitag) {
        uint64_t frame = em4100_frame(c->em_id);
        if (!hts_lock_open(f.uid, f.config, f.proof, (uint32_t)(frame >> 32), (uint32_t)frame, f.hk))
            return T("this card cannot be written yet");
        f.lost = f.sent = false;
        f.hts_tries = 0;
        wr.state = WRITE_WRITING;
        wr.confirm = wr.stop = false;
        f.purpose = FOR_GO;
        if (hts_blind(f.hk)) { /* its number first */
            f.listens = 0;
            f.second = false;
            listen_for(FOR_GO, now);
        } else {
            hitag_again(now);
        }
        return NULL;
    }
    f.opening = !f.had_t55 && (wr.erase || f.far_heard);
    if (f.opening && wr.erase) { /* opened first, then emptied as a T5577 */
        f.raw = true;
        f.n = T55_DATA_MOST;
        memset(f.block, 0, sizeof f.block);
        f.block[0] = T55_EMPTY_CONFIG;
    } else if (f.raw) {
        /* taken at the look; the card has not changed since */
    } else if (c->kind == CARD_HID) {
        f.block[0] = T55_HID_CONFIG;
        f.n = HID_WORDS;
        hid_frame(c->hid, f.block + 1);
    } else if (c->kind == CARD_FDXB) {
        f.block[0] = T55_FDXB_CONFIG;
        f.n = FDXB_WORDS;
        fdxb_frame(card_fdxb_data(c), c->fdx_app, f.block + 1);
    } else {
        uint64_t frame = em4100_frame(c->em_id);
        f.block[0] = t55_em4100_config(wanted_periods());
        f.n = 2;
        f.block[1] = (uint32_t)(frame >> 32);
        f.block[2] = (uint32_t)frame;
    }
    if (!lock_target())
        return T("this card cannot be written yet");
    if (f.opening)
        lock_opening();
    f.seal = SEAL_NONE;
    f.opened = f.locked = false;
    f.lost = f.wrote = f.again = false;
    f.frame = f.gos = 0;
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    if (f.had_t55)
        listen_for(FOR_GO, now);
    else
        elsewhere(now);
    return NULL;
}

/* edges to the decoders of the listening */
static void listen(bool decode)
{
    lf_drain_t d;
    uint16_t e;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (!decode || f.got.kind != CARD_NONE)
            continue;
        uint8_t id[EM4100_ID];
        uint32_t periods, app;
        uint64_t data;
        if (f.khz == LF_FDXB_KHZ) {
            if (fdxb_edge(&rd_lfm.fdx, e & ~LF_HIGH, &data, &app))
                number_fdxb(&f.got, data, app);
            continue;
        }
        bool far = f.khz > LF_FDXB_KHZ; /* the rhythm counts in us at 125 */
        uint32_t us = e & ~LF_HIGH, as125 = far ? us * f.khz / 125u : us;
        lf_rhythm_edge(&rhythm, (uint16_t)(as125 > 0x7FFFu ? 0x7FFFu : as125));
        if (!far && hid_edge(&rd_lfm.at.hid, e, &data))
            number_hid(&f.got, data);
        else if (em4100_edge(&rd_lfm.at.em, e & ~LF_HIGH, id, &periods))
            number_em(&f.got, id, periods);
    }
}

static void ready_to_show(uint32_t now)
{
    carrier(false, now);
    t55_lock_close();
    wr.forbidden = already() || (f.em          ? (wr.erase ? write_em_type() != 9 : em_refusal() != NULL)
                                 : f.em_unread ? true /* no frame to what may be an EM4305 */
                                 : f.hitag     ? hitag_refusal() != NULL
                                               : f.raw && !f.n);
    wr.state = WRITE_READY;
}

static void begin_frames(uint32_t round)
{
    f.round = (uint8_t)round;
    f.frame = 0;
    f.step = F_WRITE;
}

/* block 0 is not Manchester: block 7 cannot be read back under it, nor the lock be asked for */
static bool unasked_coding(void)
{
    return !t55_periods(f.block[0]);
}

static uint32_t frames(void)
{
    if (f.seal == SEAL_UNDO) /* plain, and with the password if the bit may be set */
        return f.bit_sent ? 2u : 1u;
    if (f.seal)
        return unasked_coding() ? 2u : 1u;
    if (f.opening)
        return 1u;
    return f.round ? f.n + 2u : f.n + 1u;
}

static bool send_frame(void)
{
    if (f.seal == SEAL_WORD || f.seal == SEAL_BIT) {
        if (f.frame) { /* under a readable block 0; a locked tag does not take it */
            f.standin = true;
            return plat_lf_write(0, T55_TEMP_CONFIG, NULL);
        }
        f.bit_sent |= f.seal == SEAL_BIT;
        return f.seal == SEAL_WORD ? plat_lf_write(T55_DATA_MOST, f.password, NULL)
                                   : plat_lf_write(0, f.block[0] | T55_PWD_MODE, NULL);
    }
    if (f.seal == SEAL_UNDO)
        return plat_lf_write(0, f.block[0], f.frame ? &f.password : NULL);
    if (f.opening)
        return plat_lf_write(0, T55_EMPTY_CONFIG, f.round ? &f.open[f.round - 1u] : NULL);
    if (f.round && !f.frame)
        return plat_lf_write(0, f.block[0], &f.open[f.round - 1u]);
    uint32_t i = f.frame - (f.round ? 1u : 0u);
    uint32_t block = i == f.n ? 0 : i + 1; /* the setting last */
    return plat_lf_write(block, f.block[block], NULL);
}

/* the field off and on, then the frames of this part of the lock */
static void seal_frames(seal_t part)
{
    if (f.seal != part)
        f.seal_tries = 0;
    f.seal = (uint8_t)part;
    carrier(false, f.t);
    f.khz = 125;
    f.step = F_WARM;
}

/* the data is in the tag and read back */
static void written(uint32_t now)
{
    if (f.sealable) {
        f.lost = false;
        f.t = now;
        seal_frames(SEAL_WORD);
    } else {
        write_end(WRITE_COMPLETE, NULL);
    }
}

/* what was heard after a part of the lock, or after its undoing */
static void seal_heard(bool anything, uint32_t now)
{
    bool number = f.got.kind != CARD_NONE && right(&f.got);

    if (f.seal == SEAL_UNDO) { /* "Written" only if the number is heard */
        if (number)
            write_end(WRITE_UNFINISHED, T("Written, but not locked."));
        else if (++f.seal_tries < SEAL_TRIES) {
            f.t = now;
            seal_frames(SEAL_UNDO);
        } else
            write_end(WRITE_UNFINISHED, T("Not finished. WRITE again repairs it."));
        return;
    }
    bool ok = f.seal == SEAL_WORD ? f.t55 && f.equal : !f.t55 && (f.raw ? anything : number);

    if (ok && f.seal == SEAL_WORD) {
        f.lost = false;
        f.t = now;
        seal_frames(SEAL_BIT);
        return;
    }
    if (ok) {
        f.locked = true;
        write_end(WRITE_COMPLETE, NULL);
        return;
    }
    if (!anything && !wr.stop) { /* it may come back */
        if (!f.lost) {
            f.lost = true;
            f.lost_at = now;
        }
        if (now - f.lost_at < WRITE_REMOVED_MS) {
            listen_for(FOR_CHECK, now);
            return;
        }
    } else if (!wr.stop && ++f.seal_tries < SEAL_TRIES) {
        f.lost = false;
        f.t = now;
        seal_frames((seal_t)f.seal);
        return;
    }
    if (f.standin) {
        f.t = now;
        seal_frames(SEAL_UNDO);
    } else if (!anything) {
        write_end(WRITE_UNFINISHED, T("Written, lock not confirmed."));
    } else {
        write_end(WRITE_UNFINISHED, f.seal == SEAL_WORD || f.t55 ? T("Written, but not locked.")
                                                                 : T("Written, lock not confirmed."));
    }
}

/* what step 1 says of what was heard and asked */
static void look_done(uint32_t now)
{
    bool number = f.blank.kind != CARD_NONE;
    bool anything = number || f.signal || f.t55 || lf_rhythm_found(&rhythm) != RHYTHM_NONE;

    /* neither a T5577 nor a Hitag: is it an EM4305? A new one may send nothing */
    if (f.hk == 125 && !f.em_asked && !f.t55 && !f.hitag) {
        f.em_asked = true;
        carrier(false, now);
        write_em_look(now);
        f.step = F_EM;
        return;
    }
    /* asked as a Hitag, where that is the way, and none, or none that could be made out: the other
     * carriers. A tag for one of them may be half heard at 125 */
    bool unclear = f.hitag == HT_SILENT || f.hitag == HT_UNCLEAR || f.hitag == HT_PASSWORD;
    if (!f.t55 && !f.em && !f.em_unread && (!f.hitag || unclear)) {
        f.hitag125 = unclear ? f.hitag : HT_NONE;
        f.blank125 = f.blank;
        if (lfx_far_look(anything || unclear, unclear, now))
            return;
    }
    if (f.hitag || f.em || f.em_unread)
        ready_to_show(now);
    else if (!anything)
        write_end_for(WRITE_NONE, WHY_NO_BLANK_BACK);
    else /* one with a password may send content that is no number */
        ready_to_show(now);
}

bool write_lf_unheard(void)
{
    return f.blank125.kind == CARD_NONE && !f.hitag125 && !f.far_hitag;
}

void write_lf_relook(uint32_t now)
{
    f.relook = true;
    listen_for(FOR_LOOK, now);
    f.khz = 125; /* not 134.2 */
}

bool write_lf_far_password(void)
{
    f.far_heard = !f.had_t55 && f.blank125.kind != CARD_NONE && !f.hitag125 && !f.far_hitag;
    return f.far_heard;
}

void write_lf_far_none(uint32_t now)
{
    f.hitag = f.hitag125; /* nothing proven elsewhere: what was found at 125 stands */
    f.blank = f.blank125;
    look_done(now); /* the far look is not made twice */
}

/* the next session with a Hitag, after the field has been off */
static void hitag_again(uint32_t now)
{
    carrier(false, now);
    f.t = now;
    f.step = F_HTS_OFF;
}

static void far_looked(bool proven, uint32_t now);
static void not_looked(void);

/* a session of step 1 is over */
static void hitag_looked(uint32_t now)
{
    const hts_write_t *w = &rd_lfm.hts_write;

    f.seen |= w->end != HTW_NO_TAG;
    f.selected |= hts_blind(f.hk) && w->config == HTS_CONFIG_K8678;
    f.answered |= w->answered;
    if (w->end == HTW_DONE && f.hk != 125 && !f.once) { /* the far decoder is lenient: twice */
        f.once = true;
        f.uid = w->uid;
        f.config = w->config;
        f.proof = w->proof;
        memcpy(f.old, w->old, sizeof f.old);
        hitag_again(now);
        return;
    }
    if (w->end == HTW_DONE && f.hk != 125 &&
        (w->uid != f.uid || w->config != f.config || w->proof != f.proof || memcmp(w->old, f.old, sizeof f.old))) {
        f.hitag = HT_UNCLEAR;
    } else if (w->end == HTW_DONE) {
        f.uid = w->uid;
        f.config = w->config;
        f.proof = w->proof;
        f.hitag = hts_blind(f.hk) || w->proof == HTS_PROOF_K8678 || w->proof == HTS_PROOF_ID8211 ? HT_FITS
                                                                                               : HT_OTHER_KIND;
    } else if (!f.seen) {
        if (++f.unheard < HTS_ASKS) {
            hitag_again(now);
            return;
        }
        /* HT_NONE: no Hitag, what was found before stands. Else never a T5577 frame */
        f.hitag = f.answered ? HT_UNCLEAR : HT_NONE;
    } else if (w->end == HTW_NOT_BLANK) {
        f.hitag = HT_OTHER_KIND;
    } else if (w->end == HTW_PASSWORD && ++f.hts_tries < HTS_PASSWORDS) {
        f.second = !f.second; /* each of the two twice: a lost "01" looks like a refusal */
        hitag_again(now);
        return;
    } else if (w->end == HTW_PASSWORD) {
        f.hitag = HT_PASSWORD;
    } else if (++f.hts_tries < HTS_TRIES) {
        hitag_again(now);
        return;
    } else {
        f.hitag = HT_SILENT;
    }
    if (f.hk == 125 && !lfx_only()) {
        look_done(now);
        return;
    }
    if (hts_blind(f.hk) && f.hitag == HT_FITS) { /* and its number has to be heard here */
        f.listens = 0;
        listen_for(FOR_LOOK, now);
        return;
    }
    far_looked(f.hitag == HT_FITS, now);
}

/* a look at another carrier than 125 is over */
static void far_looked(bool proven, uint32_t now)
{
    if (!proven) {
        if (f.selected)
            lfx_far_unchecked();
        f.far_hitag |= f.hitag != HT_NONE;
        f.hitag = HT_NONE;
        f.hk = 125;
    }
    lfx_far_proved(proven, now);
    if (proven)
        ready_to_show(now);
}

void write_lf_prove(uint32_t khz, const uint8_t *id, uint32_t periods, uint32_t now)
{
    f.hk = (uint16_t)khz;
    if (id)
        number_em(&f.blank, id, periods);
    else if (f.hitag125)
        f.blank = f.blank125;
    else
        memset(&f.blank, 0, sizeof f.blank);
    f.t55 = f.had_t55 = f.had_signal = f.once = false;
    f.hts_tries = f.unheard = 0;
    f.second = f.seen = f.answered = f.selected = false;
    f.purpose = FOR_LOOK;
    hitag_again(now);
}

/* a session of step 2 is over */
static void hitag_written(uint32_t now)
{
    const hts_write_t *w = &rd_lfm.hts_write;

    f.sent |= w->sent;
    if (wr.stop) {
        write_end_stopped();
    } else if (w->end == HTW_DONE) {
        f.lost = false;
        f.listens = 0;
        listen_for(FOR_CHECK, now);
    } else if (w->end == HTW_NO_TAG) { /* it may come back */
        if (!f.lost) {
            f.lost = true;
            f.lost_at = now;
        }
        if (now - f.lost_at >= WRITE_REMOVED_MS)
            write_end_for(WRITE_UNFINISHED, WHY_NF_TAKEN);
        else
            hitag_again(now);
    } else if (w->end == HTW_OTHER) {
        if (f.sent)
            write_end(WRITE_UNFINISHED, T("Not finished: another tag."));
        else
            write_end_for(WRITE_NONE, WHY_NOT_LOOKED);
    } else if (++f.hts_tries < (f.hk == 125 ? HTS_TRIES : HTS_TRIES_FAR)) {
        f.lost = false;
        hitag_again(now);
    } else {
        if (w->end == HTW_REFUSED)
            write_end_for(WRITE_UNFINISHED, WHY_NF_REFUSED);
        else
            write_end(WRITE_UNFINISHED, w->end == HTW_PASSWORD ? T("Not finished: password refused.")
                                                               : T("Not finished: no steady answer."));
    }
}

static void not_looked(void)
{
    write_end_for(f.wrote ? WRITE_UNFINISHED : WRITE_NONE, f.wrote ? WHY_NF_NOT_LOOKED : WHY_NOT_LOOKED);
}

/* blind: what the tag sends by itself stands for the pages */
static void heard_blind(uint32_t now)
{
    bool number = f.got.kind == CARD_EM4100;

    if (f.purpose == FOR_LOOK) {
        if (number) {
            f.blank = f.got;
            far_looked(true, now);
        } else if (++f.listens < BLIND_LISTENS) {
            listen_for(FOR_LOOK, now);
        } else {
            far_looked(false, now);
        }
    } else if (f.purpose == FOR_GO) { /* before the frames: still the tag looked at */
        if (number && same(&f.got, &f.blank))
            hitag_again(now);
        else if (!number && ++f.listens < BLIND_LISTENS)
            listen_for(FOR_GO, now);
        else
            not_looked();
    } else if (number && right(&f.got)) { /* each of the three from a carrier off and on */
        if (++f.listens >= BLIND_CHECKS)
            write_end(WRITE_COMPLETE, NULL);
        else
            listen_for(FOR_CHECK, now);
    } else if (++f.hts_tries < HTS_TRIES_FAR) {
        f.second = !f.second; /* a password the tag did not take cannot be heard */
        f.purpose = FOR_GO;
        hitag_again(now);
    } else {
        write_end(WRITE_UNFINISHED, number ? T("Not finished: the number is not the new one.")
                                           : T("Not finished: no number heard from it."));
    }
}

/* the number after an EM4305 was written; its words are right */
static void em_heard(uint32_t now)
{
    if (f.got.kind != CARD_NONE && right(&f.got))
        write_end(WRITE_COMPLETE, NULL);
    else if (++f.gos < GO_LISTENS)
        listen_for(FOR_CHECK, now);
    else
        write_end(WRITE_UNFINISHED, f.got.kind != CARD_NONE ? T("Not finished: the number is not the new one.")
                                                            : T("Not finished: written, its number not heard."));
}

/* a number or a tag has been listened for, and asked where that was the way */
static void heard(uint32_t now)
{
    bool number = f.got.kind != CARD_NONE;
    bool anything = number || f.signal || f.t55 || lf_rhythm_found(&rhythm) != RHYTHM_NONE;

    if (hts_blind(f.hk)) {
        heard_blind(now);
        return;
    }
    switch (f.purpose) {
    case FOR_LOOK:
        if (f.relook) {
            f.relook = false;
            carrier(false, now); /* lfx switches its own from here */
            if (number || f.t55) {
                f.blank125 = f.got;
                f.had_t55 = f.t55;
                f.had_signal = f.signal;
            }
            lfx_relooked(number || f.t55, now);
            break;
        }
        f.blank = f.got;
        f.had_t55 = f.t55;
        f.had_signal = f.signal;
        /* no T5577, and an EM4100 number or no number: it may be a Hitag */
        if (!f.t55 && !f.signal && (!number || f.got.kind == CARD_EM4100)) {
            f.hts_tries = f.unheard = 0;
            f.second = f.seen = f.answered = false;
            hitag_again(now);
        } else {
            look_done(now);
        }
        break;
    case FOR_GO: {
        /* one that was lost may be half written: it need not send what it did */
        if (f.again && !anything) { /* gone again */
            listen_for(FOR_CHECK, now);
            break;
        }
        bool as_before = f.again                    ? !f.had_t55 || f.t55
                         : f.blank.kind != CARD_NONE ? same(&f.got, &f.blank) && (!f.had_t55 || f.t55)
                                                     : !number && (f.had_t55 ? f.t55 : f.signal || lf_rhythm_found(&rhythm) != RHYTHM_NONE);
        /* one listen may miss; another number is another card at once */
        bool other = number && f.blank.kind != CARD_NONE && !same(&f.got, &f.blank);
        if (!as_before && !other && wr.erase && f.had_t55 && !f.again && ++f.gos < GO_LISTENS) {
            listen_for(FOR_GO, now);
        } else if (!as_before && !other && wr.erase && f.had_t55 && !f.again && anything) {
            write_end(WRITE_NONE, !number && f.blank.kind != CARD_NONE ? T("Its number was not heard. Press OK again.")
                                                                       : T("The T5577 did not answer. Press OK again."));
        } else if (!as_before) {
            not_looked();
        } else if (f.had_t55) {
            f.lost = f.again = false;
            begin_frames(0);
        } else { /* the last thing before the frames: a Hitag there sends the same number */
            carrier(false, now);
            write_lf_ask(now);
            f.step = F_KNOW;
        }
        break;
    }
    default:
        if (f.em) {
            em_heard(now);
        } else if (f.seal) {
            seal_heard(anything, now);
        } else if (f.opening ? f.t55 : f.raw ? f.t55 && f.equal : number && right(&f.got)) {
            if (f.round && !f.had_t55) {
                f.opened = true;
                f.opened_with = f.open[f.round - 1u];
            }
            if (f.opening && !f.equal) { /* open: now all of it */
                f.opening = false;
                if (!wr.erase)
                    lock_target(); /* as at the start */
                f.had_t55 = true;
                f.lost = false;
                begin_frames(0);
            } else {
                written(now);
            }
        } else if (f.hitag && anything) {
            write_end(WRITE_UNFINISHED, T("Not finished: the number did not change."));
        } else if (!anything) { /* it may come back */
            if (!f.lost) {
                f.lost = true;
                f.lost_at = now;
            }
            if (now - f.lost_at >= WRITE_REMOVED_MS)
                write_end_for(WRITE_UNFINISHED, WHY_NF_TAKEN);
            else
                listen_for(FOR_CHECK, now);
        } else if (f.lost) { /* something is there again: is it the blank? */
            f.again = true;
            if (f.had_t55)
                listen_for(FOR_GO, now);
            else
                elsewhere(now);
        } else if (f.round < f.nopen && (f.opening || (!wr.erase && !f.opened))) { /* unchanged: it may have a password */
            begin_frames(f.round + 1u);
        } else if (f.opening) {
            write_end(WRITE_NONE, wr.erase ? T("Not erased: password not known, or no T5577.")
                                           : T("Not a T5577, or its password is not known. Not written."));
        } else {
            write_end(WRITE_UNFINISHED,
                      f.raw ? T("Not finished: the content is not the same.") : T("Not finished: the number did not change."));
        }
    }
}

void write_lf_step(uint32_t now)
{
    uint32_t word;

    if (wr.stop && f.step != F_SENT && f.step != F_HTS_RUN && f.step != F_EM) {
        if (!f.standin) {
            write_end_stopped();
            return;
        }
        /* a password bit that went out is checked first; else block 0 gets its value again */
        bool checking = f.seal == SEAL_BIT && f.step != F_WARM && !(f.step == F_WRITE && !f.frame);
        if (f.seal != SEAL_UNDO && !checking) {
            f.t = now;
            seal_frames(SEAL_UNDO);
        }
    }
    switch (f.step) {
    case F_HTS_OFF:
        if (now - f.t >= HTS_OFF_MS) {
            hts_start(f.purpose == FOR_GO, f.second, f.hk, now);
            f.step = F_HTS_RUN;
        }
        break;
    case F_HTS_RUN:
        if (plat_lf_hts_busy()) {
            if (now - f.t >= HTS_END_MS) {
                plat_lf_kill();
                f.on = false;
                write_end(WRITE_UNFINISHED, T("Not finished."));
            }
            break;
        }
        carrier(false, now); /* off already; the time counts from here */
        if (f.purpose == FOR_GO)
            hitag_written(now);
        else
            hitag_looked(now);
        break;
    case F_FAR: {
        int none = lfx_far_asked(now);
        if (none > 0)
            listen_for(FOR_GO, now);
        else if (none < 0)
            not_looked();
        break;
    }
    case F_KNOW: {
        int silent = write_lf_asked(now);
        if (silent > 0) {
            f.t = now;
            f.step = F_WARM;
        } else if (silent < 0) {
            not_looked();
        }
        break;
    }
    case F_WARM: /* the field on again, for the frames */
        if (!f.on && now - f.t >= GAP_MS) {
            carrier(true, now);
            f.t = now;
        } else if (f.on && now - f.t >= SETTLE_MS) {
            f.lost = f.again = false;
            begin_frames(0);
        }
        break;
    case F_EM:
        if (f.purpose == FOR_GO) {
            if (write_em_step(now) <= 0)
                break;
            if (wr.erase) /* the factory setting sends no number to hear */
                write_end(WRITE_COMPLETE, NULL);
            else
                listen_for(FOR_CHECK, now);
        } else {
            int one = write_em_looked(now);
            if (one) {
                f.em = one == 1;
                f.em_unread = one == 2;
                look_done(now);
            }
        }
        break;
    case F_OFF:
        if (now - f.t >= (f.hitag ? HTS_OFF_MS : GAP_MS)) {
            carrier(true, now);
            f.t = now;
            f.step = F_SETTLE;
        }
        break;
    case F_SETTLE:
        listen(false);
        if (now - f.t >= SETTLE_MS) {
            if (f.khz == LF_FDXB_KHZ) {
                fdxb_init(&rd_lfm.fdx);
            } else {
                em4100_init(&rd_lfm.at.em, f.khz);
                hid_init(&rd_lfm.at.hid);
                lf_rhythm_init(&rhythm);
            }
            f.t55 = false; /* of this listening */
            f.t = now;
            f.step = F_LISTEN;
        }
        break;
    case F_LISTEN:
        listen(true);
        if (f.got.kind == CARD_NONE && now - f.t < (f.khz == LF_FDXB_KHZ ? FDXB_LISTEN_MS : LISTEN_MS))
            break;
        if (f.khz == LF_FDXB_KHZ) {
            f.signal = rd_lfm.fdx.signal;
            if (f.purpose == FOR_CHECK && f.got.kind != CARD_NONE && right(&f.got)) {
                heard(now);
                break;
            }
            /* then 125 kHz, where other tags are heard and a T5577 is asked */
            carrier(false, now);
            f.khz = 125;
            f.step = F_OFF;
            break;
        }
        f.signal |= rd_lfm.at.hid.signal;
        if (f.hk != 125) { /* no T5577 frame at another carrier */
            heard(now);
            break;
        }
        /* step 1 asks every tag heard, for content also one that is not; step 2 only one that sends
         * no number; the check of content asks always */
        if ((f.purpose == FOR_LOOK &&
             (f.raw || f.got.kind != CARD_NONE || f.signal || lf_rhythm_found(&rhythm) != RHYTHM_NONE)) ||
            (f.purpose == FOR_GO && f.had_t55) ||
            (f.purpose == FOR_CHECK && (f.seal == SEAL_BIT ? !unasked_coding() : f.raw || f.opening || f.seal == SEAL_WORD))) {
            f.tries = 0;
            f.step = F_ASK;
        } else {
            heard(now);
        }
        break;
    case F_ASK:
        t55_rx_id(&rd_lfm.t55_rx);
        if (!plat_lf_read(1, 1)) {
            heard(now);
            break;
        }
        f.t = now;
        f.step = F_ANSWER;
        break;
    case F_ANSWER:
        if (lf_t55_answered(&rd_lfm.t55_rx, &word)) {
            f.t55 = f.purpose != FOR_GO || word == f.word;
            if (f.purpose != FOR_GO)
                f.word = word;
            /* now the blocks, or block 7 alone */
            if (f.purpose != FOR_GO && f.seal != SEAL_BIT && (f.seal == SEAL_WORD || (f.raw && f.n))) {
                f.ref = rd_lfm.t55_rx.ref;
                f.at = f.seal == SEAL_WORD ? T55_DATA_MOST : 0;
                f.tries = 0;
                f.step = F_BLOCK;
            } else {
                heard(now);
            }
        } else if (now - f.t >= T55_WINDOW_MS + (t55_rx_coming(&rd_lfm.t55_rx) ? T55_LATE_MS : 0)) {
            if (++f.tries < ASK_TRIES)
                f.step = F_ASK;
            else
                heard(now);
        }
        break;
    case F_BLOCK:
        t55_rx_block(&rd_lfm.t55_rx, &f.ref);
        if (!plat_lf_read(0, f.at)) {
            heard(now);
            break;
        }
        f.t = now;
        f.step = F_BLOCK_ANSWER;
        break;
    case F_BLOCK_ANSWER: {
        bool got = lf_t55_answered(&rd_lfm.t55_rx, &word);
        if (got && word == (f.seal == SEAL_WORD ? f.password : f.block[f.at])) {
            f.tries = 0;
            f.step = F_BLOCK;
            if (f.seal == SEAL_WORD || f.at++ >= f.n) {
                f.equal = true;
                heard(now);
            }
        } else if (got || now - f.t >= T55_WINDOW_MS + (t55_rx_coming(&rd_lfm.t55_rx) ? T55_LATE_MS : 0)) {
            /* another word may be what the tag sends by itself, the question unheard */
            if (++f.tries < ASK_TRIES)
                f.step = F_BLOCK;
            else
                heard(now);
        }
        break;
    }
    case F_WRITE:
        if (!send_frame()) {
            write_end(WRITE_UNFINISHED, T("Not finished."));
            break;
        }
        f.wrote = true;
        f.t = now;
        f.step = F_SENT;
        break;
    default:
        listen(false);
        if (plat_lf_busy()) {
            f.t = now;
        } else if (now - f.t >= PROGRAM_MS) {
            if (++f.frame < frames())
                f.step = F_WRITE;
            else
                listen_for(FOR_CHECK, now);
        }
    }
}

uint32_t write_lf_percent(void)
{
    if (f.step == F_EM)
        return f.purpose == FOR_GO ? write_em_percent() : 25u;
    if (f.step >= F_HTS_OFF)
        return f.purpose == FOR_GO ? 50u : 20u;
    if (f.seal)
        return 95u;
    return f.step >= F_WRITE ? 30u + f.frame * 60u / frames() : f.purpose == FOR_CHECK ? 90u : 10u;
}

lf_found_t write_lf_found(void)
{
    if (f.em)
        return LFT_EM4305;
    if (f.em_unread)
        return LFT_UNCLEAR;
    switch (f.hitag) {
    case HT_FITS:
        return LFT_HITAG;
    case HT_PASSWORD:
        return LFT_PASSWORD;
    case HT_OTHER_KIND:
        return LFT_KIND;
    case HT_SILENT:
    case HT_UNCLEAR:
        return LFT_UNCLEAR;
    default:
        return f.t55 ? LFT_T55 : LFT_OTHER;
    }
}

const uint8_t *write_lf_number(void)
{
    return f.blank.kind == CARD_EM4100 ? f.blank.b : NULL;
}

bool write_lf_already(void)
{
    return already();
}

const char *write_lf_uid(void)
{
    return wr.state == WRITE_IDLE ? "" : "lf";
}

static void number_line(write_line_t line, void *ctx, const char *what, const number_t *n)
{
    char text[2 * EM4100_ID + FDXB_DIGITS];
    uint64_t v;

    memcpy(&v, n->b, sizeof v);
    if (n->kind == CARD_HID) {
        if (hid_is_26(v))
            write_say(line, ctx, false, T("%s HID %u,%u"), what, (unsigned)hid_facility(v), (unsigned)hid_number(v));
        else {
            hid_hex(text, v);
            write_say(line, ctx, false, T("%s HID %s"), what, text);
        }
    } else if (n->kind == CARD_FDXB) {
        card_fdxb_digits(text, v & FDXB_NUMBER_MOST);
        write_say(line, ctx, false, T("%s FDX-B %03u %s"), what, (unsigned)(v >> 38) & 0x3FFu, text);
    } else {
        card_hex(text, n->b, EM4100_ID, 0);
        write_say(line, ctx, false, "%s EM4100 %s", what, text);
        if (n->periods != 64)
            write_say(line, ctx, false, T("%u periods per bit"), n->periods);
    }
}

/* what would be written */
static void new_lines(write_line_t line, void *ctx)
{
    const card_t *c = memcard();

    if (!f.raw) {
        number_t new = wanted();
        number_line(line, ctx, T("New"), &new);
        return;
    }
    if (!f.n) {
        content_lines(line, ctx);
        return;
    }
    write_say(line, ctx, false, T("New T5577 content"));
    write_say(line, ctx, false, T("%u block%s, settings %08lX"), (unsigned)f.n, f.n > 1 ? "s" : "",
              (unsigned long)f.block[0]);
    for (uint32_t i = f.n + 1; i < T55_DATA_MOST + 1; i++) {
        if (known(i) && c->t55[T55_PAGE0 + i]) {
            write_say(line, ctx, false, T("Blocks after %u are not copied."), (unsigned)f.n);
            break;
        }
    }
}

static void em_lines(write_line_t line, void *ctx)
{
    write_say(line, ctx, false, T("%s blank, back"), write_em_type() == 8   ? "EM4205"
                                                  : write_em_type() == 9 ? "EM4305"
                                                                         : T("EM4x05"));
    if (f.blank.kind != CARD_NONE)
        number_line(line, ctx, T("Now"), &f.blank);
    else
        write_say(line, ctx, false, T("No number on it"));
    if (already()) {
        write_say(line, ctx, false, T("It already has this number. Nothing to write."));
    } else if (em_refusal()) {
        write_say(line, ctx, true, "%s", em_refusal());
    } else {
        new_lines(line, ctx);
        write_say(line, ctx, false, T("Written: words 4, 5 and 6."));
        write_say(line, ctx, false, T("Stays: password, other words."));
        if (write_em_config() & EM4305_LOGIN_BITS)
            write_say(line, ctx, false, T("Its need for a login is removed."));
    }
}

void write_lf_lines(write_line_t line, void *ctx)
{
    if (f.em) {
        em_lines(line, ctx);
        return;
    }
    if (f.em_unread) {
        write_say(line, ctx, false, T("125 kHz tag, back"));
        if (f.blank.kind != CARD_NONE)
            number_line(line, ctx, T("Now"), &f.blank);
        write_say(line, ctx, true, T("It answers like an EM4305, but was not read. Not written."));
        write_say(line, ctx, false, T("Move it a little and press WRITE again."));
        return;
    }
    const char *name = f.t55 ? "T5577" : T("125 kHz tag");
    if (f.hitag)
        name = f.hitag != HT_FITS                              ? T("Hitag tag")
               : f.proof == HTS_PROOF_K8678 || hts_blind(f.hk) ? "K8678"
                                            : "ID8211";
    if (f.hk != 125)
        write_say(line, ctx, false, T("%s at %u kHz, back"), name, (unsigned)f.hk);
    else
        write_say(line, ctx, false, T("%s, back"), name);
    if (f.blank.kind != CARD_NONE)
        number_line(line, ctx, T("Now"), &f.blank);
    else
        write_say(line, ctx, false, T("No number on it"));
    if (already()) {
        write_say(line, ctx, false, T("It already has this %s. Nothing to write."), f.raw ? T("content") : T("number"));
        return;
    }
    if (f.hitag) {
        const char *why = hitag_refusal();
        if (why) {
            write_say(line, ctx, true, "%s", why);
            if (f.hitag == HT_UNCLEAR)
                write_say(line, ctx, false, T("Move it a little and press WRITE again."));
        } else {
            new_lines(line, ctx);
            write_say(line, ctx, false, T("Only its number is changed."));
            if (hts_blind(f.hk))
                write_say(line, ctx, false, T("Pages not readable: checked by number."));
        }
        return;
    }
    new_lines(line, ctx);
    uint32_t password;
    if (!wr.erase && !(f.raw && !f.n) && lock_wanted(&password)) {
        if (f.raw && f.n >= T55_DATA_MOST)
            write_say(line, ctx, false, T("No password: block 7 holds data."));
        else
            write_say(line, ctx, false, T("To be locked: %08lX"), (unsigned long)password);
    }
    if (f.t55)
        return;
    /* a T5577 answers in the coding it is set to, and only Manchester is understood */
    if (f.blank.kind == CARD_HID || f.blank.kind == CARD_FDXB || (f.blank.kind == CARD_NONE && f.had_signal))
        write_say(line, ctx, false, T("Cannot ask if it is a T5577."));
    else
        write_say(line, ctx, false, T("Not recognised as T5577. It may have a password."));
}

bool write_lf_opened(uint32_t *password)
{
    *password = f.opened_with;
    return f.opened;
}

void write_lf_finish_lines(write_line_t line, void *ctx)
{
    if (f.opened) {
        write_say(line, ctx, false, T("Opened with password %08lX"), (unsigned long)f.opened_with);
    }
    if (wr.result == WRITE_COMPLETE && f.raw) {
        write_say(line, ctx, false, T("Copy complete."));
        write_say(line, ctx, false, T("Blocks 0 to %u read back equal."), (unsigned)f.n);
    } else if (wr.result == WRITE_COMPLETE) {
        number_t n = wanted();
        write_say(line, ctx, false, T("Copy complete."));
        number_line(line, ctx, hts_blind(f.hk) ? T("Heard") : T("Read back"), &n);
    } else {
        write_say(line, ctx, wr.result == WRITE_UNFINISHED, "%s", wr.why ? wr.why : T("Not finished."));
    }
    if (f.locked)
        write_say(line, ctx, false, T("Locked with password %08lX"), (unsigned long)f.password);
    else if (wr.result == WRITE_COMPLETE && f.lock && !f.sealable)
        write_say(line, ctx, false, T("Not locked: block 7 holds data."));
}

/* SPDX-License-Identifier: MIT */
/* Ultralight and NTAG onto a tag of the same type: the user pages, and pages 0..2 of a changeable
 * one whose kind is recognised. docs/WRITE.md, docs/spec/ntag.md sections 7 to 9. */
#include <stdio.h>
#include <string.h>

#include "iso14443a.h"
#include "memcard.h"
#include "ntag.h"
#include "text.h"
#include "write_int.h"

#define TRIES 3u /* one page with the blank still there */

typedef enum {
    N_UP, N_FIND, N_SECOND, N_TYPE, M_VERSION, M_HEAD, N_READ,
    N_RATS, N_F0, N_FC, N_SIG, N_WAKE, N_PWD, /* the kind; nothing is written */
    G_SELECT, W_UID, W_CHECK, W_PUT, W_VERIFY, W_FINAL
} step_t;

/* changeable tags, section 7 (P) */
typedef enum { K_NONE, K_DIRECT, K_USCUID, K_NTAG21X, K_GEN1A, K_GEN1B, K_UL5, K_PASSWORD } kind_t;

TEXTS static const char kind_names[][TEXT_ROW(13)] = {"", "direct write", "USCUID-UL", "NTAG21x", "Gen1a", "Gen1b", "UL-5", "password"};
/* of CopyKEY copies, section 7 */
static const uint8_t copy_pwd[4] = {0xB6, 0xAA, 0x55, 0x8D};

static struct {
    step_t step;
    uint8_t reader, tries, round, rats_len;
    uint8_t type;            /* of the blank */
    bool revive, lost, same, stopped, not_tag;
    bool missing;            /* a reader without a chip in step 1 */
    bool locked, secured, mirror, page3; /* of the blank; page3: differs */
    uint16_t page, differ, good, total, refused;
    uint32_t lost_at;
    uint8_t kind, cfg1, internal;
    bool mikron, cfg1_known;
    bool uid_write, uid_sent, uid_ok, agreed; /* agreed: to a UID that goes once */
    uint8_t cand, uid_tries, auth_tries;
    uint8_t uidp[12];            /* pages 0..2 as they are to be */
    iso_id_t old;                /* the blank as step 1 saw it */
    /* "nt magic" */
    bool measure, measured;
    uint8_t version_len, rats_all, f0_len, fc_len, sig_len, head_len;
    int wake;
    uint8_t version[8], f0[16], fc[16], sig[32], pages[16];
    uint8_t rats[FM_RX_MAX];
    uint8_t todo[ISO_PLAN_BYTES]; /* a bit per page that differs */
    iso_id_t id;
    iso_find_t find;
    nt_field_t field;
    ntag_t tag;
} w;

static const card_t *mem(void)
{
    return memcard();
}

static const nt_info_t *image(void)
{
    return &nt_types[mem()->nt.type];
}

static bool todo(uint32_t page)
{
    return w.todo[page / 8] >> (page % 8) & 1;
}

static void set_todo(uint32_t page, bool differs)
{
    if (differs)
        w.todo[page / 8] |= (uint8_t)(1u << (page % 8));
    else
        w.todo[page / 8] &= (uint8_t)~(1u << (page % 8));
}

static bool writable(void)
{
    return image()->flags & NT_WRITE;
}

/* what a normal read gets, and what is checked before writing */
static bool complete(void)
{
    const nt_info_t *t = image();
    uint32_t last = mem()->nt.type == NT_ULC ? 43u : t->user_last;

    for (uint32_t p = 0; p <= last; p++) {
        if (!nt_page_known(mem(), p))
            return false;
    }
    return !t->cfg || mem()->nt.type == NT_ULC || (nt_page_known(mem(), t->cfg) && nt_page_known(mem(), t->cfg + 1u));
}

static bool same_type(void)
{
    return w.type == mem()->nt.type;
}

/* a Mikron blank that is no kind that can be told; with the card's UID it is a copy already */
static bool stranger(void);

static bool forbidden(void)
{
    return w.not_tag || !writable() || !complete() || nt_mirror_on(mem()) || !same_type() || w.locked ||
           w.secured || w.mirror || stranger();
}

static bool same_uid(const iso_id_t *id)
{
    return id->uid_len == mem()->id.uid_len && !memcmp(id->uid, mem()->id.uid, id->uid_len);
}

static bool stranger(void)
{
    return w.mikron && !w.kind && !same_uid(&w.id);
}

static bool uid_wanted(void)
{
    return w.kind && !same_uid(&w.id) && mem()->id.uid_len == 7;
}

void write_nt_look(uint32_t now)
{
    (void)now;
    memset(&w, 0, sizeof w);
    w.type = NT_UNKNOWN;
}

void write_nt_probe(uint32_t now)
{
    write_nt_look(now);
    w.measure = true;
}

static void none_found(void)
{
    write_end(WRITE_NONE, w.missing ? T("The reader does not answer.") : T("No blank found."));
}

static void look_over(void)
{
    write_fields_off();
    if (w.measure) {
        w.measured = true;
        wr.state = WRITE_IDLE;
        return;
    }
    w.uid_write = uid_wanted();
    wr.forbidden = forbidden();
    wr.state = WRITE_READY;
}

/* the pages of the blank that say something, in this order; 0: no more */
static uint32_t next_page(uint32_t page)
{
    const nt_info_t *t = &nt_types[w.type];
    bool ulc = w.type == NT_ULC;

    if (page == 0)
        return 2;
    if (page < t->user_last)
        return page + 1;
    if (page == t->user_last && t->dyn)
        return t->dyn;
    if (ulc)
        return page < 42 ? 42 : 0;
    if (t->cfg && page < t->cfg)
        return t->cfg;
    return t->cfg && page == t->cfg ? t->cfg + 1u : 0;
}

/* a page of the blank in step 1 */
static void seen(uint32_t page, const uint8_t d[4])
{
    const nt_info_t *t = &nt_types[w.type];

    if (page == 2) {
        w.internal = d[1];
        w.locked = d[2] || d[3];
    } else if (page == t->dyn && t->dyn) {
        w.locked |= d[0] || d[1] || d[2];
    } else if (page == 3) {
        w.page3 = nt_page_known(mem(), 3) && memcmp(d, mem()->data + 12, 4);
    } else if (page <= t->user_last) {
        bool differs = !nt_page_known(mem(), page) || memcmp(d, mem()->data + 4 * page, 4);
        set_todo(page, differs);
        w.differ += differs;
    } else if (w.type == NT_ULC) {
        w.secured = d[0] <= t->user_last; /* page 42: the first protected one */
    } else if (page == t->cfg + 1u) {
        w.cfg1 = d[0];
        w.cfg1_known = true;
    } else if (page == t->cfg) {
        w.secured = d[3] <= t->user_last;
        w.mirror = (t->flags & NT_MIRROR) && (d[0] >> 6) && d[2] > 3;
    }
}

static void revive(void)
{
    w.revive = true;
    w.field.stage = 0;
}

/* PWD_AUTH, only after CFG1 was read now and shows no limit: another tag may lie there */
static bool auth(void)
{
    uint8_t d[16], pack[2];

    return iso_read(w.reader, (uint8_t)(nt_types[w.type].cfg + 1u), d) && !(d[0] & 7) &&
           iso_nt_auth(w.reader, copy_pwd, pack);
}

/* while the UID is being checked: the new one, the old one, and between pages 0 and 1 */
static void next_candidate(void)
{
    w.cand = (uint8_t)((w.cand + 1u) % 3u);
    w.id = w.old;
    if (w.cand != 1) {
        memcpy(w.id.uid, w.uidp, 3);
        if (!w.cand)
            memcpy(w.id.uid + 3, w.uidp + 4, 4);
    }
}

/* the field again before the next exchange; false: not yet */
static bool revived(uint32_t now)
{
    if (!w.revive)
        return true;
    int r = nt_field_step(&w.field, now, w.reader, &w.id);
    if (r > 0) {
        w.revive = w.lost = false;
        if (wr.state == WRITE_WRITING && w.kind == K_PASSWORD && !auth()) {
            if (++w.auth_tries >= TRIES)
                write_end(WRITE_UNFINISHED, T("Not finished: the password was refused."));
            else
                revive();
        } else {
            w.auth_tries = 0;
        }
    } else if (r < 0) {
        if (!w.lost) {
            w.lost = true;
            w.lost_at = now;
        }
        if (w.step == W_CHECK)
            next_candidate();
    }
    if (w.lost && now - w.lost_at >= WRITE_REMOVED_MS)
        write_end(wr.state == WRITE_LOOKING ? WRITE_NONE : WRITE_UNFINISHED,
                  w.uid_sent && !w.uid_ok ? T("Not finished: UID may be half written.") : T("The blank was taken away."));
    return false;
}

/* what the RATS answer says: the ATS of "direct write", or a USCUID-UL's 16 configuration bytes */
static kind_t of_rats(void)
{
    static const uint8_t direct[10] = {0x0A, 0x78, 0x00, 0x81, 0x02, 0xDB, 0xA0, 0xC1, 0x19, 0x40};
    const uint8_t *c = w.rats;

    if (w.rats_len == sizeof direct && !memcmp(c, direct, sizeof direct))
        return K_DIRECT;
    /* byte 3: RATS answers with it; byte 6: pages 0..3 are written directly */
    if (w.rats_len == 16 && ((c[0] == 0x85 && !c[1]) || (c[0] == 0x7A && c[1] == 0xFF)) && c[3] == 0xA0 && c[6] == 0x0A)
        return K_USCUID;
    return K_NONE;
}

/* "NTAG21x": memory type in page FC, three zeros */
static bool is_fc(const uint8_t d[16])
{
    return d[0] <= 2 && !d[1] && !d[2] && !d[3];
}

static bool zero(const uint8_t *p, uint32_t n)
{
    while (n--) {
        if (*p++)
            return false;
    }
    return true;
}

/* the next probe after this one; a kind that is told ends them, except for "nt magic" */
static void probe(step_t next)
{
    if (w.kind && !w.measure) {
        look_over();
        return;
    }
    w.step = next;
    revive();
}

/* the password is the last thing tried: a right UID needs none, and a limit counts wrong ones */
static bool may_ask_password(void)
{
    return !w.measure && !w.kind && !forbidden() && !same_uid(&w.id) && mem()->id.uid_len == 7 && nt_types[w.type].pwd &&
           nt_types[w.type].cfg && w.cfg1_known && !(w.cfg1 & 7);
}

static void probe_step(uint32_t now)
{
    uint8_t d[FM_RX_MAX], cmd[2];

    if (w.step == N_WAKE) { /* the wake-up wants a tag that was not selected */
        int r = nt_field_step(&w.field, now, w.reader, NULL);
        if (r < 0) {
            write_end(WRITE_NONE, T("The reader does not answer.")); /* -1 without a UID: no chip */
        } else if (r > 0) {
            iso_lock_look(w.reader);
            w.wake = (int)iso_gen1a_wake(w.reader);
            iso_lock_close();
            if (w.wake && !w.kind)
                w.kind = w.wake == 1 ? K_GEN1A : K_GEN1B;
            probe(N_PWD);
        }
        return;
    }
    if (!revived(now))
        return;
    switch (w.step) {
    case M_VERSION:
        cmd[0] = 0x60;
        w.version_len = (uint8_t)iso_nt(w.reader, cmd, 1, d, sizeof w.version);
        memcpy(w.version, d, w.version_len);
        w.step = M_HEAD;
        revive();
        break;
    case M_HEAD:
        w.head_len = iso_read(w.reader, 0, w.pages) ? sizeof w.pages : 0;
        probe(N_RATS);
        break;
    case N_RATS: {
        cmd[0] = 0xE0;
        cmd[1] = 0x50;
        uint32_t n = iso_nt(w.reader, cmd, 2, d, sizeof d);
        w.rats_len = (uint8_t)(n > sizeof w.rats ? sizeof w.rats : n);
        memcpy(w.rats, d, w.rats_len);
        w.kind = (uint8_t)of_rats();
        if (!w.measure && !(same_type() && writable()))
            look_over(); /* named if it can be, nothing more is asked */
        else
            probe(N_F0);
        break;
    }
    case N_F0: /* a genuine tag has no such page */
        w.f0_len = iso_read(w.reader, 0xF0, w.f0) ? sizeof w.f0 : 0;
        if (w.f0_len || w.measure)
            probe(N_FC);
        else
            probe(N_SIG);
        break;
    case N_FC:
        w.fc_len = iso_read(w.reader, 0xFC, w.fc) ? sizeof w.fc : 0;
        if (!w.kind && w.f0_len && w.fc_len && is_fc(w.fc))
            w.kind = K_NTAG21X;
        probe(N_SIG);
        break;
    case N_SIG: /* UL-5 before its first write */
        if (w.measure || (w.mikron && w.id.uid[0] == 0xAA && w.id.uid[1] == 0x55)) {
            cmd[0] = 0x3C;
            cmd[1] = 0;
            w.sig_len = (uint8_t)iso_nt(w.reader, cmd, 2, d, sizeof w.sig);
            memcpy(w.sig, d, w.sig_len);
            if (!w.kind && w.id.uid[0] == 0xAA && w.id.uid[1] == 0x55 && w.sig_len == sizeof w.sig &&
                zero(w.sig, sizeof w.sig) && (!w.measure || nt_of_version(w.version) == NT_MIKRON))
                w.kind = K_UL5;
        }
        probe(N_WAKE);
        break;
    default: /* N_PWD */
        if (may_ask_password() && auth())
            w.kind = K_PASSWORD;
        look_over();
    }
}

static void look_step(uint32_t now)
{
    switch (w.step) {
    case N_UP:
        if (nt_field_step(&w.field, now, w.reader, NULL) > 0) {
            iso_find_begin(&w.find, w.reader, true);
            w.step = N_FIND;
        } else if (!w.field.stage) { /* no chip */
            w.missing = true;
            if (++w.reader >= 2)
                none_found();
        }
        break;
    case N_FIND:
        switch (iso_find_step(&w.find)) {
        case ISO_CARD:
            w.id = w.find.id;
            iso_halt(w.reader);
            iso_find_begin(&w.find, w.reader, false);
            w.step = N_SECOND;
            break;
        case ISO_MANY:
            write_end(WRITE_NONE, T("Only the blank, please."));
            break;
        case ISO_NONE:
            write_fields_off();
            if (++w.reader >= 2)
                none_found();
            w.step = N_UP;
            break;
        default:
            break;
        }
        break;
    case N_SECOND:
        switch (iso_find_step(&w.find)) {
        case ISO_CARD:
        case ISO_MANY:
            write_end(WRITE_NONE, T("Only the blank, please."));
            break;
        case ISO_NONE:
            if (!ntag_like(&w.id)) {
                w.not_tag = true;
                if (w.measure)
                    write_end(WRITE_NONE, T("This is not an Ultralight or NTAG."));
                else
                    look_over();
                break;
            }
            if (w.measure) {
                w.step = M_VERSION;
                revive();
                break;
            }
            ntag_identify(&w.tag, w.reader, &w.id);
            w.step = N_TYPE;
            break;
        default:
            break;
        }
        break;
    case N_TYPE:
        switch (ntag_step(&w.tag, NULL, now)) {
        case MFC_DONE:
            w.type = w.tag.type;
            /* Mikron's 41 pages, as copies answer, lie as UL21's do */
            if (w.type == NT_MIKRON && mem()->nt.type == NT_UL21) {
                w.type = NT_UL21;
                w.mikron = true;
            }
            w.page = (uint16_t)next_page(0);
            revive();
            /* nothing of another type is looked at further */
            w.step = same_type() && writable() ? N_READ : N_RATS;
            break;
        case MFC_UNSUPPORTED:
            w.not_tag = true;
            look_over();
            break;
        case MFC_GONE:
            write_end(WRITE_NONE, T("The blank was taken away."));
            break;
        default:
            break;
        }
        break;
    case N_READ: {
        uint8_t d[16];
        if (!revived(now))
            break;
        if (iso_read(w.reader, (uint8_t)w.page, d)) {
            seen(w.page, d);
            w.tries = 0;
        } else if (++w.tries < 2) {
            revive();
            break;
        } else { /* not readable: it is behind a password */
            w.secured = true;
            w.tries = 0;
            revive();
        }
        w.page = (uint16_t)next_page(w.page);
        if (!w.page) {
            revive();
            w.step = N_RATS;
        }
        break;
    }
    default:
        probe_step(now);
    }
}

const char *write_nt_go(uint32_t now)
{
    (void)now;
    if (forbidden())
        return T("this blank cannot be written");
    w.same = same_uid(&w.id);
    if (w.same && !wr.confirm) {
        wr.confirm = true;
        return T("is this the original? again to write");
    }
    write_fields_off();
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    w.stopped = w.lost = false;
    w.round = w.tries = 0;
    w.refused = 0;
    w.uid_sent = w.uid_ok = w.agreed = false;
    w.uid_tries = w.auth_tries = w.cand = 0;
    w.old = w.id;
    if (w.uid_write) {
        const uint8_t *u = mem()->id.uid;
        uint8_t *p = w.uidp;
        memset(p, 0, sizeof w.uidp);
        memcpy(p, u, 3);
        p[3] = (uint8_t)(0x88 ^ u[0] ^ u[1] ^ u[2]);
        memcpy(p + 4, u + 3, 4);
        p[8] = (uint8_t)(u[3] ^ u[4] ^ u[5] ^ u[6]);
        /* the blank's own; "NTAG21x" is written with 48 (section 7) */
        p[9] = w.kind == K_NTAG21X ? 0x48 : w.internal;
    }
    w.total = (uint16_t)(image()->user_last - NT_USER_FIRST + 1u);
    w.good = 0;
    revive();
    w.step = G_SELECT;
    return NULL;
}

static void open_lock(void)
{
    iso_plan_t plan;

    memset(&plan, 0, sizeof plan);
    plan.reader = w.reader;
    plan.uid_len = w.id.uid_len;
    memcpy(plan.uid, w.id.uid, sizeof plan.uid);
    for (uint32_t p = NT_USER_FIRST; p <= image()->user_last; p++)
        plan.blocks[p / 8] |= (uint8_t)(1u << (p % 8));
    iso_lock_pages(&plan, image()->user_last);
}

/* before pages 0..2: the lock holds these bytes for the blank as it was */
static bool open_uid(void)
{
    iso_id_t now_ = w.id;

    w.id = w.old;
    open_lock();
    w.id = now_;
    return iso_lock_uid(w.uidp, w.kind == K_GEN1A ? 1 : w.kind == K_GEN1B ? 2 : 0, w.kind == K_UL5);
}

/* pages 0, 1, 2 with nothing between; a UL-5 takes 2, 1, 0 and page 0 only once.
 * A lost answer does not stop the rest, or the check bytes stay wrong; a UL-5's page 0 locks, so it does there */
static void write_uid(void)
{
    bool wake = w.kind == K_GEN1A || w.kind == K_GEN1B;

    w.uid_sent = true;
    for (uint32_t i = 0; i < 3; i++) {
        uint32_t page = w.kind == K_UL5 ? 2 - i : i;
        if (wake && !iso_gen1a_wake(w.reader))
            break;
        iso_write_t r = iso_write_page(w.reader, page, w.uidp + 4 * page);
        if (r != ISO_WRITTEN && (r != ISO_SILENT || w.kind == K_UL5))
            break;
    }
    w.cand = 2;
    next_candidate(); /* the new one first */
    w.tries = 0;
    w.step = W_CHECK;
    revive();
}

static void verify_from_start(void)
{
    w.page = NT_USER_FIRST;
    w.good = 0;
    w.tries = 0;
    w.step = W_VERIFY;
}

static void finish(void)
{
    write_result_t r = w.good < w.total ? WRITE_UNFINISHED : same_uid(&w.id) ? WRITE_COMPLETE : WRITE_DATA_ONLY;

    if (w.stopped)
        write_end_for(r, WHY_STOPPED);
    else
        write_end(r, NULL);
}

void write_nt_answer(bool yes)
{
    if (!yes) {
        finish();
        return;
    }
    wr.state = WRITE_WRITING;
    w.agreed = true;
    w.round = 1; /* compared once more, nothing rewritten: the tag may have been exchanged */
    w.lost = false;
    verify_from_start();
    revive();
}

/* a UL-5: the data is out and read back, the UID is still to go */
static void once_uid(uint32_t now)
{
    if (w.stopped || wr.stop) {
        finish();
    } else if (w.good < w.total) {
        if (w.agreed)
            write_end(WRITE_UNFINISHED, T("Not finished: the data differs. UID kept."));
        else
            finish();
    } else if (!w.agreed) {
        write_fields_off();
        wr.asked_at = now;
        wr.state = WRITE_ASKING;
        sound_play(SOUND_ASK);
    } else if (open_uid()) {
        w.step = W_UID;
    } else {
        write_end(WRITE_UNFINISHED, T("Not finished: the UID cannot be written."));
    }
}

static void write_step_part(uint32_t now)
{
    uint8_t d[16];

    if (!revived(now))
        return;
    switch (w.step) {
    case G_SELECT:
        w.page = NT_USER_FIRST;
        if (!w.uid_write || wr.stop || w.kind == K_UL5) { /* a UL-5: data first */
            open_lock();
            w.stopped = wr.stop;
            w.step = W_PUT;
        } else if (open_uid()) {
            w.step = W_UID;
        } else {
            write_end(WRITE_UNFINISHED, T("Not finished: the UID cannot be written."));
        }
        break;
    case W_UID:
        if (wr.stop && !w.uid_sent) {
            w.stopped = true;
            open_lock();
            w.step = W_PUT;
        } else {
            write_uid();
        }
        break;
    case W_CHECK:
        if (!iso_read(w.reader, 0, d)) {
            revive();
            if (++w.tries >= TRIES)
                write_end(WRITE_UNFINISHED, T("Not finished: the UID cannot be read."));
        } else if (!w.cand && !memcmp(d, w.uidp, 12)) {
            w.uid_ok = true;
            w.tries = 0;
            if (wr.out)
                break; /* the UID is whole: the end */
            open_lock();
            w.page = NT_USER_FIRST;
            w.step = W_PUT;
            if (w.kind == K_UL5)
                verify_from_start();
        } else if (++w.uid_tries < 2 && w.kind != K_UL5) {
            w.step = W_UID; /* selected, and the lock is as it was */
        } else {
            write_end(WRITE_UNFINISHED, w.cand == 1 ? T("Not finished: the blank kept its UID.")
                                                    : T("Not finished: the UID is not as written."));
        }
        break;
    case W_FINAL: /* the UID once more, by a new select */
        if (iso_read(w.reader, 0, d)) {
            if (memcmp(d, w.uidp, 12))
                write_end(WRITE_UNFINISHED, T("Not finished: the UID is not as written."));
            else
                finish();
        } else {
            revive();
            if (++w.tries >= TRIES)
                write_end(WRITE_UNFINISHED, T("Not finished: the UID cannot be read."));
        }
        break;
    case W_PUT:
        if (wr.stop) {
            w.stopped = true;
            verify_from_start();
        } else if (w.page > image()->user_last) {
            verify_from_start();
        } else if (!todo(w.page)) {
            w.page++;
        } else if (iso_write_page(w.reader, w.page, mem()->data + 4 * w.page) == ISO_WRITTEN) {
            w.page++;
            w.tries = 0;
        } else {
            revive();
            if (++w.tries >= TRIES) {
                w.refused = w.page;
                verify_from_start();
            }
        }
        break;
    default: /* W_VERIFY */
        if (w.page > image()->user_last) {
            if (w.good < w.total && !w.round && !w.refused && !w.stopped && !wr.stop) {
                w.round++; /* once more what differs */
                w.page = NT_USER_FIRST;
                w.step = W_PUT;
            } else if (w.kind == K_UL5 && w.uid_write && !w.uid_sent) {
                once_uid(now);
            } else if (w.uid_ok) {
                w.tries = 0;
                w.step = W_FINAL;
                revive();
            } else {
                finish();
            }
        } else if (iso_read(w.reader, (uint8_t)w.page, d)) {
            bool equal = !memcmp(d, mem()->data + 4 * w.page, 4);
            set_todo(w.page, !equal);
            w.good += equal;
            w.page++;
            w.tries = 0;
        } else {
            revive();
            if (++w.tries >= TRIES) {
                w.page++;
                w.tries = 0;
            }
        }
    }
}

bool write_nt_held(void)
{
    return w.uid_sent && !w.uid_ok && w.kind != K_UL5 && (w.step == W_UID || w.step == W_CHECK);
}

void write_nt_step(uint32_t now)
{
    if (wr.state == WRITE_LOOKING)
        look_step(now);
    else
        write_step_part(now);
}

bool write_nt_lost(void)
{
    return w.lost;
}

uint32_t write_nt_percent(void)
{
    uint32_t last = wr.state == WRITE_LOOKING ? nt_types[w.type].user_last : image()->user_last;

    if (wr.state == WRITE_LOOKING) {
        if (w.step >= N_RATS)
            return 99u;
        return w.step == N_READ && last && w.page <= last ? w.page * 99u / last : 0;
    }
    if (w.step == W_FINAL)
        return 99u;
    if (w.step < W_PUT || !last || w.page > last)
        return 0;
    return (w.step == W_VERIFY ? 50u : 0u) + w.page * 49u / last;
}

const char *write_nt_uid(void)
{
    static char s[2 * ISO_UID_MAX + 1];

    s[0] = 0;
    if (wr.state != WRITE_IDLE && w.id.uid_len)
        card_hex(s, w.id.uid, w.id.uid_len, 0);
    return s;
}

static void uid_say(write_line_t line, void *ctx, const char *fmt)
{
    char uid[3 * ISO_UID_MAX + 1];

    card_hex(uid, w.id.uid, w.id.uid_len, ' ');
    write_say(line, ctx, false, fmt, uid);
}

void write_nt_lines(write_line_t line, void *ctx)
{
    const nt_info_t *t = image();

    if (w.measure)
        return;
    if (w.not_tag) {
        write_say(line, ctx, false, "%s", card_side_name(w.reader));
        uid_say(line, ctx, T("UID %s"));
        write_say(line, ctx, true, T("This is not an Ultralight or NTAG."));
        return;
    }
    write_say(line, ctx, false, "%s, %s", nt_types[w.type].name, card_side_name(w.reader));
    uid_say(line, ctx, T("UID %s"));
    if (w.kind) {
        write_say(line, ctx, false, T("Changeable %s (%s)"), w.type >= NT_210 && w.type <= NT_216 ? T("NTAG") : T("Ultralight"),
                  kind_names[w.kind]);
        write_say(line, ctx, false, w.kind == K_UL5 ? T("The UID can be set once only.") : T("The UID can be changed again."));
    } else if (w.rats_len) {
        write_say(line, ctx, false, T("Unknown kind: its UID is not changed."));
    }
    if (!writable()) {
        write_say(line, ctx, true, T("%s cannot be written."), t->name);
        return;
    }
    if (!same_type() || stranger())
        write_say(line, ctx, true, T("The card is %s: not the same type."), t->brief);
    if (!complete())
        write_say(line, ctx, true, T("The card is not completely read."));
    if (nt_mirror_on(mem()))
        write_say(line, ctx, true, T("The card has a text mirror: its memory is not the real one."));
    if (w.locked)
        write_say(line, ctx, true, T("The blank has locked pages."));
    if (w.secured)
        write_say(line, ctx, true, T("The blank has a password."));
    if (w.mirror)
        write_say(line, ctx, true, T("The blank has a text mirror."));
    if (forbidden())
        return;
    if (w.differ)
        write_say(line, ctx, false, T("%u of %u pages differ and are replaced."), w.differ,
                  (unsigned)(t->user_last - NT_USER_FIRST + 1u));
    else
        write_say(line, ctx, false, T("All pages are equal already."));
    if (w.uid_write) {
        char uid[3 * ISO_UID_MAX + 1];
        card_hex(uid, mem()->id.uid, mem()->id.uid_len, ' ');
        write_say(line, ctx, false, T("UID and data. New UID:"));
        write_say(line, ctx, false, "%s", uid);
    } else {
        write_say(line, ctx, false, same_uid(&w.id) ? T("Is this the original?") : T("Data only, the UID stays"));
    }
    write_say(line, ctx, false, T("Not copied: lock bits, page 3, configuration, password."));
    if (w.page3)
        write_say(line, ctx, false, T("Page 3 differs."));
}

void write_nt_finish_lines(write_line_t line, void *ctx)
{
    if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, T("Copy complete."));
        write_say(line, ctx, false, T("%u of %u pages equal, same UID."), w.good, w.total);
    } else if (wr.result == WRITE_DATA_ONLY) {
        write_say(line, ctx, false, T("Data only."));
        uid_say(line, ctx, T("The UID stays %s."));
        write_say(line, ctx, false, T("%u of %u pages equal."), w.good, w.total);
    } else if (w.refused) {
        write_say(line, ctx, true, T("Not finished: page %u refused."), w.refused);
        if (w.uid_ok)
            write_say(line, ctx, false, T("The UID is changed."));
        write_say(line, ctx, false, T("%u of %u pages equal."), w.good, w.total);
    } else {
        write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
        if (w.uid_ok)
            write_say(line, ctx, false, T("The UID is changed."));
        if (w.step >= W_VERIFY && w.page > image()->user_last)
            write_say(line, ctx, false, T("%u of %u pages equal."), w.good, w.total);
        if (write_cut_short())
            write_say(line, ctx, false, T("WRITE again to finish."));
    }
}

static void hex_line(void (*print)(const char *), const char *name, const uint8_t *p, uint32_t n, const char *none)
{
    char s[16 + 3 * FM_RX_MAX];
    size_t at = (size_t)ok_snprintf(s, sizeof s, "%s", name);

    for (uint32_t i = 0; i < n && at + 4 < sizeof s; i++)
        at += (size_t)ok_snprintf(s + at, sizeof s - at, " %02X", p[i]);
    if (!n)
        ok_snprintf(s + at, sizeof s - at, " %s", none);
    print(s);
}

const char *write_probe_say(void (*print)(const char *))
{
    TEXTS static const char wake[][TEXT_ROW(10)] = {"none", "40 and 43", "40 alone"};
    char s[60];

    if (!w.measure || !w.measured)
        return w.measure && wr.why ? wr.why : T("not measured");
    ok_snprintf(s, sizeof s, T("side %s"), card_side_name(w.reader));
    print(s);
    hex_line(print, T("uid"), w.id.uid, w.id.uid_len, T("none"));
    hex_line(print, T("atqa"), w.id.atqa, 2, T("none"));
    hex_line(print, T("sak"), &w.id.sak, 1, T("none"));
    hex_line(print, T("version"), w.version, w.version_len, T("none"));
    hex_line(print, T("pages 0-3"), w.pages, w.head_len, T("refused"));
    hex_line(print, T("rats"), w.rats, w.rats_len, T("none"));
    hex_line(print, "30 F0", w.f0, w.f0_len, T("refused"));
    hex_line(print, "30 FC", w.fc, w.fc_len, T("refused"));
    hex_line(print, T("signature"), w.sig, w.sig_len, T("none"));
    ok_snprintf(s, sizeof s, T("wake-up %s"), wake[w.wake]);
    print(s);
    ok_snprintf(s, sizeof s, T("kind %s"), w.kind ? kind_names[w.kind] : T("not recognised"));
    print(s);
    return NULL;
}

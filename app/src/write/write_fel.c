/* SPDX-License-Identifier: MIT */
/* FeliCa Lite-S onto a Lite-S, on the back: the user blocks S_PAD0-13, REG where it does not grow, each read back.
 * docs/WRITE.md, docs/spec/felica.md section 4. Never MC, keys, ID, SER_C, RC, STATE, never Authentication1. */
#include <string.h>

#include "felica.h"
#include "fm17580.h"
#include "memcard.h"
#include "plat.h"
#include "text.h"
#include "write_int.h"

#define BACK      FEL_READER
#define TRIES     2u   /* a block whose read-back differs */
#define MISSES    3u   /* answers missing in a row: the blank is looked for */
#define POLLS     3u   /* a Polling that brings garbage: several cards */
#define RETRY_MS  20u
#define GROUP     3u   /* blocks a read */
#define USER_MASK ((1u << FEL_LITE_USER) - 1u)
#define REG_BIT   (1u << FEL_LITE_REG)

typedef enum {
    K_OFF, K_ON, K_BOOT, K_FIELD, K_POLL, K_LITE, K_MC, K_DATA, /* the look; the same up to K_POLL for writing */
    G_WRITE, G_BACK, G_CHECK, G_LOST                           /* writing */
} step_t;

static struct {
    step_t step;
    bool writing;          /* the session is that of step 2 */
    fel_card_t card;
    fel_lite_t lite;
    bool found, several, lite_s, read_ok, no_chip;
    uint8_t mc[16], reg[16];
    uint16_t differ;       /* bit per block 00..0E: the blank holds something else */
    uint16_t ro;           /* read-only on the blank by its MC */
    uint16_t unknown;      /* not read in memory */
    uint16_t plan, equal;  /* to write; read back equal */
    bool reg_grows;
    uint8_t at, tries, misses, polls;
    uint8_t status[2];
    uint32_t sent;         /* blocks sent */
    bool lost;
    uint32_t t, lost_at;
} w;

static const card_t *memory(void)
{
    return memcard();
}

static bool known(uint32_t block)
{
    return card_byte_known(memory(), block * 16u);
}

static const uint8_t *memory_block(uint32_t block)
{
    return memory()->data + block * 16u;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* RegA and RegB only go down on a Lite-S */
static bool reg_fits(const uint8_t *want)
{
    return le32(want) <= le32(w.reg) && le32(want + 4) <= le32(w.reg + 4);
}

static bool same_idm(void)
{
    return w.found && !memcmp(w.card.idm, memory()->fel.idm, FEL_ID);
}

static uint32_t bits(uint32_t v)
{
    uint32_t n = 0;

    for (; v; v &= v - 1)
        n++;
    return n;
}

static bool forbidden(void)
{
    return w.no_chip || !w.found || w.several || !w.lite_s || !w.read_ok || (w.differ & w.ro & ~w.unknown);
}

/* ---- the session up to Polling ---- */

static void session_begin(uint32_t now, bool writing)
{
    write_fields_off();
    w.writing = writing;
    w.misses = w.polls = 0;
    w.t = now;
    w.step = K_OFF;
}

void write_fel_look(uint32_t now)
{
    memset(&w, 0, sizeof w);
    w.card.reader = BACK;
    session_begin(now, false);
}

static void look_over(void)
{
    write_fields_off();
    w.plan = w.differ & ~w.unknown & ~w.ro & (uint16_t)USER_MASK;
    if (w.differ & ~w.unknown & ~w.ro & REG_BIT) {
        w.reg_grows = !reg_fits(memory_block(FEL_LITE_REG));
        if (!w.reg_grows)
            w.plan |= REG_BIT;
    }
    wr.forbidden = forbidden();
    wr.state = WRITE_READY;
}

static void session_none(void)
{
    if (!w.writing)
        write_end_for(WRITE_NONE, WHY_NO_BLANK_BACK);
    else if (w.sent)
        write_end_for(WRITE_UNFINISHED, WHY_NF_TAKEN);
    else
        write_end_for(WRITE_NONE, WHY_GONE);
}

/* the one card answered Polling */
static void polled(uint32_t now, const fel_poll_t *p)
{
    (void)now;
    if (!w.writing) {
        w.found = true;
        memcpy(w.card.idm, p->idm, FEL_ID);
        memcpy(w.card.pmm, p->pmm, FEL_ID);
        fel_lite_begin(&w.lite);
        w.step = K_LITE;
        return;
    }
    if (memcmp(p->idm, w.card.idm, FEL_ID)) {
        write_end_for(WRITE_NONE, WHY_NOT_LOOKED);
        return;
    }
    if (wr.stop) {
        write_end(WRITE_NONE, T("Stopped. Nothing written."));
        return;
    }
    fel_lock_open(w.card.idm, w.plan);
    w.at = 0;
    w.tries = 0;
    w.step = G_WRITE;
}

static void session_step(uint32_t now)
{
    switch (w.step) {
    case K_OFF:
        fm_power(BACK, false);
        w.t = now;
        w.step = K_ON;
        break;
    case K_ON:
        if (now - w.t >= FM_RESET_MS) {
            fm_power(BACK, true);
            w.t = now;
            w.step = K_BOOT;
        }
        break;
    case K_BOOT: {
        uint8_t v = 0;
        fm_boot_t b = fm_boot_step(BACK, now, w.t, &v);
        if (b == FM_UP && fel_able(v)) {
            fm_config(BACK);
            fel_enter(BACK, FEL_212);
            w.t = now;
            w.step = K_FIELD;
        } else if (b == FM_UP) {
            w.no_chip = true;
            write_end(WRITE_NONE, T("The back reader of this unit has no FeliCa."));
        } else if (b == FM_ABSENT) {
            write_end(WRITE_NONE, T("The reader does not answer."));
        }
        break;
    }
    case K_FIELD:
        if (now - w.t >= FEL_FIELD_MS)
            w.step = K_POLL;
        break;
    default: { /* K_POLL */
        fel_poll_t p;
        fel_rx_t rx;
        fel_end_t e = fel_polling(BACK, FEL_SYS_ANY, 1, 0, &p, &rx);
        if (e == FEL_OK) {
            polled(now, &p);
        } else if (e == FEL_BAD && ++w.polls < POLLS) {
            break; /* two cards in one slot garble each other */
        } else if (e == FEL_BAD && !w.writing) {
            w.several = true;
            look_over();
        } else if (e == FEL_BAD) {
            write_end_for(w.sent ? WRITE_UNFINISHED : WRITE_NONE, WHY_ONLY_BLANK);
        } else {
            session_none();
        }
    }
    }
}

/* ---- the look ---- */

/* the blank's blocks from w.at on against memory */
static void data_step(void)
{
    uint16_t blocks[GROUP];
    uint8_t out[16 * GROUP], st[2];
    uint32_t n = 0;

    for (; n < GROUP && w.at + n <= FEL_LITE_REG; n++)
        blocks[n] = (uint16_t)(w.at + n);
    fel_end_t e = fel_read(&w.card, FEL_LITE_RO, blocks, n, out, st);
    if (e != FEL_OK || st[0]) {
        if (++w.misses >= MISSES) {
            w.read_ok = false;
            look_over();
        }
        return;
    }
    w.misses = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = blocks[i];
        if (b == FEL_LITE_REG)
            memcpy(w.reg, out + 16 * i, 16);
        if (!known(b))
            w.unknown |= (uint16_t)(1u << b);
        else if (memcmp(out + 16 * i, memory_block(b), 16))
            w.differ |= (uint16_t)(1u << b);
    }
    w.at = (uint8_t)(w.at + n);
    if (w.at > FEL_LITE_REG) {
        w.read_ok = true;
        look_over();
    }
}

static void look_step(uint32_t now)
{
    if (w.step <= K_POLL) {
        session_step(now);
        return;
    }
    if (w.step == K_LITE) {
        fel_job_end_t r = fel_lite_step(&w.lite, &w.card);
        if (r == FJ_GONE) {
            write_end_for(WRITE_NONE, WHY_NO_BLANK_BACK);
        } else if (r == FJ_DONE) {
            w.lite_s = w.lite.lite;
            w.misses = 0;
            if (w.lite_s)
                w.step = K_MC;
            else
                look_over();
        }
        return;
    }
    if (w.step == K_MC) {
        uint16_t mc = FEL_LITE_MC;
        uint8_t st[2];
        fel_end_t e = fel_read(&w.card, FEL_LITE_RO, &mc, 1, w.mc, st);
        if (e == FEL_OK && !st[0]) {
            /* MC bytes 0 and 1: bit per S_PAD0..13, bit 14 REG; 0 is read-only */
            uint32_t rw = (uint32_t)w.mc[0] | (uint32_t)(w.mc[1] & 0x3F) << 8 | (uint32_t)(w.mc[1] >> 6 & 1u) << FEL_LITE_REG;
            w.ro = (uint16_t)(~rw & (USER_MASK | REG_BIT));
            w.misses = 0;
            w.at = 0;
            w.step = K_DATA;
        } else if (++w.misses >= MISSES) {
            w.read_ok = false;
            look_over();
        }
        return;
    }
    data_step();
}

/* ---- writing ---- */

const char *write_fel_go(uint32_t now)
{
    if (forbidden())
        return T("this blank cannot be written");
    /* the original cannot be told from a copy by anything but its IDm */
    if (same_idm() && !wr.confirm) {
        wr.confirm = true;
        return T("is this the original? again to write");
    }
    wr.state = WRITE_WRITING;
    wr.confirm = wr.stop = false;
    w.sent = 0;
    w.equal = 0;
    w.lost = false;
    session_begin(now, true);
    return NULL;
}

/* the next block of the plan from w.at on; false: none left */
static bool next_planned(void)
{
    while (w.at <= FEL_LITE_REG && !(w.plan >> w.at & 1u))
        w.at++;
    return w.at <= FEL_LITE_REG;
}

static void check_begin(void)
{
    fel_lock_close();
    w.at = 0;
    w.misses = 0;
    w.step = G_CHECK;
}

static void lost_begin(uint32_t now)
{
    w.lost = true;
    w.lost_at = w.t = now;
    w.step = G_LOST;
}

static void write_block(uint32_t now)
{
    uint8_t st[2];

    if (!next_planned()) {
        check_begin();
        return;
    }
    if (wr.stop) {
        fel_lock_close();
        if (w.sent)
            write_end_stopped();
        else
            write_end(WRITE_NONE, T("Stopped. Nothing written."));
        return;
    }
    fel_end_t e = fel_write(&w.card, w.at, memory_block(w.at), st);
    if (e == FEL_LOCKED) { /* nothing went out */
        write_end_for(w.sent ? WRITE_UNFINISHED : WRITE_NONE, WHY_NOT_LOOKED);
        return;
    }
    w.sent++;
    memcpy(w.status, st, 2);
    if (e == FEL_OK && st[0]) {
        fel_lock_close();
        write_end_for(WRITE_UNFINISHED, WHY_NF_REFUSED);
        return;
    }
    if (e != FEL_OK && ++w.misses >= MISSES) {
        lost_begin(now);
        return;
    }
    if (e == FEL_OK)
        w.misses = 0;
    w.step = G_BACK; /* also after a lost answer: it may have been taken */
}

/* one block of the plan read back */
static void back_step(uint32_t now)
{
    uint16_t b = w.at;
    uint8_t out[16], st[2];
    fel_end_t e = fel_read(&w.card, FEL_LITE_RO, &b, 1, out, st);

    if (e != FEL_OK || st[0]) {
        if (++w.misses >= MISSES)
            lost_begin(now);
        return;
    }
    w.misses = 0;
    if (!memcmp(out, memory_block(w.at), 16)) {
        w.equal |= (uint16_t)(1u << w.at);
        w.at++;
        w.tries = 0;
        w.step = G_WRITE;
    } else if (++w.tries < TRIES) {
        w.step = G_WRITE;
    } else {
        fel_lock_close();
        write_end(WRITE_UNFINISHED, T("Not finished: a block reads back otherwise."));
    }
}

/* every known block of memory against the blank, at the end */
static void check_step(uint32_t now)
{
    uint16_t blocks[GROUP];
    uint8_t out[16 * GROUP], st[2];
    uint32_t n = 0;

    for (; n < GROUP && w.at + n <= FEL_LITE_REG; n++)
        blocks[n] = (uint16_t)(w.at + n);
    fel_end_t e = fel_read(&w.card, FEL_LITE_RO, blocks, n, out, st);
    if (e != FEL_OK || st[0]) {
        if (++w.misses >= MISSES)
            lost_begin(now);
        return;
    }
    w.misses = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = blocks[i];
        bool same = known(b) && !memcmp(out + 16 * i, memory_block(b), 16);
        w.equal = (uint16_t)(same ? w.equal | 1u << b : w.equal & ~(1u << b));
    }
    w.at = (uint8_t)(w.at + n);
    if (w.at <= FEL_LITE_REG)
        return;
    uint16_t want = (uint16_t)(~w.unknown & (USER_MASK | (w.reg_grows ? 0u : REG_BIT)));
    if ((w.equal & want) == want)
        write_end(WRITE_COMPLETE, NULL);
    else
        write_end(WRITE_UNFINISHED, T("Not finished: the blank holds other data."));
}

/* the blank went: the same IDm within 5 s goes on with the block in work */
static void lost_step(uint32_t now)
{
    fel_poll_t p;
    fel_rx_t rx;

    if (now - w.t < RETRY_MS)
        return;
    w.t = now;
    fel_end_t e = fel_polling(BACK, FEL_SYS_ANY, 0, 0, &p, &rx);
    if (e == FEL_OK && !memcmp(p.idm, w.card.idm, FEL_ID)) {
        w.lost = false;
        w.misses = 0;
        w.step = fel_lock_is_open() ? G_BACK : G_CHECK;
        if (w.step == G_CHECK)
            w.at = 0;
    } else if (e == FEL_OK) {
        fel_lock_close();
        write_end_for(WRITE_UNFINISHED, WHY_NF_NOT_LOOKED);
    } else if (now - w.lost_at >= WRITE_REMOVED_MS) {
        fel_lock_close();
        write_end_for(w.sent ? WRITE_UNFINISHED : WRITE_NONE, w.sent ? WHY_NF_TAKEN : WHY_GONE);
    }
}

static void write_part(uint32_t now)
{
    switch (w.step) {
    case G_WRITE:
        write_block(now);
        break;
    case G_BACK:
        back_step(now);
        break;
    case G_CHECK:
        check_step(now);
        break;
    case G_LOST:
        lost_step(now);
        break;
    default:
        session_step(now);
    }
}

void write_fel_step(uint32_t now)
{
    if (wr.state == WRITE_LOOKING)
        look_step(now);
    else
        write_part(now);
}

bool write_fel_held(void)
{
    return w.step == G_BACK; /* the block sent is read back first */
}

bool write_fel_lost(void)
{
    return w.lost;
}

uint32_t write_fel_percent(void)
{
    if (wr.state == WRITE_LOOKING)
        return w.step <= K_POLL ? 10u : w.step == K_LITE ? 30u : 30u + 4u * w.at;
    if (w.step == G_CHECK)
        return 90u;
    return w.step >= G_WRITE ? 10u + 5u * w.at : 5u;
}

const char *write_fel_uid(void)
{
    static char s[2 * FEL_ID + 1];

    s[0] = 0;
    if (wr.state != WRITE_IDLE && w.found)
        card_hex(s, w.card.idm, FEL_ID, 0);
    return s;
}

/* "S_PAD 3, 5, REG" */
static void block_list(char *s, size_t size, uint16_t set)
{
    size_t n = 0;

    s[0] = 0;
    for (uint32_t b = 0; b <= FEL_LITE_REG && n + 8 < size; b++) {
        if (!(set >> b & 1u))
            continue;
        if (b == FEL_LITE_REG)
            n += (size_t)ok_snprintf(s + n, size - n, "%sREG", n ? ", " : "");
        else
            n += (size_t)ok_snprintf(s + n, size - n, "%s%u", n ? ", " : "S_PAD ", (unsigned)b);
    }
}

void write_fel_lines(write_line_t line, void *ctx)
{
    char hex[2 * FEL_ID + 1], list[64];

    if (w.several) {
        write_say(line, ctx, true, T("Only the blank, please."));
        return;
    }
    card_hex(hex, w.card.idm, FEL_ID, 0);
    write_say(line, ctx, false, "%s, %s", w.lite_s ? T("FeliCa Lite-S") : T("FeliCa, not a Lite-S"), card_side_name(BACK));
    write_say(line, ctx, false, "IDm %s", hex);
    if (!w.lite_s) {
        write_say(line, ctx, true, T("Only a FeliCa Lite-S can be written."));
        return;
    }
    if (!w.read_ok) {
        write_say(line, ctx, true, T("The blank cannot be read."));
        return;
    }
    if (same_idm())
        write_say(line, ctx, false, T("Same IDm as the card in memory: is this the original?"));
    else
        write_say(line, ctx, false, T("The IDm cannot be copied: the copy keeps its own."));
    uint16_t stuck = (uint16_t)(w.differ & w.ro & ~w.unknown);
    if (stuck) {
        block_list(list, sizeof list, stuck);
        write_say(line, ctx, true, T("Read-only on the blank: %s"), list);
    }
    uint32_t n = bits(w.plan);
    if (n)
        write_say(line, ctx, false, T("Blocks to write: %lu. Its data will be replaced."), (unsigned long)n);
    else
        write_say(line, ctx, false, T("Already holds this data."));
    if (w.unknown) {
        block_list(list, sizeof list, w.unknown);
        write_say(line, ctx, false, T("Unknown in memory, they stay: %s"), list);
    }
    if (w.reg_grows)
        write_say(line, ctx, false, T("REG is not copied: it can only go down."));
    else if (w.plan & REG_BIT)
        write_say(line, ctx, false, T("REG goes down; it can never go up again."));
    write_say(line, ctx, false, T("Not copied: MC, keys, ID, SER_C, system blocks."));
}

void write_fel_finish_lines(write_line_t line, void *ctx)
{
    if (wr.result == WRITE_COMPLETE) {
        write_say(line, ctx, false, T("Copy complete. %lu blocks equal."), (unsigned long)bits(w.equal));
        if (!same_idm())
            write_say(line, ctx, false, T("The IDm differs: it cannot be copied."));
        return;
    }
    write_say(line, ctx, true, "%s", wr.why ? wr.why : T("Not finished."));
    if (write_cut_short())
        write_say(line, ctx, false, T("WRITE again to finish."));
    if (wr.code == WHY_NF_REFUSED)
        write_say(line, ctx, false, T("Block %02X: status %02X %02X"), w.at, w.status[0], w.status[1]);
    if (w.sent)
        write_say(line, ctx, false, T("Blocks sent: %lu"), (unsigned long)w.sent);
}

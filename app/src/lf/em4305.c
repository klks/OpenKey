/* SPDX-License-Identifier: MIT */
/* A frame is an extra 0, the command and its bits. A 32-bit word goes lowest bit first, a byte at
 * a time, each with even parity, then the parity of the columns. docs/spec/em4305.md */
#include "em4305.h"

#include <string.h>

#include "lf_edges.h"
#include "plat.h"

#define ANSWER_MS 60u /* from the frame: it is about 10 ms, the answer 27 */
#define AFTER_MS  20u /* carrier after a login */
#define PAUSE_MS  5u  /* the end of an answer */
#define ASK_TRIES 2u
#define PREAMBLE  0xAu /* the last four of 00001010 */
#define BITS      48u  /* those, 36 of bytes and 8 of columns */

const uint32_t em4305_passwords[EM4305_LOGINS - 1u] = {0x00000000u, 0x84AC15E2u};

static struct {
    bool open;
    uint32_t word[3]; /* 4, 5, 6 */
} lock;

/* n bits of v, the lowest first */
static void put(lf_frame_t *f, uint32_t v, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        lf_put_bits(f, v >> i & 1u, 1);
}

static uint32_t parity(uint32_t v)
{
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return v & 1u;
}

static void put_word(lf_frame_t *f, uint32_t w)
{
    uint32_t columns = 0;

    for (uint32_t i = 0; i < 4; i++) {
        uint32_t b = w >> (8 * i) & 0xFFu;
        put(f, b, 8);
        put(f, parity(b), 1);
        columns ^= b;
    }
    put(f, columns, 8);
    put(f, 0, 1);
}

static void put_address(lf_frame_t *f, uint32_t word)
{
    put(f, word, 6);
    put(f, parity(word), 1);
}

bool em4305_frame(const em4305_cmd_t *c, lf_frame_t *f)
{
    memset(f, 0, sizeof *f);
    f->joined = true;
    lf_put_bits(f, 0, 1); /* the extra 0 */
    if (c->op == EM4305_LOGIN) {
        if (c->data != em4305_passwords[0] && c->data != em4305_passwords[1])
            return false;
        lf_put_bits(f, 0x3u, 4);
        put_word(f, c->data);
    } else if (c->op == EM4305_READ) {
        if (c->word >= EM4305_WORDS)
            return false;
        lf_put_bits(f, 0x9u, 4);
        put_address(f, c->word);
    } else if (c->op == EM4305_WRITE) {
        if (!lock.open || c->word < 4 || c->word > 6 || c->data != lock.word[c->word - 4])
            return false;
        if (c->word == 4 && c->data != EM4305_CONFIG_EM4100 && c->data != EM4305_CONFIG_FACTORY)
            return false;
        lf_put_bits(f, 0x5u, 4);
        put_address(f, c->word);
        put_word(f, c->data);
    } else {
        return false;
    }
    return true;
}

bool em4305_lock_open(uint32_t config, uint32_t word5, uint32_t word6)
{
    em4305_lock_close();
    if (config != EM4305_CONFIG_EM4100 && (config != EM4305_CONFIG_FACTORY || word5 || word6))
        return false;
    lock.open = true;
    lock.word[0] = config;
    lock.word[1] = word5;
    lock.word[2] = word6;
    return true;
}

void em4305_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

void em4305_em4100(uint64_t frame, uint32_t *word5, uint32_t *word6)
{
    uint32_t a = 0, b = 0;

    for (uint32_t i = 0; i < 32; i++) {
        a |= (uint32_t)(frame >> (63 - i) & 1u) << i;
        b |= (uint32_t)(frame >> (31 - i) & 1u) << i;
    }
    *word5 = a;
    *word6 = b;
}

uint32_t em4305_type(uint32_t word0)
{
    uint32_t t = word0 >> 1 & 15u;

    return t == 9 || t == 8 || t == 4 || t == 12 ? t : 0;
}

/* ---- the answer ---- */

/* Rising edge to rising edge is not shifted by the board: it gives the half bits, the falling edge
 * between only which level had how many. */

#define EARLY_BITS 14u /* an answer's preamble has ended by then */
#define T_MOST     0xFFFFu

static const uint16_t half_us[EM4305_RATES] = {256, 128};

void em4305_rx_begin(em4305_rx_t *r)
{
    memset(r, 0, sizeof *r);
}

/* the last BITS of v: preamble, bytes, columns, the first received highest */
static bool frame_in(uint64_t v, uint32_t *word)
{
    uint32_t w = 0, columns = 0, at = BITS - 4;

    if ((v >> (BITS - 4) & 0xFu) != PREAMBLE)
        return false;
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t b = 0, p = 0;
        for (uint32_t k = 0; k < 9; k++) {
            uint32_t bit = (uint32_t)(v >> --at) & 1u;
            p ^= bit;
            if (k < 8)
                b |= bit << k;
        }
        if (p)
            return false;
        w |= b << (8 * i);
        columns ^= b;
    }
    for (uint32_t k = 0; k < 8; k++) {
        if (((uint32_t)(v >> --at) & 1u) != (columns >> k & 1u))
            return false;
    }
    *word = w;
    return true;
}

/* one half bit at this level */
static bool half(em4305_rx_t *r, uint32_t i, bool level, uint32_t *word)
{
    bool got = false;
    uint32_t pos = r->rate[i].pos++;

    for (uint32_t c = 0; c < EM4305_CODINGS; c++) {
        for (uint32_t p = 0; p < 2; p++) {
            if (!((pos - p) & 1u)) {
                r->rate[i].bit[c][p].first = level;
                continue;
            }
            bool a = r->rate[i].bit[c][p].first, value;
            uint8_t *n = &r->rate[i].bit[c][p].n;
            if (!c) { /* Manchester: a change in the middle, always */
                value = a;
                if (a == level) {
                    *n = 0;
                    continue;
                }
            } else { /* biphase: a change between bits, always */
                value = a == level;
                if (*n && a == r->rate[i].bit[c][p].last)
                    *n = 0;
            }
            r->rate[i].bit[c][p].last = level;
            uint64_t reg = r->rate[i].bit[c][p].reg = r->rate[i].bit[c][p].reg << 1 | value;
            if (*n < 0xFF)
                ++*n;
            em4305_seen_t *s = &r->seen[c * EM4305_RATES + i];
            if (*n > s->run)
                s->run = *n;
            if (*n >= 8 && !s->preamble_us && ((reg & 0xFFu) == PREAMBLE || (~reg & 0xFFu) == PREAMBLE))
                s->preamble_us = (uint16_t)r->t;
            if (*n >= BITS && !got && (frame_in(reg, word) || frame_in(~reg, word))) {
                r->periods = (uint8_t)(half_us[i] / 4u);
                r->biphase = c != 0;
                got = true;
            }
        }
    }
    return got;
}

/* a rising edge: the high and the low since the one before */
static bool period(em4305_rx_t *r, uint32_t i, uint32_t low, uint32_t *word)
{
    uint32_t h = half_us[i], d = r->high + low, n = (d + h / 2) / h;
    bool got = false;

    if (r->rose && r->fell && n >= 2 && n <= 4) {
        int32_t lean = (int32_t)r->high - (int32_t)low;
        if (n == 2)
            r->rate[i].lean = lean;
        lean -= r->rate[i].lean;
        uint32_t high = n == 2 ? 1 : n == 3 ? (lean > 0 ? 2 : 1) : lean > (int32_t)h ? 3 : lean < -(int32_t)h ? 1 : 2;
        for (uint32_t k = 0; k < n; k++)
            got |= half(r, i, k < high, word);
        return got;
    }
    /* the first, or one that is no length: PB5 may have stayed high over the start */
    for (uint32_t c = 0; c < EM4305_CODINGS; c++)
        r->rate[i].bit[c][0].n = r->rate[i].bit[c][1].n = 0;
    if (r->fell) {
        got = half(r, i, true, word);
        if (low >= h * 3 / 2 && low < h * 5 / 2) /* the low after it was seen whole */
            got |= half(r, i, false, word);
    }
    got |= half(r, i, false, word);
    return got;
}

bool em4305_rx_edge(em4305_rx_t *r, uint16_t edge, uint32_t *word)
{
    uint32_t us = edge & ~LF_HIGH;
    bool got = false;

    if (!edge) { /* lost */
        r->fell = r->rose = false;
        for (uint32_t i = 0; i < EM4305_RATES; i++) {
            for (uint32_t c = 0; c < EM4305_CODINGS; c++)
                r->rate[i].bit[c][0].n = r->rate[i].bit[c][1].n = 0;
        }
        return false;
    }
    r->t = r->t + us > T_MOST ? T_MOST : r->t + us;
    if (!(edge & LF_HIGH)) {
        r->high = us;
        r->fell = true;
        return false;
    }
    for (uint32_t i = 0; i < EM4305_RATES && !got; i++)
        got = period(r, i, us, word);
    r->rose = true;
    r->fell = false;
    return got;
}

uint32_t em4305_rx_early(const em4305_rx_t *r)
{
    uint32_t modes = 0;

    for (uint32_t m = 0; m < EM4305_MODES; m++) {
        uint32_t us = r->seen[m].preamble_us;
        if (us && us <= EARLY_BITS * 2u * half_us[m % EM4305_RATES])
            modes |= 1u << m;
    }
    return modes;
}

/* ---- asking ---- */

enum { J_LOGIN, J_LOGIN_SENT, J_ASK, J_ANSWER, J_PAUSE, J_OVER };

void em4305_begin(em4305_job_t *j, uint32_t want, bool open, uint32_t login, uint32_t lead)
{
    memset(j, 0, sizeof *j);
    j->want = (uint16_t)(open ? want | 1u : want);
    j->open = open;
    j->first = j->login = (uint8_t)login;
    j->lead = (uint16_t)(lead ? lead : EM4305_LEAD_US);
    j->step = open && login ? J_LOGIN : J_ASK;
    while (!open && j->at < EM4305_WORDS && !(j->want >> j->at & 1u))
        j->at++;
}

/* the next word wanted and not yet asked, J_OVER after the last */
static void next_word(em4305_job_t *j)
{
    do {
        j->at++;
    } while (j->at < EM4305_WORDS && !(j->want >> j->at & 1u));
    j->tries = 0;
    j->step = j->at < EM4305_WORDS ? J_PAUSE : J_OVER;
}

/* the question under way is the first of all */
static bool first_question(const em4305_job_t *j)
{
    return !j->at && !j->tries && !j->attempt;
}

/* a question is over */
static void note(em4305_job_t *j)
{
    if (j->control) { /* what begins the same way here is no answer */
        uint32_t modes = em4305_rx_early(&j->rx);
        for (uint32_t m = 0; m < EM4305_MODES; m++) {
            if (modes >> m & 1u)
                j->heard[m] = 0;
        }
        return;
    }
    if (first_question(j))
        memcpy(j->seen, j->rx.seen, sizeof j->seen);
    if (j->open && !j->found) {
        uint32_t modes = em4305_rx_early(&j->rx);
        for (uint32_t m = 0; m < EM4305_MODES; m++) {
            if (modes >> m & 1u)
                j->heard[m]++;
        }
    }
}

bool em4305_hint(const em4305_job_t *j)
{
    for (uint32_t m = 0; m < EM4305_MODES; m++) {
        if (j->heard[m] >= 2)
            return true;
    }
    return false;
}

static void no_answer(em4305_job_t *j)
{
    note(j);
    if (++j->tries < ASK_TRIES) {
        j->step = J_ASK;
        return;
    }
    if (!j->open || j->found) {
        next_word(j);
        return;
    }
    j->tries = 0;
    if (++j->attempt >= EM4305_LOGINS) {
        /* a tag that only starts over begins every answer alike: ask for what is refused */
        j->control = em4305_hint(j);
        j->step = j->control ? J_ASK : J_OVER;
        return;
    }
    j->login = (uint8_t)((j->first + j->attempt) % EM4305_LOGINS);
    j->step = j->login ? J_LOGIN : J_ASK;
}

/* true: the answer of this question */
static bool answered(em4305_job_t *j)
{
    lf_drain_t d;
    uint16_t e;
    uint32_t word;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (j->raw && first_question(j) && j->raw_n < EM4305_RAW)
            j->raw[j->raw_n++] = e;
        if (!em4305_rx_edge(&j->rx, e, &word))
            continue;
        j->word[j->at] = word;
        j->periods = j->rx.periods;
        j->biphase = j->rx.biphase;
        return true;
    }
    return false;
}

bool em4305_step(em4305_job_t *j, uint32_t now)
{
    em4305_cmd_t c = {EM4305_READ, j->at, 0, j->lead};

    switch (j->step) {
    case J_LOGIN:
        c.op = EM4305_LOGIN;
        c.data = em4305_passwords[j->login - 1u];
        j->step = plat_lf_em4305(&c) ? J_LOGIN_SENT : J_OVER;
        j->t = now;
        break;
    case J_LOGIN_SENT:
        if (plat_lf_busy())
            j->t = now;
        else if (now - j->t >= AFTER_MS)
            j->step = J_ASK;
        break;
    case J_ASK:
        c.word = j->control ? 2 : j->at;
        if (j->at >= EM4305_WORDS) {
            j->step = J_OVER;
            break;
        }
        em4305_rx_begin(&j->rx);
        j->step = plat_lf_em4305(&c) ? J_ANSWER : J_OVER;
        j->t = now;
        break;
    case J_ANSWER:
        if (j->control) {
            answered(j);
            if (now - j->t >= ANSWER_MS) {
                note(j);
                j->step = J_OVER;
            }
        } else if (answered(j) && (j->at || !j->open || em4305_type(j->word[0]))) {
            note(j);
            j->got |= (uint16_t)(1u << j->at);
            j->found |= j->open;
            next_word(j);
            j->t = now;
        } else if (now - j->t >= ANSWER_MS) {
            no_answer(j);
        }
        break;
    case J_PAUSE:
        if (now - j->t >= PAUSE_MS)
            j->step = J_ASK;
        break;
    default:
        return true;
    }
    return j->step == J_OVER;
}

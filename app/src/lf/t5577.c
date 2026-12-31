/* SPDX-License-Identifier: MIT */
/* The answer is Manchester, the 32 bits over and over: one straight after the other, or each
 * followed by the terminator. Rising edge to rising edge is not shifted by the board; the falling
 * edge between only has to say which half is how long. */
#include "t5577.h"

#include <string.h>

#include "plat.h"

#define SAME_LEAST 64u /* bits equal to the one 32 before: the word three times */
#define LOST_US    0x7FFFu

/* half bits, the first in bit 7: H L H H H L H H, or the other way up */
#define MARK          0xBBu
#define MARK_INVERTED 0x44u
#define MARK_HALVES   8u
#define WORD_HALVES   64u

/* 64, 32, 16, 40, 50 periods per bit */
static const uint16_t halves_us[T55_RATES] = {256, 128, 64, 160, 200};

/* docs/spec/lf_125k.md section 5 */
const uint32_t t55_passwords[T55_PASSWORDS] = {0x19920427u, 0x51243648u, 0x000D8787u};

static struct {
    bool open;
    uint8_t n; /* data blocks */
    uint32_t word[1 + T55_DATA_MOST];
    bool has_own, sealed;
    uint32_t own, seal;
} lock;

bool t55_read_frame(uint32_t page, uint32_t block, t55_frame_t *f)
{
    if (!((page == 0 && block <= 7) || (page == 1 && (block == 1 || block == 2))))
        return false;
    memset(f, 0, sizeof *f);
    lf_put_bits(f, 2u | page, 2);
    lf_put_bits(f, 0, 1);
    lf_put_bits(f, block, 3);
    return true;
}

uint32_t t55_em4100_config(uint32_t periods)
{
    return periods == 64 ? 0x00148040u : periods == 32 ? 0x00088040u : periods == 16 ? 0x00048040u : 0;
}

/* data rate 8, 16, 32, 40, 50, 64 .. in bits 20 to 18 */
static uint32_t rate_code(uint32_t periods)
{
    static const uint8_t of[] = {16, 32, 40, 50, 64};

    for (uint32_t i = 0; i < sizeof of; i++) {
        if (of[i] == periods)
            return i + 1;
    }
    return ~0u;
}

uint32_t t55_periods(uint32_t block0)
{
    static const uint8_t of[8] = {0, 16, 32, 40, 50, 64};

    /* modulation in bits 16 to 12, 8 is Manchester */
    return (block0 >> 12 & 31) == 8 ? of[block0 >> 18 & 7] : 0;
}

uint32_t t55_content(uint32_t block0)
{
    if ((block0 & ~T55_NAMED) || (block0 & T55_PWD_MODE) || !t55_periods(block0))
        return 0;
    return block0 >> 5 & 7;
}

void t55_lock_close(void)
{
    memset(&lock, 0, sizeof lock);
}

bool t55_lock_open(uint32_t block0, const uint32_t *data, uint32_t n)
{
    /* the settings that may be written, each with its number of blocks */
    static const struct {
        uint32_t config;
        uint8_t n;
    } table[] = {{0x00148040u, 2}, {0x00088040u, 2}, {0x00048040u, 2},
                 {T55_HID_CONFIG, 3}, {T55_FDXB_CONFIG, 4}};
    uint32_t i = 0;

    t55_lock_close();
    while (i < sizeof table / sizeof table[0] && !(table[i].config == block0 && table[i].n == n))
        i++;
    if (i == sizeof table / sizeof table[0] && !(n && t55_content(block0) == n))
        return false;
    lock.open = true;
    lock.n = (uint8_t)n;
    lock.word[0] = block0;
    memcpy(lock.word + 1, data, n * sizeof data[0]);
    return true;
}

static bool may_open(uint32_t password)
{
    uint32_t i = 0;

    while (i < T55_PASSWORDS && t55_passwords[i] != password)
        i++;
    return i < T55_PASSWORDS || (lock.has_own && password == lock.own);
}

void t55_lock_own(uint32_t password)
{
    lock.has_own = lock.open;
    lock.own = password;
}

bool t55_lock_seal(uint32_t password)
{
    lock.sealed = lock.open && lock.n < T55_DATA_MOST && may_open(password);
    lock.seal = password;
    return lock.sealed;
}

bool t55_write_frame(uint32_t block, uint32_t data, const uint32_t *password, t55_frame_t *f)
{
    if (!lock.open)
        return false;
    bool opened = block <= lock.n && data == lock.word[block];
    bool sealing = lock.sealed && !password &&
                   ((block == T55_DATA_MOST && data == lock.seal) ||
                    (!block && (data == (lock.word[0] | T55_PWD_MODE) || data == T55_TEMP_CONFIG)));
    if (!opened && !sealing)
        return false;
    if (password && (block || !may_open(*password)))
        return false;
    memset(f, 0, sizeof *f);
    lf_put_bits(f, 2, 2); /* page 0 */
    if (password)
        lf_put_bits(f, *password, 32);
    lf_put_bits(f, 0, 1); /* the lock bit: never */
    lf_put_bits(f, data, 32);
    lf_put_bits(f, block, 3);
    return true;
}

static void restart(t55_rate_t *s);

void t55_rx_id(t55_rx_t *r)
{
    memset(r, 0, sizeof *r);
    for (uint32_t i = 0; i < T55_RATES; i++)
        restart(&r->rate[i]);
}

void t55_rx_block(t55_rx_t *r, const t55_ref_t *ref)
{
    t55_rx_id(r);
    r->block = true;
    r->ref = *ref;
}

bool t55_rx_coming(const t55_rx_t *r)
{
    if (r->has_said && r->said_terminator) /* three came, and they are not the production data */
        return false;
    for (uint32_t i = 0; i < T55_RATES; i++) {
        if (r->rate[i].chain)
            return true;
    }
    return false;
}

bool t55_production(uint32_t w)
{
    uint32_t maker = w >> 16 & 0xFF;

    return w >> 24 == 0xE0 && (maker == 0x15 || maker == 0x39 || maker == 0x65);
}

const char *t55_maker(uint8_t maker)
{
    return maker == 0x15 ? "Atmel" : maker == 0x39 ? "Silicon Craft" : maker == 0x65 ? "Tendyron copy" : "?";
}

void t55_made(uint32_t b1, uint32_t b2, t55_made_t *out)
{
    out->maker = (uint8_t)(b1 >> 16);
    out->type = b1 >> 11 & 31;
    out->revision = b1 >> 8 & 7;
    out->year = b1 >> 4 & 15;
    out->quarter = b1 >> 2 & 3;
    out->lot = (uint16_t)((b1 & 3) << 12 | b2 >> 20);
    out->wafer = b2 >> 15 & 31;
    out->die = b2 & 0x7FFF;
}

bool t55_fits(uint32_t block0, uint32_t periods, bool terminator)
{
    return (block0 >> 18 & 7) == rate_code(periods) && (block0 >> 12 & 31) == 8 && (block0 >> 3 & 1) == terminator;
}

bool t55_factory(uint32_t block0)
{
    return block0 == 0x000880E0u || block0 == 0x000880E8u;
}

int t55_settings(uint32_t block0, bool known, uint32_t periods, bool terminator)
{
    if (!known || !t55_fits(block0, periods, terminator))
        return -1;
    return t55_factory(block0);
}

static uint32_t rotate(uint32_t w, uint32_t n)
{
    return n ? w << n | w >> (32 - n) : w;
}

static void restart(t55_rate_t *s)
{
    for (uint32_t p = 0; p < 2; p++)
        s->bit[p].n = s->bit[p].same = s->bit[p].have_first = 0;
    s->levels = 0;
    s->at = 0xFF;
    s->chain = 0;
}

/* a word that starts at half bit `start`: when, after the command, less than `every` */
static uint32_t starts_at(const t55_rx_t *r, const t55_rate_t *s, uint32_t start, uint32_t half, uint32_t every)
{
    int32_t us = (int32_t)r->rise + (int32_t)(start - s->pos) * (int32_t)half, m = (int32_t)(every * half);

    return (uint32_t)((us % m + m) % m);
}

bool t55_same(uint32_t a, uint32_t b)
{
    for (uint32_t n = 0; n < 32; n++)
        if (rotate(a, n) == b || rotate(a, n) == ~b)
            return true;
    return false;
}

/* bit b of parity p has just come and the last 32 repeat: is it a word to take? */
static bool take(t55_rx_t *r, t55_rate_t *s, uint32_t i, uint32_t p, uint32_t b, uint32_t *word)
{
    uint32_t reg = s->bit[p].reg, half = halves_us[i];

    if (!r->block && !(r->has_said && r->said_terminator)) {
        r->said = reg;
        r->said_half = (uint16_t)half;
        r->said_inverted = false;
        r->has_said = true;
    }
    if (r->block) { /* the word starts where the bit index is a multiple of 32 */
        *word = rotate(reg, (31 - b) & 31) ^ (r->ref.inverted ? ~0u : 0);
        return true;
    }
    uint32_t found = 0, at = 0;
    bool inverted = false;
    for (uint32_t turn = 0; turn < 32; turn++) {
        for (uint32_t inv = 0; inv < 2; inv++) {
            uint32_t w = rotate(reg, turn) ^ (inv ? ~0u : 0);
            if (!t55_production(w))
                continue;
            if (found++)
                return false; /* two readings: none */
            *word = w;
            at = turn;
            inverted = inv;
        }
    }
    if (!found)
        return false;
    /* reg holds bits b-31..b */
    uint32_t start = p + 2 * (b + 1 - 32 + at);
    r->ref.half = (uint16_t)half;
    r->ref.inverted = inverted;
    r->ref.terminator = false;
    r->ref.at = starts_at(r, s, start, half, WORD_HALVES);
    return true;
}

/* three words behind marks, all the same */
static bool take_marked(t55_rx_t *r, t55_rate_t *s, uint32_t i, uint32_t at, uint32_t *word)
{
    uint32_t w = s->last, half = halves_us[i];

    if (r->block) {
        if (!r->ref.terminator || s->inverted != r->ref.inverted)
            return false;
        *word = w;
        return true;
    }
    if (!t55_production(w)) {
        r->said = w;
        r->said_half = (uint16_t)half;
        r->said_inverted = s->inverted;
        r->has_said = r->said_terminator = true;
        return false;
    }
    r->ref.half = (uint16_t)half;
    r->ref.inverted = s->inverted;
    r->ref.terminator = true;
    r->ref.at = starts_at(r, s, at + 1 - WORD_HALVES, half, WORD_HALVES + MARK_HALVES);
    *word = w;
    return true;
}

/* one half bit at position at, for the form with marks */
static bool behind_mark(t55_rx_t *r, t55_rate_t *s, uint32_t i, uint32_t at, bool level, uint32_t *word)
{
    s->levels = (uint8_t)(s->levels << 1 | level);
    if (s->at < 0xFF)
        s->at++;
    if (s->levels == MARK || s->levels == MARK_INVERTED) {
        if (s->at != WORD_HALVES + MARK_HALVES || s->inverted != (s->levels == MARK_INVERTED))
            s->chain = 0;
        s->inverted = s->levels == MARK_INVERTED;
        s->at = 0;
        s->word = 0;
        s->broken = false;
        return false;
    }
    if (s->at > WORD_HALVES)
        return false;
    if (s->at & 1) {
        s->first = level;
        return false;
    }
    s->broken |= s->first == level; /* no change in the middle: not a bit */
    s->word = s->word << 1 | (s->first ^ s->inverted);
    if (s->at < WORD_HALVES)
        return false;
    if (s->broken) {
        s->chain = 0;
        return false;
    }
    s->chain = s->chain && s->word == s->last ? (uint8_t)(s->chain < 3 ? s->chain + 1 : 3) : 1;
    s->last = s->word;
    return s->chain >= 3 && take_marked(r, s, i, at, word);
}

/* one half bit at position at */
static bool half_bit(t55_rx_t *r, t55_rate_t *s, uint32_t i, uint32_t at, bool level, uint32_t *word)
{
    bool got = behind_mark(r, s, i, at, level, word);

    if (r->block && r->ref.terminator) /* only what stands behind a mark */
        return got;
    for (uint32_t p = 0; p < (r->block ? 1u : 2u); p++) {
        if (!((at - p) & 1)) {
            s->bit[p].first = level;
            s->bit[p].have_first = true;
            continue;
        }
        if (!s->bit[p].have_first)
            continue;
        s->bit[p].have_first = false;
        bool v = s->bit[p].first;
        if (v == level) { /* no change in the middle: not a bit */
            s->bit[p].n = s->bit[p].same = 0;
            continue;
        }
        if (s->bit[p].n >= 32)
            s->bit[p].same = (s->bit[p].reg >> 31) != v ? 0 : s->bit[p].same < 0xFF ? s->bit[p].same + 1 : 0xFF;
        s->bit[p].reg = s->bit[p].reg << 1 | v;
        if (s->bit[p].n < 0xFF)
            s->bit[p].n++;
        if (s->bit[p].same >= SAME_LEAST && !got)
            got = take(r, s, i, p, (at - 1 - p) / 2, word);
    }
    return got;
}

static bool rising(t55_rx_t *r, uint32_t i, bool placed, uint32_t next, uint32_t *word)
{
    t55_rate_t *s = &r->rate[i];
    uint32_t half = halves_us[i], t = r->t;
    bool grid = r->block && !r->ref.terminator, got = false;

    if (r->have_rise && r->have_fall && placed) {
        uint32_t d = t - r->rise, n = (d + half / 2) / half;
        uint32_t off = d > n * half ? d - n * half : n * half - d;
        /* almost any rounding: the repeats say what is right */
        if (n >= 2 && n <= 5 && off <= half * 15 / 32 && (!grid || next == s->pos + n)) {
            /* H L, HH L or H LL, and at a mark HHH L, H LLL, HHH LL or HH LLL */
            int32_t longer = (int32_t)(r->fall - r->rise) - (int32_t)(t - r->fall);
            uint32_t high = n == 2 ? 1 : n == 3 ? (longer > 0 ? 2 : 1) : n == 5 ? (longer > 0 ? 3 : 2) :
                            longer > (int32_t)half ? 3 : longer < -(int32_t)half ? 1 : 2;
            for (uint32_t k = 0; k < n; k++)
                got |= half_bit(r, s, i, s->pos + k, k < high, word);
            s->pos += n;
            return got;
        }
    }
    restart(s);
    s->pos = next;
    return false;
}

bool t55_rx_edge(t55_rx_t *r, uint16_t edge, uint32_t *word)
{
    uint32_t us = edge & ~LF_HIGH;

    if (!edge || us >= LOST_US) {
        r->untimed = true;
        r->have_rise = false;
        for (uint32_t i = 0; i < T55_RATES; i++)
            restart(&r->rate[i]);
        return false;
    }
    r->t += us;
    bool grid = r->block && !r->ref.terminator;
    if (grid && r->untimed)
        return false;
    if (!(edge & LF_HIGH)) {
        r->fall = r->t;
        r->have_fall = r->have_rise;
        return false;
    }
    bool got = false, placed = true;
    for (uint32_t i = 0; i < T55_RATES && !got; i++) {
        uint32_t half = halves_us[i], next = 0;
        if (r->block && half != r->ref.half)
            continue;
        if (grid) { /* the position is that of the time, or the edge does not belong */
            uint32_t x = r->t + WORD_HALVES * half - r->ref.at;
            next = (x + half / 2) / half;
            uint32_t off = x > next * half ? x - next * half : next * half - x;
            placed = off <= half / 4;
        }
        got = rising(r, i, placed, next, word);
    }
    r->rise = r->t;
    r->have_rise = placed;
    r->have_fall = false;
    return got;
}

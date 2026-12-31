/* SPDX-License-Identifier: MIT */
/* Rising edge to rising edge is not shifted by the board; the falling edge between only has to say
 * how much of it was high. The half bits are kept, and looked at where a terminator ends (SID) or
 * after 448 bits without one (GID). */
#include "lf_id.h"

#include <stdio.h>
#include <string.h>

#include "em4100.h"
#include "plat.h"
#include "t5577.h"
#include "text.h"

#define OFF_US      16u                    /* a distance from a whole number of half bits */
#define MARK        0xBBu                  /* H L H H H L H H */
#define MARK_HALVES 8u
#define RING_HALVES (32u * LFID_RING)
#define GID_HALVES  (2u * LFID_GID_BITS)

static const uint16_t half_us[LFID_RATES] = {256, 200, 160, 128};
static const uint8_t periods_of[LFID_RATES] = {64, 50, 40, 32};

static void restart(lfid_rate_t *r)
{
    r->pos = r->quiet = r->mark = r->next = 0;
    r->run = r->hist = 0;
    r->seen_n = 0;
    r->phase = 2;
}

void lfid_init(lfid_t *d)
{
    memset(d, 0, sizeof *d);
    for (uint32_t i = 0; i < LFID_RATES; i++)
        restart(&d->rate[i]);
}

static uint32_t half_at(const lfid_rate_t *r, uint32_t p)
{
    return r->half[p / 32 % LFID_RING] >> (p % 32) & 1u;
}

/* Manchester from `at`, n bits: 1 = high, low. False at a pair that is not one. */
static bool bits_at(const lfid_rate_t *r, uint32_t at, uint32_t n, uint32_t *w)
{
    memset(w, 0, (n + 31) / 32 * sizeof w[0]);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = half_at(r, at + 2 * i);
        if (a == half_at(r, at + 2 * i + 1))
            return false;
        w[i / 32] |= a << (31 - i % 32);
    }
    return true;
}

static bool all_equal(const uint32_t *w, uint32_t n)
{
    uint32_t v = w[0];

    for (uint32_t i = 1; i < n; i++) {
        if (w[i] != v)
            return false;
    }
    return v == 0 || v == 0xFFFFFFFFu;
}

/* bit i of the content turned by `by`, n words */
static uint32_t turned_word(const uint32_t *w, uint32_t n, uint32_t by, uint32_t i)
{
    uint32_t at = (by / 32 + i) % n, s = by % 32;

    return s ? w[at] << s | w[(at + 1) % n] >> (32 - s) : w[at];
}

static uint32_t bit_of(const uint32_t *w, uint32_t n, uint32_t i)
{
    i %= 32 * n;
    return w[i / 32] >> (31 - i % 32) & 1u;
}

/* without a mark the start is unknown: the smallest of all rotations */
static void smallest(uint32_t *w, uint32_t n)
{
    uint32_t best = 0;

    for (uint32_t by = 1; by < 32 * n; by++) {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t a = turned_word(w, n, by, i), b = turned_word(w, n, best, i);
            if (a != b) {
                if (a < b)
                    best = by;
                break;
            }
        }
    }
    uint32_t out[LFID_WORDS];
    for (uint32_t i = 0; i < n; i++)
        out[i] = turned_word(w, n, best, i);
    memcpy(w, out, n * sizeof w[0]);
}

/* nine ones, a last 0 and all but two of the 14 parities: an EM4100 frame, whole or damaged */
static bool like_em4100(uint64_t f)
{
    uint32_t columns = 0, wrong = 0;

    if (f >> 55 != 0x1FF || (f & 1))
        return false;
    for (uint32_t i = 0; i < 10; i++) {
        uint32_t row = (uint32_t)(f >> (50 - 5 * i)) & 0x1F;
        wrong += (row ^ row >> 1 ^ row >> 2 ^ row >> 3 ^ row >> 4) & 1u;
        columns ^= row >> 1;
    }
    columns ^= (uint32_t)(f >> 1) & 0xF;
    wrong += (columns & 1) + (columns >> 1 & 1) + (columns >> 2 & 1) + (columns >> 3 & 1);
    return wrong <= 2;
}

/* an EM4100 frame, or FDX-B heard as Manchester: that tag is no GID */
static bool other_kind(const uint32_t *w, uint32_t n)
{
    uint32_t bits = 32 * n;

    if (n <= 2) {
        for (uint32_t by = 0; by < 64; by++) {
            uint64_t f = 0;
            for (uint32_t i = 0; i < 64; i++)
                f = f << 1 | bit_of(w, n, by + i);
            if (like_em4100(f) || like_em4100(~f))
                return true;
        }
    }
    if (n != 4)
        return false;
    /* biphase: a bit is whether two of these differ; ten 0, a 1, then a 1 after every 8 */
    for (uint32_t by = 0; by < bits; by++) {
        uint32_t i = 0;
        for (; i < 11; i++) {
            if ((bit_of(w, n, by + i) ^ bit_of(w, n, by + i + bits - 1)) != (i == 10))
                break;
        }
        if (i < 11)
            continue;
        uint32_t g = 0;
        while (g < 13 && (bit_of(w, n, by + 19 + 9 * g) ^ bit_of(w, n, by + 18 + 9 * g)))
            g++;
        if (g == 13)
            return true;
    }
    return false;
}

static bool give(const uint32_t *w, uint32_t n, uint32_t rate, bool mark, lfid_found_t *out)
{
    memset(out, 0, sizeof *out);
    memcpy(out->w, w, n * sizeof w[0]);
    out->n = (uint8_t)n;
    out->periods = periods_of[rate];
    out->mark = mark;
    return true;
}

/* a terminator has ended at r->pos */
static bool terminator(lfid_rate_t *r, uint32_t rate, lfid_found_t *out)
{
    uint32_t from = r->mark, len = from ? r->pos - MARK_HALVES - from : 0, w[LFID_WORDS];

    r->mark = r->pos;
    if (!len || r->pos < from + MARK_HALVES || len % 64 || len > 64 * LFID_WORDS ||
        !bits_at(r, from, len / 2, w) || all_equal(w, len / 64)) {
        r->seen_n = 0;
        return false;
    }
    uint32_t n = len / 64;
    if (r->seen_n == n && !memcmp(r->seen, w, n * sizeof w[0]))
        return give(w, n, rate, true, out);
    memcpy(r->seen, w, n * sizeof w[0]);
    r->seen_n = (uint8_t)n;
    return false;
}

/* 448 bits without three equal halves: the shortest repeat */
static bool repeating(lfid_rate_t *r, uint32_t rate, lfid_found_t *out)
{
    uint32_t end = r->pos - ((r->pos ^ r->phase) & 1u), w[LFID_GID_BITS / 32];
    uint32_t n;

    r->next = r->quiet + 64;
    if (end < GID_HALVES || !bits_at(r, end - GID_HALVES, LFID_GID_BITS, w))
        return false;
    for (n = 1; n <= LFID_WORDS; n++) {
        uint32_t i = 0;
        while (i + n < LFID_GID_BITS / 32 && w[i] == w[i + n])
            i++;
        if (i + n == LFID_GID_BITS / 32)
            break;
    }
    /* alternating bits look like equal ones of twice the time */
    if (n > LFID_WORDS || all_equal(w, n) || (n == 1 && (w[0] == 0x55555555u || w[0] == 0xAAAAAAAAu)) ||
        other_kind(w, n))
        return false;
    smallest(w, n);
    return give(w, n, rate, false, out);
}

static bool push(lfid_rate_t *r, uint32_t rate, uint32_t level, lfid_found_t *out)
{
    uint32_t *to = &r->half[r->pos / 32 % LFID_RING], mask = 1u << (r->pos % 32);

    r->run = r->pos && (r->hist & 1u) == level ? (uint8_t)(r->run + 1) : 1;
    *to = level ? *to | mask : *to & ~mask;
    r->hist = (uint8_t)(r->hist << 1 | level);
    r->pos++;
    r->quiet = r->run >= 3 ? 0 : r->quiet + 1;
    if (r->run > 3) {
        restart(r);
        return false;
    }
    if (!r->quiet)
        r->next = 0;
    if (r->run == 2)
        r->phase = (uint8_t)((r->pos - 1) & 1u); /* a bit starts with the second of the two */
    if (r->pos >= MARK_HALVES && r->hist == MARK)
        return terminator(r, rate, out);
    if (r->phase < 2 && r->quiet >= GID_HALVES + 2 && r->quiet >= r->next)
        return repeating(r, rate, out);
    return false;
}

bool lfid_edge(lfid_t *d, uint16_t edge, lfid_found_t *out)
{
    if (!edge) {
        for (uint32_t i = 0; i < LFID_RATES; i++)
            restart(&d->rate[i]);
        d->rising = d->fell = false;
        d->since = 0;
        return false;
    }
    d->since += edge & ~LF_HIGH;
    if (!(edge & LF_HIGH)) {
        d->fall = d->since;
        d->fell = true;
        return false;
    }
    uint32_t us = d->since, high = d->fall;
    bool whole = d->rising && d->fell;
    d->since = 0;
    d->rising = true;
    d->fell = false;
    if (!whole)
        return false;
    bool got = false;
    for (uint32_t i = 0; i < LFID_RATES; i++) {
        lfid_rate_t *r = &d->rate[i];
        uint32_t t = half_us[i], k = (us + t / 2) / t;
        if (k < 2 || k > 6 || us + OFF_US < k * t || us > k * t + OFF_US) {
            restart(r);
            continue;
        }
        uint32_t a = (high + t / 2) / t;
        a = a < 1 ? 1 : a > k - 1 ? k - 1 : a;
        for (uint32_t h = 0; h < k && !got; h++)
            got = push(r, i, h < a, out);
    }
    return got;
}

bool lfid_more(const lfid_t *d)
{
    for (uint32_t i = 0; i < LFID_RATES; i++) {
        const lfid_rate_t *r = &d->rate[i];
        /* a second terminator to come, or 448 bits not yet looked at */
        if (r->seen_n || (r->phase < 2 && r->quiet >= 128 && !r->next))
            return true;
    }
    return false;
}

/* ---- the card ---- */

uint32_t lfid_config(uint32_t periods, uint32_t n, bool mark)
{
    uint32_t rate = periods == 64 ? 5 : periods == 50 ? 4 : periods == 40 ? 3 : periods == 32 ? 2 : 0;

    return rate << 18 | 8u << 12 | n << 5 | (mark ? 8u : 0);
}

/* blocks 0..n known, with block 0 */
static void set_content(card_t *c, uint32_t periods, uint32_t n, bool mark)
{
    c->periods = (uint16_t)periods;
    c->t55[T55_PAGE0] = lfid_config(periods, n, mark);
    c->t55_known = (uint16_t)((((2u << n) - 1u) << T55_PAGE0) | (mark ? T55_TERMINATOR : 0));
    for (uint32_t i = n + 1; i < T55_WORDS - T55_PAGE0; i++)
        c->t55[T55_PAGE0 + i] = 0;
}

void lfid_card(card_t *c, const lfid_found_t *f)
{
    c->kind = f->mark ? CARD_SID : CARD_GID;
    c->khz = 125;
    memcpy(c->t55 + T55_PAGE0 + 1, f->w, f->n * sizeof f->w[0]);
    set_content(c, f->periods, f->n, f->mark);
}

uint32_t lfid_bytes(const card_t *c, uint8_t out[LFID_BYTES])
{
    uint32_t n = 4 * lfid_words(c);

    for (uint32_t i = 0; i < n; i++)
        out[i] = (uint8_t)(c->t55[T55_PAGE0 + 1 + i / 4] >> (24 - 8 * (i % 4)));
    return n;
}

bool lfid_t55_can(const card_t *c)
{
    if (c->kind != CARD_T5577 || !(c->t55_known >> T55_PAGE0 & 1))
        return false;
    uint32_t block0 = c->t55[T55_PAGE0], n = t55_content(block0), periods = t55_periods(block0);

    if (!n || periods < 32)
        return false;
    for (uint32_t i = 1; i <= n; i++) {
        if (!(c->t55_known >> (T55_PAGE0 + i) & 1))
            return false;
    }
    return !all_equal(c->t55 + T55_PAGE0 + 1, n);
}

bool lfid_from_t55(card_t *c)
{
    if (!lfid_t55_can(c))
        return false;
    uint32_t block0 = c->t55[T55_PAGE0];
    bool mark = block0 & 8u;

    c->kind = mark ? CARD_SID : CARD_GID;
    c->khz = 125;
    memset(c->t55, 0, T55_PAGE0 * sizeof c->t55[0]); /* the chip's production data stays behind */
    set_content(c, t55_periods(block0), t55_content(block0), mark);
    return true;
}

void lfid_new(card_t *c, card_kind_t kind)
{
    memset(c, 0, sizeof *c);
    c->kind = kind;
    c->khz = 125;
    c->t55[T55_PAGE0 + 1] = 0x01234567u;
    set_content(c, 64, 1, kind == CARD_SID);
}

static const char *not_id(const card_t *c)
{
    return card_is_id(c) ? NULL : T("not a SID or GID card");
}

static const char *content_ok(const uint32_t *w, uint32_t n)
{
    return all_equal(w, n) ? T("all bits equal: a reader sees nothing") : NULL;
}

static const char *take(card_t *c, const uint32_t *w, uint32_t n)
{
    const char *why = content_ok(w, n);

    if (why)
        return why;
    memcpy(c->t55 + T55_PAGE0 + 1, w, n * sizeof w[0]);
    set_content(c, c->periods, n, c->kind == CARD_SID);
    return NULL;
}

const char *lfid_set_data(card_t *c, const uint8_t *data, uint32_t n)
{
    uint32_t w[LFID_WORDS] = {0};

    if (not_id(c))
        return not_id(c);
    if (!n || n % 4 || n > LFID_BYTES)
        return T("4 to 28 bytes, in fours");
    for (uint32_t i = 0; i < n; i++)
        w[i / 4] |= (uint32_t)data[i] << (24 - 8 * (i % 4));
    return take(c, w, n / 4);
}

const char *lfid_set_length(card_t *c, uint32_t bytes)
{
    uint32_t w[LFID_WORDS] = {0};

    if (not_id(c))
        return not_id(c);
    if (!bytes || bytes % 4 || bytes > LFID_BYTES)
        return T("4 to 28 bytes, in fours");
    uint32_t n = lfid_words(c), m = bytes / 4;
    memcpy(w, c->t55 + T55_PAGE0 + 1, (n < m ? n : m) * sizeof w[0]);
    return take(c, w, m);
}

const char *lfid_set_word(card_t *c, uint32_t i, uint32_t word)
{
    uint32_t w[LFID_WORDS] = {0};

    if (not_id(c))
        return not_id(c);
    uint32_t n = lfid_words(c);
    if (i >= n)
        return T("no such block");
    memcpy(w, c->t55 + T55_PAGE0 + 1, n * sizeof w[0]);
    w[i] = word;
    return take(c, w, n);
}

const char *lfid_set_periods(card_t *c, uint32_t periods)
{
    if (not_id(c))
        return not_id(c);
    if (periods != 32 && periods != 40 && periods != 50 && periods != 64)
        return "32, 40, 50 or 64";
    set_content(c, periods, lfid_words(c), c->kind == CARD_SID);
    return NULL;
}

void lfid_short(const card_t *c, char *out, size_t size)
{
    ok_snprintf(out, size, "%s %08lX%s", lfid_name(c->kind), (unsigned long)c->t55[T55_PAGE0 + 1],
             lfid_words(c) > 1 ? ".." : "");
}

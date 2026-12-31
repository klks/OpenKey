/* SPDX-License-Identifier: MIT */
/* The EM4305 of fake_rf.c, from docs/spec/em4305.md: frames, logins, words and what it sends. */
#include "fake_rf_int.h"

fake_em_t fake_em;

static uint32_t reverse(uint32_t w)
{
    uint32_t r = 0;

    for (uint32_t i = 0; i < 32; i++)
        r |= (w >> i & 1u) << (31 - i);
    return r;
}

/* carrier periods per bit, as word 4 says */
static uint32_t periods(void)
{
    return (fake_em.word[4] & 63u) * 2 + 2;
}

/* what it sends by itself: words 5 to the last of its setting */
void em4305_regular(void)
{
    fake_tag.periods = periods() == 32 ? 32 : 64; /* the only two it is modelled at */
    uint32_t last = fake_em.word[4] >> 14 & 15u;

    lf.n = last >= 5 && !fake_em.silent ? last - 4 : 0;
    if (lf.n > 8)
        lf.n = 8;
    lf.mark = 0;
    for (uint32_t i = 0; i < lf.n; i++)
        lf.words[i] = reverse(fake_em.word[5 + i]);
}

bool em4305_biphase(void)
{
    return (fake_em.word[4] >> 6 & 3u) == 2;
}

static void stream(uint64_t from)
{
    lf.zero = from;
    lf.pos = fake_tag.start_half;
    lf.level = false;
    lf.last_at = from;
    coded_start();
    if (!lf.n) {
        lf.next_at = UINT64_MAX;
    } else if (em4305_biphase()) { /* a change where the first bit begins */
        lf.next_at = from;
        lf.level = true;
    } else {
        next_edge();
    }
}

static void add(uint32_t *bits, uint32_t v)
{
    if (v)
        lf.words[*bits / 32] |= 1u << (31 - *bits % 32);
    (*bits)++;
}

/* preamble, and with data the 45 bits of a word; then what it sends by itself */
static void answer(uint64_t end, bool accepted, const uint32_t *data)
{
    uint32_t own[8], words, n = 0, columns = 0;

    em4305_regular();
    words = lf.n;
    memcpy(own, lf.words, sizeof own);
    memset(lf.words, 0, sizeof lf.words);
    for (uint32_t i = 0; i < 8; i++)
        add(&n, (accepted ? 0x0Au : 0x01u) >> (7 - i) & 1u);
    for (uint32_t i = 0; data && i < 4; i++) {
        uint32_t b = *data >> (8 * i) & 0xFF, p = 0;
        for (uint32_t k = 0; k < 8; k++) {
            add(&n, b >> k & 1u);
            p ^= b >> k & 1u;
        }
        add(&n, p);
        columns ^= b;
    }
    if (data) {
        for (uint32_t k = 0; k < 8; k++)
            add(&n, columns >> k & 1u);
        add(&n, 0);
    }
    for (uint32_t i = 0; words && n < 256; i++)
        add(&n, own[i / 32 % words] >> (31 - i % 32) & 1u);
    if (fake_em.garble)
        lf.words[0] ^= 1u << 20; /* a bit of the first byte */
    lf.n = 8;
    lf.half = periods() * 4000u;
    stream(end + 300);
    while (lf.next_at < end + fake_em.blind_us) { /* PB5 stays high */
        lf.last_at = lf.next_at;
        next_edge();
    }
    lf.last_at = end;
}

/* a T5577 would take a 38 or 70 bit command beginning with 1 as a write: from any gap on */
static void never_a_t5577_write(const uint32_t *periods, uint32_t n)
{
    for (uint32_t start = 0; start < n; start += 2) {
        uint32_t bits = 0, first = 0;
        for (uint32_t i = start + 1; i + 1 < n; i += 2, bits++) {
            bool one = periods[i] >= 48 && periods[i] <= 64;
            if (!one && !(periods[i] >= 16 && periods[i] <= 32))
                break;
            if (!bits)
                first = one;
        }
        if (first && (bits == 38 || bits == 70))
            violation("an EM4305 frame a T5577 takes as a write");
    }
}

/* n bits as sent, the lowest of the value first */
static uint32_t value(const uint8_t *bit, uint32_t n)
{
    uint32_t v = 0;

    for (uint32_t i = 0; i < n; i++)
        v |= (uint32_t)bit[i] << i;
    return v;
}

static uint32_t word_of(const uint8_t *bit)
{
    uint32_t w = 0, columns = 0;

    for (uint32_t i = 0; i < 4; i++) {
        uint32_t b = value(bit + 9 * i, 8), p = 0;
        for (uint32_t k = 0; k < 9; k++)
            p ^= bit[9 * i + k];
        if (p)
            violation("EM4305: a row parity");
        w |= b << (8 * i);
        columns ^= b;
    }
    if (value(bit + 36, 8) != columns || bit[44])
        violation("EM4305: the column parity");
    return w;
}

static uint32_t address(const uint8_t *bit)
{
    uint32_t a = value(bit, 6), p = 0;

    for (uint32_t i = 0; i < 7; i++)
        p ^= bit[i];
    if (p || a > 15)
        violation("EM4305: the address");
    return a & 15;
}

static void take(const lf_frame_t *f, uint32_t lead, uint64_t end)
{
    lf_timing_t t = em4305_timing(lead);
    uint32_t periods[2 * LF_BITS_MAX + 2], n = lf_segments(f), bits = 0;
    uint8_t bit[64];

    if (lead != 320 && lead != 440)
        violation("EM4305: the start gap");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t us = lf_segment_us(f, &t, i);
        periods[i] = us / 8;
        if (i && !(i & 1) && us != EM4305_GAP_US)
            violation("EM4305: a gap");
        if (!(i & 1))
            continue;
        while (us >= EM4305_ONE_US && bits < 63) {
            bit[bits++] = 1;
            us -= EM4305_ONE_US;
        }
        if (us == EM4305_ZERO_US && bits < 63)
            bit[bits++] = 0;
        else if (us)
            violation("EM4305: a carrier that is neither 0 nor 1");
    }
    never_a_t5577_write(periods, n);

    fake_em.frames++;
    bool there = fake_tag.present && fake_tag.em4305 && fake_tag.at125 && lf.khz == 125 &&
                 !(fake_em.away_from && fake_em.frames >= fake_em.away_from && fake_em.frames < fake_em.away_to);
    if (fake_em.swap_at && fake_em.frames == fake_em.swap_at)
        fake_em.word[1] ^= 0x5A5A5A5Au;
    if (bits < 1 || bit[0]) {
        violation("EM4305: no extra 0");
        return;
    }
    const uint8_t *c = bit + 1;
    uint32_t command = c[0] << 3 | c[1] << 2 | c[2] << 1 | c[3];
    bool heard = there && lead >= fake_em.lead_least;

    if (bits == 50 && command == 0x3) {
        uint32_t password = word_of(c + 4);
        if (!heard)
            goto silent;
        fake_em.logged = password == fake_em.word[2];
        answer(end, fake_em.logged, NULL);
    } else if (bits == 12 && command == 0x9) {
        uint32_t a = address(c + 4);
        if (!heard)
            goto silent;
        bool may = a != 2 && (!(fake_em.word[4] >> 18 & 1u) || fake_em.logged);
        answer(end, may, may ? &fake_em.word[a] : NULL);
    } else if (bits == 57 && command == 0x5) {
        uint32_t a = address(c + 4), data = word_of(c + 11);
        fake_em.writes++;
        if (!fake_may_write)
            violation("a write that is not allowed");
        if (a < 4 || a > 6 || (a == 4 && data != 0x0001805Fu && data != 0x0002008Fu))
            violation("EM4305: a word that is never written");
        if (!heard)
            goto silent;
        if (fake_em.order_n < sizeof fake_em.order)
            fake_em.order[fake_em.order_n++] = (uint8_t)a;
        bool may = (!(fake_em.word[4] >> 20 & 1u) || fake_em.logged) && !(fake_em.refuse >> a & 1u);
        if (may)
            fake_em.word[a] = data;
        answer(end, may, NULL);
    } else {
        violation("EM4305: a frame no command has");
    }
    return;
silent:
    /* another tag goes on with what it sends; an absent one says nothing */
    if (fake_tag.present && !fake_tag.em4305) {
        regular();
        stream(end);
    } else {
        lf.next_at = UINT64_MAX;
    }
}

bool plat_lf_em4305(const em4305_cmd_t *c)
{
    lf_frame_t f;
    lf_timing_t t = em4305_timing(c->lead);

    if (!em4305_frame(c, &f))
        return false;
    if (!lf.on || lf.khz != 125 || now_us() < lf.busy_until) {
        violation("a command without the 125 kHz carrier");
        return false;
    }
    uint64_t end = now_us();
    for (uint32_t i = 0; i < lf_segments(&f); i++)
        end += lf_segment_us(&f, &t, i);
    lf.busy_until = end;
    if (c->op == EM4305_WRITE)
        lf.safe_at = end + 6000;
    lf.last_at = end;
    take(&f, c->lead, end);
    return true;
}

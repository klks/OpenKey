/* SPDX-License-Identifier: MIT */
/* docs/spec/nsck.md sections 2, 3 and 5. Nothing here sends a frame. */
#include "nsc.h"

#include <string.h>

#include "fm17580.h"
#include "plat.h"

/* counts at 84 MHz: short 198, long 396 */
#define D_LEAST 99u
#define D_LONG  297u
#define D_MOST  588u

#define READER     0u
#define SETTLE_MS  20u
#define TRY_MS     3u /* the edges of a try take 1 ms */

uint8_t nsc_crc(const uint8_t *p, uint32_t n)
{
    uint8_t crc = 0;

    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (uint8_t)(crc & 1 ? crc >> 1 ^ 0xAB : crc >> 1);
    }
    return crc;
}

void nsc_frame(const uint8_t id[NSC_ID], uint8_t frame[NSC_FRAME])
{
    frame[0] = 0x5A;
    frame[1] = 0x69;
    memcpy(frame + 2, id, NSC_ID);
    frame[7] = nsc_crc(frame, 7);
}

uint32_t nsc_wave(const uint8_t f[NSC_FRAME], uint8_t d[NSC_WAVE_MOST])
{
    uint32_t n = 0, first = f[0] >> 7, before = first;

    for (uint32_t i = 0; i < 64; i++) {
        uint32_t bit = f[i / 8] >> (7 - i % 8) & 1u;
        if (bit != before)
            d[n - 1] += NSC_Q;
        else
            d[n++] = NSC_Q;
        d[n++] = NSC_Q;
        before = bit;
    }
    if (before != first) { /* loops without a seam */
        n--;
        d[0] += NSC_Q;
    }
    return n;
}

static uint8_t swapped(uint8_t x)
{
    return (uint8_t)(x >> 4 | x << 4);
}

void nsc_scramble(const uint8_t f[NSC_FRAME], const uint8_t u[7], uint8_t s[NSC_FRAME])
{
    uint8_t b = (uint8_t)(0x88 ^ u[0] ^ u[1] ^ u[2]); /* the first check byte of the selection */

    s[0] = swapped((uint8_t)(f[0] ^ b ^ 0x3D));
    s[1] = swapped((uint8_t)(f[1] ^ u[4] ^ 0x26));
    s[2] = (uint8_t)(f[2] ^ u[5] ^ 0x87);
    s[3] = (uint8_t)(f[3] ^ u[3] ^ 0xE4);
    s[4] = swapped((uint8_t)(f[4] ^ u[2] ^ 0xBB));
    s[5] = (uint8_t)(f[5] ^ u[6] ^ 0xAA);
    s[6] = swapped((uint8_t)(f[6] ^ u[0] ^ 0x55));
    s[7] = (uint8_t)(f[7] ^ u[1] ^ 0xF0);
}

/* ---- distances to bits ---- */

typedef struct {
    bool synced, half; /* half: one short since the middle of a bit */
    uint32_t bit, have;
    uint64_t last;
} run_t;

/* the bits of one distance: 0, 1, or 2 at the first long; -1: the run is over */
static int step(run_t *r, uint32_t d, uint32_t bits[2])
{
    if (d < D_LEAST || d > D_MOST)
        return -1;
    if (d >= D_LONG) { /* only from middle to middle, so it also gives the place */
        if (r->half)
            return -1;
        int n = 0;
        if (!r->synced) {
            r->synced = true;
            bits[n++] = r->bit; /* which value is which is not known */
        }
        r->bit ^= 1u;
        bits[n++] = r->bit;
        return n;
    }
    if (!r->synced)
        return 0;
    r->half = !r->half;
    if (r->half)
        return 0;
    bits[0] = r->bit;
    return 1;
}

static bool fits(uint64_t w, uint8_t frame[NSC_FRAME])
{
    uint8_t f[NSC_FRAME];

    for (uint32_t i = 0; i < NSC_FRAME; i++)
        f[i] = (uint8_t)(w >> (56 - 8 * i));
    if (f[0] != 0x5A || f[1] != 0x69 || nsc_crc(f, 7) != f[7])
        return false;
    memcpy(frame, f, NSC_FRAME);
    return true;
}

bool nsc_decode(const uint16_t *at, uint32_t n, uint8_t frame[NSC_FRAME])
{
    run_t r = {0};

    for (uint32_t i = 1; i < n; i++) {
        uint32_t bits[2];
        int got = step(&r, (uint16_t)(at[i] - at[i - 1]), bits);
        if (got < 0) {
            r = (run_t){0};
            continue;
        }
        for (int k = 0; k < got; k++) {
            r.last = r.last << 1 | bits[k];
            if (++r.have >= 64 && (fits(r.last, frame) || fits(~r.last, frame)))
                return true;
        }
    }
    return false;
}

uint32_t nsc_bits(const uint16_t *at, uint32_t n, uint8_t *out, uint32_t most)
{
    run_t r = {0};
    uint32_t have = 0;

    memset(out, 0, most);
    for (uint32_t i = 1; i < n && have < 8 * most; i++) {
        uint32_t bits[2];
        int got = step(&r, (uint16_t)(at[i] - at[i - 1]), bits);
        if (got < 0) {
            if (have)
                break;
            r = (run_t){0};
            continue;
        }
        for (int k = 0; k < got && have < 8 * most; k++, have++)
            out[have / 8] |= (uint8_t)(bits[k] << (7 - have % 8));
    }
    return have;
}

/* ---- listening ---- */

enum { L_IDLE, L_RESET, L_BOOT, L_FIELD, L_CAPTURE };

static struct {
    uint8_t phase;
    uint32_t t, started, window;
    uint32_t tries, good, edges, repeats;
    uint8_t word[8];
    bool have;
    uint8_t last[NSC_FRAME];
    uint16_t at[NSC_EDGES];
} l;

void nsc_listen_abort(void)
{
    plat_nsc_stop();
    if (l.phase == L_IDLE)
        return;
    fm_power(READER, false); /* the registers are gone with it */
    l.phase = L_IDLE;
}

void nsc_listen_begin(uint32_t now, uint32_t window_ms)
{
    nsc_listen_abort();
    fm_power(READER, false);
    l.phase = L_RESET;
    l.t = now;
    l.window = window_ms;
    l.tries = l.good = l.edges = l.repeats = 0;
    l.have = false;
}

nsc_stats_t nsc_stats(void)
{
    return (nsc_stats_t){l.tries, l.good, l.edges, l.at, l.repeats, l.word};
}

static nsc_result_t over(nsc_result_t r)
{
    nsc_listen_abort();
    return r;
}

static void arm(uint32_t now)
{
    plat_nsc_capture(l.at, NSC_EDGES);
    l.t = now;
    l.phase = L_CAPTURE;
}

nsc_result_t nsc_listen_step(uint32_t now, uint8_t id[NSC_ID])
{
    switch (l.phase) {
    case L_RESET:
        if (now - l.t >= FM_RESET_MS) {
            fm_power(READER, true);
            l.t = now;
            l.phase = L_BOOT;
        }
        break;
    case L_BOOT: {
        fm_boot_t b = fm_boot_step(READER, now, l.t, NULL);
        if (b == FM_UP) {
            fm_config_212(READER);
            l.t = now;
            l.phase = L_FIELD;
        } else if (b == FM_ABSENT) {
            return over(NSC_NO_CHIP);
        }
        break;
    }
    case L_FIELD:
        if (now - l.t >= SETTLE_MS) {
            l.started = now;
            arm(now);
        }
        break;
    case L_CAPTURE: {
        if (plat_nsc_captured() < NSC_EDGES && now - l.t < TRY_MS)
            break;
        uint8_t frame[NSC_FRAME];
        l.edges = plat_nsc_captured();
        plat_nsc_stop();
        l.tries++;
        bool good = nsc_decode(l.at, l.edges, frame);
        uint8_t two[16];
        if (!good && nsc_bits(l.at, l.edges, two, sizeof two) == 8 * sizeof two && !memcmp(two, two + 8, 8) &&
            !l.repeats++)
            memcpy(l.word, two, 8);
        if (good) {
            l.good++;
            if (l.have && !memcmp(frame, l.last, NSC_FRAME)) {
                memcpy(id, frame + 2, NSC_ID);
                return over(NSC_CARD);
            }
            memcpy(l.last, frame, NSC_FRAME);
        }
        l.have = good;
        if (now - l.started >= l.window && /* a pass keeps to its time; a longer look also to its tries */
            (l.window < NSC_BLANK_MS || l.tries >= NSC_TRIES + l.have)) /* one more after a good one */
            return over(NSC_NOTHING);
        arm(now);
        break;
    }
    default:
        return NSC_NOTHING;
    }
    return NSC_BUSY;
}

/* ---- one card ---- */

#define ONE_LOOKS 5u /* a card may miss a look */

enum { O_UP, O_FIRST, O_SECOND, O_BACK_UP, O_BACK };

void one_begin(one_card_t *o, uint32_t reader)
{
    memset(o, 0, sizeof *o);
    o->reader = (uint8_t)reader;
}

/* this look told too little: another, or what all of them told */
static one_t look_again(one_card_t *o)
{
    o->step = O_UP;
    if (o->looks < ONE_LOOKS)
        return ONE_BUSY;
    if (o->confirmed)
        return ONE_CARD;
    if (o->collisions) {
        o->why = SEVERAL_AT_ONCE;
        return ONE_SEVERAL;
    }
    return o->seen ? ONE_CARD : ONE_NONE;
}

static one_t other_card(one_card_t *o)
{
    o->why = SEVERAL_OTHER;
    o->other = o->find.id;
    return ONE_SEVERAL;
}

one_t one_step(one_card_t *o, uint32_t now)
{
    if (o->step == O_UP || o->step == O_BACK_UP) {
        if (nt_field_step(&o->field, now, o->reader, NULL) > 0) {
            iso_find_begin(&o->find, o->reader, !o->req);
            o->t = now;
            o->step++;
        } else if (!o->field.stage) {
            return ONE_NO_CHIP;
        }
        return ONE_BUSY;
    }
    if (o->step != O_SECOND && now - o->t < o->settle)
        return ONE_BUSY;
    iso_found_t r = iso_find_step(&o->find);
    if (r == ISO_MORE)
        return ONE_BUSY;
    bool clean = r == ISO_CARD && !o->find.collided;
    bool same = clean && o->seen && iso_same_card(&o->find, &o->id);
    if (o->step == O_SECOND) { /* only a whole other UID counts here */
        if (clean && !same)
            return other_card(o);
        o->no_halt |= same;
        o->step = O_BACK_UP;
        return ONE_BUSY;
    }
    o->looks += o->step == O_BACK || !clean;
    if (!clean) {
        if (r == ISO_NONE) {
            o->none++;
        } else {
            o->collisions++;
            if (r == ISO_CARD && !o->seen)
                o->id = o->find.id;
        }
        return look_again(o);
    }
    if (o->seen && !same)
        return other_card(o);
    if (o->step == O_FIRST) {
        o->id = o->find.id;
        o->seen = true;
        iso_halt(o->reader);
        iso_find_begin(&o->find, o->reader, false);
        o->step = O_SECOND;
        return ONE_BUSY;
    }
    /* found again, so still selected: no reselect that depends on HALT */
    o->confirmed = true;
    if (o->id.sak & 0x20) {
        iso_rats(o->reader, &o->rats);
        if (o->rats.how != RATS_ATS)
            return look_again(o);
    }
    return ONE_CARD;
}

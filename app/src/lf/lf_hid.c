/* SPDX-License-Identifier: MIT */
/* Full waves, rising to rising, which the board's circuit does not shift. */
#include "lf_hid.h"

#include <string.h>

#include "plat.h"

#define BIT_US         400u
#define BITS_MOST      4u   /* equal ones in a row */
#define SIGNAL_WAVES   64u
#define FRAME_BITS     96u

static uint32_t parity(uint32_t v)
{
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    v ^= v >> 2;
    return (v ^ v >> 1) & 1u;
}

uint64_t hid_26(uint32_t facility, uint32_t number)
{
    uint32_t v = (facility & 0xFFu) << 16 | (number & 0xFFFFu); /* bits 24..1 */
    uint32_t even = parity(v >> 12), odd = parity(v & 0xFFFu) ^ 1u;

    return 1ull << 37 | 1ull << 26 | (uint64_t)even << 25 | (uint64_t)v << 1 | odd;
}

bool hid_is_26(uint64_t bits)
{
    return bits == hid_26(hid_facility(bits), hid_number(bits));
}

void hid_hex(char *out, uint64_t bits)
{
    for (uint32_t i = 0; i < HID_DIGITS; i++)
        out[i] = "0123456789ABCDEF"[bits >> (4 * (HID_DIGITS - 1 - i)) & 15];
    out[HID_DIGITS] = 0;
}

static void put(uint32_t out[HID_WORDS], uint32_t at, uint32_t bit)
{
    out[at / 32] |= bit << (31 - at % 32);
}

void hid_frame(uint64_t bits, uint32_t out[HID_WORDS])
{
    memset(out, 0, HID_WORDS * sizeof out[0]);
    for (uint32_t i = 0; i < 8; i++)
        put(out, i, HID_START >> (7 - i) & 1u);
    for (uint32_t i = 0; i < 44; i++) {
        uint32_t b = (uint32_t)(bits >> (43 - i)) & 1u;
        put(out, 8 + 2 * i, b);
        put(out, 9 + 2 * i, b ^ 1u);
    }
}

void hid_init(lf_hid_t *d)
{
    memset(d, 0, sizeof *d);
}

/* what has been collected does not go on */
static void restart(lf_hid_t *d)
{
    d->nbits = d->run_us = d->other_us = 0;
    d->waves = 0;
}

/* true if this bit completes a frame that was seen before */
static bool bit(lf_hid_t *d, uint32_t value, uint64_t *out)
{
    uint32_t *w = d->window;

    w[0] = w[0] << 1 | w[1] >> 31;
    w[1] = w[1] << 1 | w[2] >> 31;
    w[2] = w[2] << 1 | value;
    if (d->nbits < FRAME_BITS)
        d->nbits++;
    if (d->nbits < FRAME_BITS || w[0] >> 24 != HID_START)
        return false;
    uint64_t v = 0;
    for (uint32_t i = 8; i < FRAME_BITS; i += 2) {
        uint32_t pair = w[i / 32] >> (30 - i % 32) & 3u;
        if (pair != 1 && pair != 2) {
            d->bad++;
            return false;
        }
        v = v << 1 | pair >> 1;
    }
    d->frames++;
    for (uint32_t i = 0; i < d->used; i++) {
        if (d->seen[i] == v) {
            *out = v;
            return true;
        }
    }
    d->seen[d->next] = v;
    d->next ^= 1;
    if (d->used < 2)
        d->used++;
    return false;
}

/* the run has ended: as many bits as its time holds */
static bool run_over(lf_hid_t *d, uint64_t *out)
{
    uint32_t n = (d->run_us + BIT_US / 2) / BIT_US;
    bool got = false;

    if (n > BITS_MOST) {
        d->nbits = 0;
        return false;
    }
    while (n--)
        got |= bit(d, d->one, out);
    return got;
}

bool hid_edge(lf_hid_t *d, uint16_t edge, uint64_t *out)
{
    if (!edge) {
        restart(d);
        d->rising = false;
        d->since = 0;
        return false;
    }
    d->since += edge & ~LF_HIGH;
    if (!(edge & LF_HIGH))
        return false;
    uint32_t us = d->since;
    bool first = !d->rising, got = false;
    d->since = 0;
    d->rising = true;
    if (first)
        return false;
    if (us < HID_LEAST_US || us >= HID_MOST_US) {
        restart(d);
        return false;
    }
    if (d->waves < UINT16_MAX && ++d->waves >= SIGNAL_WAVES)
        d->signal = true;
    bool one = us >= HID_BORDER_US;
    if (!d->run_us) {
        d->one = one;
        d->run_us = us;
    } else if (one == d->one) {
        d->run_us += d->other_us + us;
        d->other_us = 0;
    } else if (d->other_us) { /* the second in a row: a new run */
        got = run_over(d, out);
        d->one = one;
        d->run_us = d->other_us + us;
        d->other_us = 0;
    } else {
        d->other_us = us;
    }
    if (d->run_us > (BITS_MOST + 1) * BIT_US) { /* one frequency only */
        d->run_us = BIT_US * (BITS_MOST + 1);
        d->nbits = 0;
    }
    return got;
}

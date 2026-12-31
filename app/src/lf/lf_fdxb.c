/* SPDX-License-Identifier: MIT */
#include "lf_fdxb.h"

#include <string.h>

#define SIGNAL_RUN     128u
#define FRAME_BITS     128u
#define HEADER_BITS    11u /* ten 0, a 1 */
#define GROUPS         13u /* 8 bits and a 1 each: number 8, CRC 2, application 3 */

uint16_t fdxb_crc(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0;

    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (uint32_t b = 0; b < 8; b++)
            crc = crc & 1 ? crc >> 1 ^ 0x8408u : crc >> 1;
    }
    return (uint16_t)crc;
}

static void put(uint32_t out[FDXB_WORDS], uint32_t at, uint32_t bit)
{
    out[at / 32] |= bit << (31 - at % 32);
}

static uint32_t get(const uint32_t *w, uint32_t at)
{
    return w[at / 32] >> (31 - at % 32) & 1u;
}

void fdxb_frame(uint64_t data, uint32_t app, uint32_t out[FDXB_WORDS])
{
    uint8_t b[GROUPS];

    for (uint32_t i = 0; i < 8; i++)
        b[i] = (uint8_t)(data >> (8 * i));
    uint16_t crc = fdxb_crc(b, 8);
    b[8] = (uint8_t)crc;
    b[9] = (uint8_t)(crc >> 8);
    for (uint32_t i = 0; i < 3; i++)
        b[10 + i] = (uint8_t)(app >> (8 * i));

    memset(out, 0, FDXB_WORDS * sizeof out[0]);
    put(out, HEADER_BITS - 1, 1);
    for (uint32_t g = 0, at = HEADER_BITS; g < GROUPS; g++) {
        for (uint32_t i = 0; i < 8; i++)
            put(out, at++, b[g] >> i & 1u);
        put(out, at++, 1);
    }
}

void fdxb_init(lf_fdxb_t *d)
{
    memset(d, 0, sizeof *d);
}

/* the frame in the window, if it is one */
static bool whole(lf_fdxb_t *d, uint64_t *data, uint32_t *app)
{
    uint8_t b[GROUPS];

    if (d->window[0] >> (32 - HEADER_BITS) != 1)
        return false;
    for (uint32_t g = 0, at = HEADER_BITS; g < GROUPS; g++, at += 9) {
        if (!get(d->window, at + 8))
            return false;
        b[g] = 0;
        for (uint32_t i = 0; i < 8; i++)
            b[g] |= (uint8_t)(get(d->window, at + i) << i);
    }
    if (fdxb_crc(b, 8) != (uint16_t)(b[8] | b[9] << 8)) {
        d->bad++;
        return false;
    }
    *data = 0;
    for (uint32_t i = 0; i < 8; i++)
        *data |= (uint64_t)b[i] << (8 * i);
    *app = (uint32_t)b[10] | (uint32_t)b[11] << 8 | (uint32_t)b[12] << 16;
    return true;
}

/* true if this bit completes a frame that was seen before */
static bool bit(lf_fdxb_t *d, uint32_t value, uint64_t *data, uint32_t *app)
{
    uint32_t *w = d->window;

    for (uint32_t i = 0; i < FDXB_WORDS - 1; i++)
        w[i] = w[i] << 1 | w[i + 1] >> 31;
    w[FDXB_WORDS - 1] = w[FDXB_WORDS - 1] << 1 | value;
    if (d->nbits < FRAME_BITS)
        d->nbits++;
    uint64_t v;
    uint32_t a;
    if (d->nbits < FRAME_BITS || !whole(d, &v, &a))
        return false;
    d->frames++;
    for (uint32_t i = 0; i < d->used; i++) {
        if (d->seen[i].data == v && d->seen[i].app == a) {
            *data = v;
            *app = a;
            return true;
        }
    }
    d->seen[d->next].data = v;
    d->seen[d->next].app = a;
    d->next ^= 1;
    if (d->used < 2)
        d->used++;
    return false;
}

bool fdxb_edge(lf_fdxb_t *d, uint32_t us, uint64_t *data, uint32_t *app)
{
    if (us < FDXB_LEAST_US || us > FDXB_MOST_US) {
        d->nbits = 0;
        d->run = 0;
        d->half = false;
        return false;
    }
    if (d->run < UINT16_MAX && ++d->run >= SIGNAL_RUN)
        d->signal = true;
    if (us >= FDXB_BORDER_US) {
        d->half = false; /* a single short one before: a lost edge */
        return bit(d, 1, data, app);
    }
    d->half = !d->half;
    return !d->half && bit(d, 0, data, app);
}

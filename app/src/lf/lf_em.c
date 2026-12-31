/* SPDX-License-Identifier: MIT */
#include "lf_em.h"

#include <string.h>

#include "plat.h"

const uint16_t lf_carriers[LF_CARRIERS] = {125, 175, 250, 300, 375, 500};

uint32_t lf_made_for(uint32_t low, uint32_t high)
{
    uint32_t i = 0;

    while (i + 1 < LF_CARRIERS && lf_carriers[i] != high)
        i++;
    if (i < 3)
        return 125;
    return low == 500 ? 500 : lf_carriers[i - 1]; /* one step below the highest */
}

uint32_t lf_made_from(uint32_t low, uint32_t high)
{
    uint32_t i = 0;

    while (i + 1 < LF_CARRIERS && lf_carriers[i] != high)
        i++;
    uint32_t from = lf_carriers[i < 2 ? 0 : i - 2]; /* up to two steps below the highest */
    return from < low ? low : from;
}

void lf_tally_edge(lf_tally_t *t, em4100_t *d, uint32_t us)
{
    uint8_t id[EM4100_ID];
    uint32_t periods;

    if (!em4100_edge(d, us, id, &periods))
        return;
    if (!t->frames) {
        memcpy(t->id, id, sizeof id);
        t->periods = (uint16_t)periods;
        t->frames = 2; /* the decoder waits for the second */
    } else if (!memcmp(t->id, id, sizeof id) && d->clock - t->at >= 32u * periods * 1000u / d->khz) {
        t->frames++; /* half a frame later: not the same one by the other guess */
    } else {
        return;
    }
    t->at = d->clock;
}

void lf_em_begin(lf_em_t *m, em4100_t *d, uint32_t khz)
{
    memset(m, 0, sizeof *m);
    m->khz = (uint16_t)khz;
    em4100_init(d, khz);
}

void lf_em_edge(lf_em_t *m, em4100_t *d, uint16_t e)
{
    uint32_t us = e & ~LF_HIGH, half = 32000u / m->khz; /* 64 periods a bit */

    lf_tally_edge(&m->tag, d, us);
    if (!e) {
        m->misfit++;
        m->rising = false;
        return;
    }
    /* what has just ended is the other level */
    if (2 * us >= half && 2 * us < 3 * half) {
        lf_half_t *h = &m->half[e & LF_HIGH ? 0 : 1];
        if (!h->n || us < h->least)
            h->least = us;
        if (us > h->most)
            h->most = us;
        h->n++;
        h->sum += us;
    }
    m->since += us;
    if (!(e & LF_HIGH))
        return;
    if (m->rising && (10 * m->since < 16 * half || 10 * m->since > 45 * half))
        m->misfit++;
    m->rising = true;
    m->since = 0;
}

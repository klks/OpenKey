/* SPDX-License-Identifier: MIT */
#include "lf_edges.h"

#include "plat.h"

void lf_drain_begin(lf_drain_t *d)
{
    d->n = d->i = d->blocks = 0;
}

bool lf_next_edge(lf_drain_t *d, uint16_t *e)
{
    while (d->i == d->n) {
        if (d->blocks >= LF_EDGE_BLOCKS || (d->blocks && d->n < LF_EDGE_BLOCK))
            return false;
        d->n = plat_lf_edges(d->e, LF_EDGE_BLOCK);
        d->i = 0;
        d->blocks++;
    }
    *e = d->e[d->i++];
    return true;
}

void lf_drain_all(void)
{
    uint16_t e[LF_EDGE_BLOCK];
    uint32_t n = LF_EDGE_BLOCK;

    for (uint32_t block = 0; block < LF_EDGE_BLOCKS && n == LF_EDGE_BLOCK; block++)
        n = plat_lf_edges(e, LF_EDGE_BLOCK);
}

bool lf_t55_answered(t55_rx_t *rx, uint32_t *word)
{
    lf_drain_t d;
    uint16_t e;

    lf_drain_begin(&d);
    while (lf_next_edge(&d, &e)) {
        if (t55_rx_edge(rx, e, word) && !rx->untimed)
            return true;
    }
    return false;
}

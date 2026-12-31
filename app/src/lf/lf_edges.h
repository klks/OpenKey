/* SPDX-License-Identifier: MIT */
/* The edges of plat_lf_edges(), taken from its ring in blocks, a step at most the whole ring. */
#ifndef OK_APP_LF_EDGES_H
#define OK_APP_LF_EDGES_H

#include <stdbool.h>
#include <stdint.h>

#include "t5577.h"

#define LF_EDGE_BLOCK  64u
#define LF_EDGE_BLOCKS 16u /* the whole ring */

typedef struct {
    uint32_t n, i, blocks;
    uint16_t e[LF_EDGE_BLOCK];
} lf_drain_t;

void lf_drain_begin(lf_drain_t *d);
/* the next edge; false once a block came short or LF_EDGE_BLOCKS were taken */
bool lf_next_edge(lf_drain_t *d, uint16_t *e);
void lf_drain_all(void); /* the edges thrown away */
/* a T5577's word complete, the rest left in the ring */
bool lf_t55_answered(t55_rx_t *rx, uint32_t *word);

#endif

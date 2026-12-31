/* SPDX-License-Identifier: MIT */
/* Distances between edges of one direction, which the board's circuit does not shift. */
#include "lf_rhythm.h"

#include <string.h>

#define RUN_LEAST     64u
#define BLANK_PERCENT 95u

/* half a bit at 64, 32, 16, 40 and 50 periods per bit, and how far off a distance may be, us */
static const struct {
    uint16_t half, off;
} rate[LF_RHYTHM_RATES] = {{256, 12}, {128, 12}, {64, 8}, {160, 12}, {200, 12}};

void lf_rhythm_init(lf_rhythm_t *r)
{
    memset(r, 0, sizeof *r);
}

void lf_rhythm_edge(lf_rhythm_t *r, uint32_t us)
{
    if (!us) {
        memset(r->run, 0, sizeof r->run);
        r->edges = 0;
        return;
    }
    uint32_t same = r->last + us, phase = r->edges & 1;
    r->last = us;
    if (r->edges++ == 0)
        return;

    for (uint32_t i = 0; i < LF_RHYTHM_RATES; i++) {
        uint32_t halves = (same + rate[i].half / 2) / rate[i].half;
        uint32_t at = halves * rate[i].half;
        if (halves < 2 || halves > 4 || same + rate[i].off < at || same > at + rate[i].off) {
            r->run[i][phase].n = r->run[i][phase].twos = 0;
            continue;
        }
        if (r->run[i][phase].n == UINT16_MAX)
            continue;
        uint32_t n = ++r->run[i][phase].n;
        uint32_t twos = r->run[i][phase].twos += halves == 2;
        /* of equally long runs the one with more 2s: 256 us is 2 halves at 32 and 4 at 16 */
        if (n > r->best || (n == r->best && twos > r->best_twos)) {
            r->best = (uint16_t)n;
            r->best_twos = (uint16_t)twos;
        }
    }
}

rhythm_t lf_rhythm_found(const lf_rhythm_t *r)
{
    if (r->best < RUN_LEAST)
        return RHYTHM_NONE;
    return r->best_twos * 100u >= r->best * BLANK_PERCENT ? RHYTHM_BLANK : RHYTHM_OTHER;
}

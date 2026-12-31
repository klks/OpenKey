/* SPDX-License-Identifier: MIT */
/* FDX-B: the frame, its CRC and the decoder: distances in, number and application bits out.
 * docs/spec/lf_formats.md section 4. */
#ifndef OK_APP_LF_FDXB_H
#define OK_APP_LF_FDXB_H

#include <stdbool.h>
#include <stdint.h>

#define LF_FDXB_KHZ       134u /* stands for 134.2 */
#define FDXB_WORDS        4u   /* the 128 bits of a frame, the first in bit 31 */
#define FDXB_HALF_PERIODS 16u
#define FDXB_COUNTRY_MOST 999u
#define FDXB_NUMBER_MOST  274877906943ull /* 38 bits */
#define FDXB_APP_MOST     0xFFFFFFu
#define FDXB_LEAST_US     60u /* a distance */
#define FDXB_BORDER_US    180u /* from here on it is a long one */
#define FDXB_MOST_US      330u

/* KERMIT */
uint16_t fdxb_crc(const uint8_t *p, uint32_t n);
/* data: the 64 bits of the number, bit 0 sent first; app: the 24 application bits */
void fdxb_frame(uint64_t data, uint32_t app, uint32_t out[FDXB_WORDS]);

typedef struct {
    uint32_t window[FDXB_WORDS], nbits;
    struct {
        uint64_t data;
        uint32_t app;
    } seen[2];
    uint32_t frames, bad; /* with a right CRC, and a wrong one */
    uint16_t run;         /* distances in range, in a row */
    uint8_t next, used;   /* of seen */
    bool half, signal;    /* signal: there were 128 in a row, decoded or not */
} lf_fdxb_t;

void fdxb_init(lf_fdxb_t *d);
/* One edge of either direction, us after the one before; 0: edges were lost. 134.2 kHz.
 * True once the same frame came twice. */
bool fdxb_edge(lf_fdxb_t *d, uint32_t us, uint64_t *data, uint32_t *app);

#endif

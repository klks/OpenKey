/* SPDX-License-Identifier: MIT */
/* HID Prox: the frame, the 26-bit form, and the decoder: edges in, the 44 bits out.
 * docs/spec/lf_formats.md section 3. */
#ifndef OK_APP_LF_HID_H
#define OK_APP_LF_HID_H

#include <stdbool.h>
#include <stdint.h>

#define HID_DIGITS       11u /* hex, of the 44 bits */
#define HID_WORDS        3u  /* the 96 bits of a frame, the first in bit 31 */
#define HID_START        0x1Du
#define HID_BIT_PERIODS  50u
#define HID_ZERO_PERIODS 8u  /* one wave */
#define HID_ONE_PERIODS  10u
#define HID_MOST         0xFFFFFFFFFFFull
#define HID_LEAST_US     40u /* a wave, rising to rising */
#define HID_BORDER_US    72u /* from here on it is one of a 1 */
#define HID_MOST_US      100u

void hid_frame(uint64_t bits, uint32_t out[HID_WORDS]);
/* H10301 with both markers and parities */
uint64_t hid_26(uint32_t facility, uint32_t number);
bool hid_is_26(uint64_t bits);
static inline uint32_t hid_facility(uint64_t bits)
{
    return (uint32_t)(bits >> 17) & 0xFFu;
}
static inline uint32_t hid_number(uint64_t bits)
{
    return (uint32_t)(bits >> 1) & 0xFFFFu;
}
/* 11 hex digits; out: 12 */
void hid_hex(char *out, uint64_t bits);

typedef struct {
    uint32_t window[HID_WORDS], nbits;
    uint32_t since;            /* the last rising edge, us */
    uint32_t run_us, other_us; /* the waves of one kind, and a single one of the other */
    uint64_t seen[2];
    uint32_t frames, bad;      /* starts with all pairs right, and not */
    uint16_t waves;            /* in range, in a row */
    uint8_t next, used;        /* of seen */
    bool rising, one, signal;  /* signal: there were 64 waves in a row, decoded or not */
} lf_hid_t;

void hid_init(lf_hid_t *d);
/* One edge as plat_lf_edges() gives it, 125 kHz. True once the same frame came twice. */
bool hid_edge(lf_hid_t *d, uint16_t edge, uint64_t *bits);

#endif

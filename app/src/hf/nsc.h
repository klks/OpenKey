/* SPDX-License-Identifier: MIT */
/* NSC: a card that only repeats 64 bits at 212 kbit/s, and the NSCK blank's scramble.
 * docs/spec/nsck.md. It listens on reader 1 (back), the only one whose signal reaches PA8. */
#ifndef OK_APP_NSC_H
#define OK_APP_NSC_H

#include <stdbool.h>
#include <stdint.h>

#include "iso14443a.h"
#include "ntag.h"

#define NSC_ID     5u
#define NSC_FRAME  8u
#define NSC_EDGES  400u /* about three frames */
#define NSC_LISTEN_MS 30u /* of a pass */
#define NSC_BLANK_MS 100u /* where an NSCK answers: has it been written? */
#define NSC_TRIES 4u /* from NSC_BLANK_MS on, no sooner: a slow loop makes one a round */

/* ATQA, SAK and UID length of an NSCK; its ATS tells for sure */
static inline bool nsc_blank_like(const iso_id_t *id)
{
    return id->uid_len == 7 && id->atqa[0] == 0x44 && !id->atqa[1] && id->sak == 0x20;
}

uint8_t nsc_crc(const uint8_t *p, uint32_t n);
void nsc_frame(const uint8_t id[NSC_ID], uint8_t frame[NSC_FRAME]);
/* the bytes of the two write commands, for the blank of this UID */
void nsc_scramble(const uint8_t frame[NSC_FRAME], const uint8_t uid[7], uint8_t out[NSC_FRAME]);

/* imitating NSC (nsck.md 6.1): the distances between the changes of PC9, 42 MHz ticks, to repeat */
#define NSC_Q         99u /* a half bit */
#define NSC_WAVE_MOST 128u
uint32_t nsc_wave(const uint8_t frame[NSC_FRAME], uint8_t d[NSC_WAVE_MOST]); /* how many */

/* edge times at 84 MHz; true: a frame with the fixed bytes and a right CRC is in them */
bool nsc_decode(const uint16_t *at, uint32_t n, uint8_t frame[NSC_FRAME]);
/* the bits of the first run without a fault, first in the top of byte 0; returns how many */
uint32_t nsc_bits(const uint16_t *at, uint32_t n, uint8_t *out, uint32_t most);

typedef enum { NSC_BUSY, NSC_CARD, NSC_NOTHING, NSC_NO_CHIP } nsc_result_t;

/* one listening, stepped from the main loop; two equal frames in a row count. Reader 1 is in
 * reset again when it returns anything but NSC_BUSY. */
void nsc_listen_begin(uint32_t now, uint32_t window_ms);
nsc_result_t nsc_listen_step(uint32_t now, uint8_t id[NSC_ID]);
void nsc_listen_abort(void);

/* ---- is there one card on a reader? For the write look and `nsc raw`. ---- */

typedef enum { ONE_BUSY, ONE_NO_CHIP, ONE_NONE, ONE_CARD, ONE_SEVERAL } one_t;
/* why ONE_SEVERAL */
typedef enum { SEVERAL_AT_ONCE /* a collision at every look */, SEVERAL_OTHER /* two UIDs */ } several_t;

typedef struct {
    uint8_t reader, step, why;
    uint8_t looks, none, collisions; /* looks taken; those with no card, with a collision */
    bool no_halt;                    /* the card came again after HALT */
    bool seen, confirmed;            /* found without a collision; and again after a field cycle */
    bool req;                        /* REQA, not WUPA; set after one_begin, as is settle */
    uint8_t settle;                  /* ms more of field before the first command */
    uint32_t t;
    nt_field_t field;
    iso_find_t find;
    iso_id_t id, other; /* id.uid_len 0: it could not be told */
    iso_rats_t rats;    /* SAK bit 20: of the card, left selected */
} one_card_t;

/* a look: find, HALT and find for a second card, field cycle, find, RATS. Up to five of them. */
void one_begin(one_card_t *o, uint32_t reader);
one_t one_step(one_card_t *o, uint32_t now);

/* of the last listening: tries, those with a frame, and the edges of the last try */
typedef struct {
    uint32_t tries, good, edges;
    const uint16_t *at;
    uint32_t repeats; /* tries with no frame but 64 bits twice over */
    const uint8_t *word; /* the first such 8 bytes */
} nsc_stats_t;
nsc_stats_t nsc_stats(void);

#endif

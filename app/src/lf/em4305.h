/* SPDX-License-Identifier: MIT */
/* EM4305 and EM4205: frames, the answer, and asking it word by word. docs/spec/em4305.md.
 * There is no frame here for protect or disable, and none that writes word 2. */
#ifndef OK_APP_EM4305_H
#define OK_APP_EM4305_H

#include <stdbool.h>
#include <stdint.h>

#include "lf_frame.h"

/* us, 8 a period at 125 kHz */
#define EM4305_LEAD_US 440u /* start gap, 55 periods */
#define EM4305_GAP_US  112u
#define EM4305_ZERO_US 144u /* carrier before a gap */
#define EM4305_ONE_US  256u /* carrier, no gap */

#define EM4305_WORDS        16u
#define EM4305_CONFIG_EM4100 0x0001805Fu /* 64, Manchester, words 5 and 6, no login */
#define EM4305_CONFIG_FACTORY 0x0002008Fu /* a new one: 32, biphase, words 5 to 8 */
#define EM4305_LOGIN_BITS    0x00140000u /* reading, writing need a login */
#define EM4305_LOGINS        3u          /* none, 00000000, 84AC15E2: the one copiers leave set */
extern const uint32_t em4305_passwords[EM4305_LOGINS - 1u];

typedef enum { EM4305_LOGIN, EM4305_READ, EM4305_WRITE } em4305_op_t;

typedef struct {
    uint8_t op, word;
    uint32_t data; /* LOGIN: one of em4305_passwords; WRITE: what the lock was opened with */
    uint16_t lead; /* us */
} em4305_cmd_t;

/* the only place that makes a frame. False for what may not be sent. */
bool em4305_frame(const em4305_cmd_t *c, lf_frame_t *f);
static inline lf_timing_t em4305_timing(uint32_t lead)
{
    lf_timing_t t = {(uint16_t)lead, EM4305_GAP_US, EM4305_ZERO_US, EM4305_ONE_US};

    return t;
}

/* writing: closed unless opened; words 4, 5 and 6. Word 4 only as EM4305_CONFIG_EM4100, or as
 * EM4305_CONFIG_FACTORY with 5 and 6 zero */
bool em4305_lock_open(uint32_t config, uint32_t word5, uint32_t word6);
void em4305_lock_close(void);

/* words 5 and 6 of an EM4100 frame, the first bit of each in bit 0 */
void em4305_em4100(uint64_t frame, uint32_t *word5, uint32_t *word6);
/* 9 EM4305, 8 EM4205, 4 EM4469, 12 EM4369, else 0 */
uint32_t em4305_type(uint32_t word0);

/* ---- the answer: Manchester or biphase, at 64 or 32 periods per bit ---- */

#define EM4305_RATES   2u
#define EM4305_CODINGS 2u /* Manchester; biphase, where a 0 has a change in the middle */
#define EM4305_MODES   (EM4305_CODINGS * EM4305_RATES)

/* what one coding and rate made of an answer */
typedef struct {
    uint16_t run;         /* most bits in a row */
    uint16_t preamble_us; /* after the frame: the end of the first 00001010, 0: none */
} em4305_seen_t;

typedef struct {
    struct {
        struct {
            uint64_t reg;
            uint8_t n;
            bool first, last; /* halves: of the bit under way, the one before */
        } bit[EM4305_CODINGS][2]; /* by which half a bit starts with */
        int32_t lean;             /* high less low of the last 2 halves: PB5 is late to fall */
        uint32_t pos;
    } rate[EM4305_RATES];
    uint32_t t, high; /* since the frame; of the high under way */
    bool fell, rose;
    em4305_seen_t seen[EM4305_MODES]; /* coding * 2 + rate */
    uint8_t periods;
    bool biphase; /* of the word found */
} em4305_rx_t;

void em4305_rx_begin(em4305_rx_t *r);
/* one edge as plat_lf_edges() gives it; true when a word with all its parities has come */
bool em4305_rx_edge(em4305_rx_t *r, uint16_t edge, uint32_t *word);
/* a preamble where an answer begins, not somewhere in what a tag sends; a bit per mode */
uint32_t em4305_rx_early(const em4305_rx_t *r);

/* ---- asking: with the carrier on and settled ---- */

#define EM4305_RAW 400u /* edges: a whole answer and more */

typedef struct {
    em4305_rx_t rx;
    uint32_t word[EM4305_WORDS], t;
    uint16_t want, got, lead;
    uint16_t *raw; /* NULL, or EM4305_RAW for the edges of the first question */
    uint16_t raw_n;
    em4305_seen_t seen[EM4305_MODES]; /* of the first question */
    uint8_t heard[EM4305_MODES];      /* questions of word 0 that began with a preamble */
    uint8_t step, at, tries, login, first, attempt, periods;
    bool open, found, biphase; /* open: word 0 first, with each login until it answers */
    bool control;              /* asking for word 2, which is refused */
} em4305_job_t;

/* want: a bit per word. open: found and login are set; else the words are read as they are */
void em4305_begin(em4305_job_t *j, uint32_t want, bool open, uint32_t login, uint32_t lead);
bool em4305_step(em4305_job_t *j, uint32_t now); /* true: over */
/* no word was read, but it answered as an EM4305 does: twice with a preamble, and not for word 2 */
bool em4305_hint(const em4305_job_t *j);

#endif

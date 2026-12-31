/* SPDX-License-Identifier: MIT */
/* T5577: the read command, its answer and what the words say. docs/spec/lf_125k.md section 5.
 * There is no frame for a read with password: a chip without password mode may take it as a write. */
#ifndef OK_APP_T5577_H
#define OK_APP_T5577_H

#include <stdbool.h>
#include <stdint.h>

#include "lf_frame.h"

/* ---- the command ---- */

/* The set of times that works on this board, us, 8 us a period at 125 kHz. Take them as a set. */
#define T55_START_GAP_US 280u
#define T55_GAP_US       144u
#define T55_ZERO_US      160u /* carrier */
#define T55_ONE_US       400u

#define T55_BITS_MAX LF_BITS_MAX

typedef lf_frame_t t55_frame_t;

static inline uint32_t t55_segments(const t55_frame_t *f)
{
    return lf_segments(f);
}

static inline uint32_t t55_segment_us(const t55_frame_t *f, uint32_t i)
{
    static const lf_timing_t t = {T55_START_GAP_US, T55_GAP_US, T55_ZERO_US, T55_ONE_US};

    return lf_segment_us(f, &t, i);
}

/* The only places that make a frame.
 * Read: `10 0` block 0..7, or `11 0` block 1..2 of page 1. False for anything else. */
bool t55_read_frame(uint32_t page, uint32_t block, t55_frame_t *f);

/* ---- writing: behind a lock, closed unless a WRITE has opened it ---- */

#define T55_PASSWORDS 3u
/* the fields of block 0 (lf_formats.md section 2); every other bit is 0 */
#define T55_NAMED    0x001DFCF9u
#define T55_PWD_MODE 0x00000010u
#define T55_EMPTY_CONFIG 0x000880E8u /* block 0 of the blank read, lf_125k.md section 5 */
#define T55_TEMP_CONFIG  0x00088040u /* readable stand-in while block 7 is checked */
extern const uint32_t t55_passwords[T55_PASSWORDS];

void t55_lock_close(void);
#define T55_DATA_MOST   7u
#define T55_HID_CONFIG  0x00107060u /* docs/spec/lf_formats.md */
#define T55_FDXB_CONFIG 0x00098080u

/* what may be written to blocks 0 and 1..n. block0 and n have to be a line of the table of
 * docs/WRITE.md, or content that t55_content() takes, else it stays closed. */
bool t55_lock_open(uint32_t block0, const uint32_t *data, uint32_t n);
/* how many blocks a copied block 0 sends; 0: it is not one that may be written */
uint32_t t55_content(uint32_t block0);
/* periods per bit of a block 0 that says Manchester at 16, 32, 40, 50 or 64, else 0 */
uint32_t t55_periods(uint32_t block0);
/* block 0 of an EM4100 with this many periods per bit, 0: none */
uint32_t t55_em4100_config(uint32_t periods);

/* after t55_lock_open(): the user's own password may open a tag as the known ones do */
void t55_lock_own(uint32_t password);
/* after t55_lock_open(): block 7 = password, block 0 with the password bit and T55_TEMP_CONFIG may
 * be written too. False: blocks 0..n take block 7, or the password is neither known nor own. */
bool t55_lock_seal(uint32_t password);

/* `10`, lock bit 0, data, block; with a password `10`, password, 0, data, block. Only what the
 * lock was opened and sealed with, page 0; a password only for block 0 and only a known or own one. */
bool t55_write_frame(uint32_t block, uint32_t data, const uint32_t *password, t55_frame_t *f);

/* ---- the answer ---- */

/* With the sequence terminator a mark stands before each word of an answer and shows its start.
 * Without it words start a fixed time after the command, the same for every block: that is
 * assumed here and in t55_rx_block() only. */
typedef struct {
    uint16_t half; /* half a bit, us */
    bool inverted, terminator;
    uint32_t at;   /* a word starts this long after the command, less than one word */
} t55_ref_t;

typedef struct {
    uint32_t pos; /* half bits, of the last rising edge */
    struct {
        uint32_t reg;
        uint8_t n, same;
        bool first, have_first;
    } bit[2]; /* by which half a bit starts with */
    /* behind a mark */
    uint32_t word, last;
    uint8_t levels; /* the last 8 half bits */
    uint8_t at;     /* half bits since the mark ended */
    uint8_t chain;  /* words behind marks 36 bits apart, all the same */
    bool inverted, first, broken;
} t55_rate_t;

#define T55_RATES 5u /* 64, 32, 16, 40, 50 periods per bit */

typedef struct {
    t55_rate_t rate[T55_RATES];
    uint32_t t, rise, fall; /* shared: all rates see the same edges */
    bool have_rise, have_fall;
    bool untimed; /* edges were lost: no time since the command */
    bool block;   /* words are placed by ref */
    t55_ref_t ref;
    /* any 32 bits that came three times in a row, after t55_rx_id(); one seen with marks stays */
    uint32_t said;
    uint16_t said_half;
    bool has_said, said_terminator, said_inverted;
} t55_rx_t;

/* looks for the production word, at any rate and either polarity */
void t55_rx_id(t55_rx_t *r);
/* the word of another block, placed as the production word was */
void t55_rx_block(t55_rx_t *r, const t55_ref_t *ref);
/* One edge as plat_lf_edges() gives it. True when a word came three times in a row; after
 * t55_rx_id() r->ref is then filled. */
bool t55_rx_edge(t55_rx_t *r, uint16_t edge, uint32_t *word);

/* ---- the words ---- */

/* a word behind a mark has come: the answer is on its way */
bool t55_rx_coming(const t55_rx_t *r);
/* the same bits from another start, or upside down */
bool t55_same(uint32_t a, uint32_t b);
/* E0 and a maker that is known */
bool t55_production(uint32_t block1);

typedef struct {
    uint8_t maker, type, revision, year, quarter, wafer;
    uint16_t lot, die;
} t55_made_t;

/* lot, wafer and die need block 2; without it they are 0 */
void t55_made(uint32_t block1, uint32_t block2, t55_made_t *out);
const char *t55_maker(uint8_t maker);

/* block 0 says Manchester at this many periods per bit, with the terminator or without */
bool t55_fits(uint32_t block0, uint32_t periods, bool terminator);
bool t55_factory(uint32_t block0);
/* block 0 of a card read: 1 factory, 0 changed, -1 not read or not fitting what was received */
int t55_settings(uint32_t block0, bool known, uint32_t periods, bool terminator);

#endif

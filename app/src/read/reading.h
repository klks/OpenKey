/* SPDX-License-Identifier: MIT */
/* Finding and reading a card, stepped from the main loop; also the two hardware checks.
 * Whenever nothing runs, both fields and the carrier are off and both readers in reset. */
#ifndef OK_APP_READING_H
#define OK_APP_READING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "card.h"
#include "em4305.h"
#include "felica.h"
#include "fm17580.h"
#include "hitags.h"
#include "lf_em.h"

#define READ_PASS_MS    2700u /* of a pass that reads no card */
#define READ_REMOVED_MS 5000u
#define READ_FOUND_MAX  8u
#define T55_WINDOW_MS   80u   /* for one answer */
#define T55_LATE_MS     25u   /* more if it has begun: three words and marks at 64 periods take 75 */
#define T55_READ_MS     1600u /* of the blocks of a T5577 */
#define LF_BINS         256u
#define LF_BIN_US       8u

typedef enum { READ_NONE, READ_SEARCHING, READ_READING, READ_DONE, READ_REMOVED } read_state_t;
typedef enum { WHERE_ALL, WHERE_BACK, WHERE_FRONT, WHERE_LF, WHERE_COUNT } read_where_t;
/* how the last pass ended */
typedef enum { END_NONE, END_CARD, END_FOUND, END_NOTHING, END_NOT_FOUND, END_CANCELLED,
               END_BLANK, END_UNKNOWN /* a READ met a 125 kHz tag without a number */ } read_end_t;
typedef enum { RESULT_GOOD, RESULT_BAD, RESULT_CANCELLED } read_result_t;
/* BLANK and UNKNOWN: 125 kHz tags without an EM4100 number */
typedef enum { FOUND_CARD, FOUND_SEVERAL, FOUND_EM4100, FOUND_BLANK, FOUND_UNKNOWN,
               FOUND_T5577, /* its production word in id.uid */
               FOUND_HID,   /* the 44 bits in id.uid, the highest first */
               FOUND_FDXB,  /* the 64 bits in id.uid, lowest byte first; the application bits in em_id */
               FOUND_SID, FOUND_GID, /* the first bytes in id.uid */
               FOUND_NSC,            /* the ID in em_id */
               FOUND_14443B,         /* the PUPI in id.uid; the rest: reading_found_b() */
               FOUND_FELICA          /* the IDm in id.uid; the rest: reading_found_fel() */
} found_kind_t;

typedef struct {
    uint8_t kind, side;
    iso_id_t id;
    uint8_t em_id[EM4100_ID];
    uint16_t khz, periods;
    uint8_t nt;     /* Ultralight and NTAG: line in nt_types + 1, 0: not told */
} read_found_t;

/* what "lf hid" and "lf fdxb" measure; of the waves or distances 0 is the short kind */
typedef struct {
    bool low, found, fdxb; /* low: PB3; found: data came twice */
    uint64_t data;         /* the 44 bits, or the 64 of FDX-B */
    uint32_t app;
    uint32_t frames, bad;  /* good ones; bad pairs, or CRC errors */
    uint32_t n[2], sum[2]; /* us */
} read_tag_t;

typedef struct {
    uint8_t version[3];
    bool fifo;
    uint8_t card_mode; /* cm_known_t, reader 1 only */
} read_chip_t;

typedef struct {
    uint16_t bin[LF_BINS]; /* rising edge to rising edge */
    uint32_t longer, edges, lost;
} read_lf_t;

void reading_init(void);  /* forgets the card */
/* one pass each. A read that meets several cards on one reader goes on as a detect. */
void reading_detect(uint32_t now, read_where_t where);
void reading_read(uint32_t now, read_where_t where);
bool reading_read_found(uint32_t now, uint32_t i); /* false: nothing to single out */
void reading_cancel(void);             /* a pass */
void reading_stop(void);               /* also a running check */
void reading_step(uint32_t now);

/* every word of an EM4305 but 2, with logins where needed; reads only. lead: start gap, us */
bool reading_em4305(uint32_t now, uint32_t lead, bool raw);
const em4305_job_t *reading_em4305_job(void); /* NULL: none or stopped */
/* a write takes the 125 kHz buffers: what a read left in them is gone */
void reading_lend_lf(void);

bool reading_active(void);             /* looking or reading */
read_state_t reading_state(void);      /* of the card in memory */
read_end_t reading_end(void);
bool reading_detecting(void);          /* the last pass is a detect */
uint32_t reading_found_count(void);
const read_found_t *reading_found(uint32_t i);
const iso_b_t *reading_found_b(const read_found_t *f); /* of a FOUND_14443B */
const fel_poll_t *reading_found_fel(void);             /* of the FOUND_FELICA, the back's only */
/* what an entry is, and its UID or ID as hex ("" for several cards) */
void reading_describe(const read_found_t *f, char *type, size_t size, char id[2 * ISO_UID_MAX + 1]);
bool reading_partial(void);            /* cancelled before the end */
bool reading_lost(void);               /* waiting for the card to come back */
uint32_t reading_percent(void);
/* stops; forgets how the last pass ended: for a card from elsewhere */
void reading_forget(void);

/* only while nothing is being read; false if it is */
bool reading_check_readers(uint32_t now);
/* one T5577 read command, for measuring; false while something else runs */
bool reading_lf_block(uint32_t now, uint32_t page, uint32_t block, bool raw);
bool reading_measure_lf(uint32_t now);
/* one second at one carrier, for measuring; false while something else runs */
bool reading_measure_em(uint32_t now, uint32_t khz);
/* NULL if it was stopped before the end */
const lf_em_t *reading_em(void);
/* the same for HID at 125 kHz, pb3_low: with PB3 low, and for FDX-B at 134.2 kHz */
bool reading_measure_hid(uint32_t now, bool pb3_low);
bool reading_measure_fdxb(uint32_t now);
/* NULL if it was stopped before the end */
const read_tag_t *reading_tag(void);
bool reading_checking(void);
typedef struct {
    bool answered;
    bool heard;      /* not answered: word is what repeated */
    bool terminator;
    uint32_t word, periods, inverted;
    uint32_t bit_us, edge_us; /* after the command: a word starts, the first edge */
} read_block_t;

/* NULL if it was stopped before the end */
const read_block_t *reading_block(void);
/* the edges after the command of a raw block read; NULL if it was not one */
const hts_heard_t *reading_block_raw(void);
/* one session with a K8678, for measuring (hitags.h). False while something else runs */
bool reading_hts(uint32_t now, const hts_opt_t *opt);
/* NULL if it was stopped before the end */
const hts_run_t *reading_hts_run(void);
/* keyfind.c as a check: keys_job_step() is called until it says it is over */
bool reading_keys(uint32_t now);
bool reading_keys_on(void);
/* the look of `nsc raw`: what answers on the back as ISO 14443-A, then the NSC signal */
/* off_ms: without field before the listening; listen: nothing is said to the card at all */
bool reading_measure_nsc(uint32_t now, uint32_t off_ms, bool listen);
typedef struct {
    bool chip, iso, several, listen;
    iso_id_t id;
    bool no_halt; /* the card came again after HALT */
    uint8_t why;  /* several_t */
    iso_id_t other; /* of SEVERAL_OTHER */
    uint8_t looks, none, collisions; /* of one_card_t */
    bool asked; /* RATS */
    iso_rats_t rats;
    bool heard; /* two equal frames */
    uint8_t nsc_id[5];
} read_nsc_t;
/* NULL if it was stopped before the end */
const read_nsc_t *reading_nsc(void);
const read_chip_t *reading_chips(void);

/* `felica`: Polling on the back at a speed, then a read of up to 3 blocks; tune: these values first */
typedef struct {
    fel_speed_t speed;
    uint16_t system, service;
    uint16_t block[FEL_READ_MAX];
    uint8_t blocks;
    bool tune;
    fel_tune_t tuning;
    bool listen;           /* instead: as a card, to a reader's frames; no answer */
    fel_receive_t receive; /* with these values */
} read_fel_ask_t;
#define READ_LISTEN_MS 3000u
typedef struct {
    bool chip;       /* an FM17550 answered */
    uint8_t version;
    fel_tune_t tuning;
    fel_end_t end, read_end;
    fel_poll_t poll;
    fel_rx_t rx;     /* of Polling */
    bool read;
    uint8_t status[2], data[16 * FEL_READ_MAX];
} read_fel_t;
/* false while something else runs */
bool reading_felica(uint32_t now, const read_fel_ask_t *a);
/* NULL if it was stopped before the end */
const read_fel_t *reading_felica_result(void);
const read_fel_ask_t *reading_felica_asked(void);
const read_lf_t *reading_lf(void);

#endif

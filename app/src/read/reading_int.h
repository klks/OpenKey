/* SPDX-License-Identifier: MIT */
/* What reading.c and reading_search/lf/check.c share. */
#ifndef OK_APP_READING_INT_H
#define OK_APP_READING_INT_H

#include "lf_buffers.h"
#include "lf_edges.h"
#include "lf_fdxb.h"
#include "lf_hid.h"
#include "lf_id.h"
#include "lf_rhythm.h"
#include "memcard.h"
#include "mfc.h"
#include "ntag.h"
#include "reading.h"
#include "t5577.h"

#define LF_GAP_MS     6u    /* carrier off, at least 5 ms */
#define LF_SETTLE_MS  100u  /* the first edges are thrown away */
#define ROUND_EM      (FM_READERS + 1u) /* the first is that of FDX-B */
#define ROUNDS        (ROUND_EM + LF_CARRIERS)

typedef enum {
    S_IDLE,
    S_NEXT, S_RF_LOW, S_RF_BOOT, S_RF_FIELD, S_FIND, S_PICK, S_LF_OFF, S_LF_SETTLE, S_LF_LISTEN, /* looking */
    S_ASK, S_ANSWER,                                              /* a T5577 */
    S_NSC,                          /* listening on reader 1 */
    S_B_LOW, S_B_BOOT, S_B_REQUEST, S_B_ATTRIB, S_B_NUMBER, /* ISO 14443-B */
    S_F_LOW, S_F_BOOT, S_F_FIELD,   /* FeliCa, on the back */
    S_TYPE,                         /* which Ultralight or NTAG, for a list */
    S_CARD,
    T_LOW, T_BOOT,                  /* checking the readers */
    M_OFF, M_SETTLE, M_COUNT,       /* measuring 125 kHz */
    B_OFF, B_SETTLE, B_ASK, B_ANSWER, /* one block of a T5577 */
    H_OFF, H_WAIT,                    /* a K8678 */
    Q_OFF, Q_SETTLE, Q_ASK,           /* an EM4305 */
    K_RUN,                            /* finding keys, keyfind.c */
    E_OFF, E_SETTLE, E_COUNT,         /* measuring one carrier */
    NSC_OFF, NSC_HEAR, NSC_LOOK,                    /* `nsc raw` */
    F_RUN                                           /* `felica` */
} step_t;

typedef enum { HEARD_NONE, HEARD_EM, HEARD_HID, HEARD_FDXB } heard_t;

typedef struct {
    step_t step;
    uint32_t started, t, round, reader, lf_off_at;
    bool lf_on, removed, partial, lost, ok;
    bool missing[FM_READERS];
    uint8_t measure;
    uint8_t cycle;       /* the field off and on in a card's read: 1 low, 2 boot, 3 field */
    uint32_t lost_at, retry_at, since_rising;
    bool rising_seen;
    /* the pass */
    uint8_t where, end;
    bool detect, chosen, ranging; /* chosen: one entry of the list is being read */
    bool nsc_done;       /* NSC has been listened for */
    bool b_done;         /* ISO 14443-B has been asked for */
    bool f_done;         /* FeliCa too */
    bool nsc_first;      /* listening because the back card looks like an NSCK */
    bool nsc_again;      /* several on the back: that has been listened for twice */
    bool resume;         /* and the field comes back for that card */
    bool numbered;       /* this carrier brought an EM4100 number */
    bool spoke;          /* and, before any question, a production word */
    uint32_t first;      /* entries before the present reader */
    uint32_t typing;     /* entry that is being told apart */
    bool typed;          /* its job has begun */
} rd_t;

extern rd_t rd;

extern iso_b_t rd_b[FM_READERS]; /* what answered on each reader */

extern mfc_t rd_mfc;

extern ntag_t rd_ntag;

/* what listen() heard last */
typedef struct {
    uint8_t id[EM4100_ID];
    uint32_t periods, app;
    uint64_t data;
} rd_got_t;

extern rd_got_t rd_got;

extern lf_rhythm_t rd_rhythm; /* fed beside it, at 125 kHz */

extern lfid_found_t rd_sg;    /* SID or GID heard at this listening, n 0: none */

extern t55_rx_t rd_t55;

typedef struct {
    uint32_t word, tries, from;
    t55_ref_t ref;
    uint32_t id;     /* the production word */
    uint16_t known;
    rhythm_t rhythm;
    uint32_t said;   /* what the tag sends by itself, if that is one word */
    bool has_said, said_terminator, again;
    uint8_t page, block; /* of a single read */
    bool raw;            /* its edges are kept, in lfm.hts.heard[0] */
} rd_ask_t;

extern rd_ask_t rd_ask;

extern read_block_t rd_one;

extern uint32_t rd_cands;

extern bool rd_em_adc;
extern bool rd_card_mode; /* reader 1 listens by its interrupt: ended before the reader goes off */

extern read_found_t rd_list[READ_FOUND_MAX], rd_wanted;

extern uint32_t rd_listed;

void rd_carrier_off(uint32_t now);
void rd_carrier_on(uint32_t khz);
void rd_all_off(void);
void rd_finish(read_end_t end);
uint32_t rd_khz_of(uint32_t round);
void rd_new_card(card_kind_t kind);
void rd_em_entry(const uint8_t id[EM4100_ID], uint32_t khz, uint32_t periods);
bool rd_note(uint32_t khz, const uint8_t id[EM4100_ID], uint32_t periods);
void rd_pass_over(void);
read_found_t *rd_add(found_kind_t kind);
heard_t rd_heard(uint32_t khz);
void rd_tell_rhythm(void);
bool rd_heard_rhythm(uint32_t now, uint32_t khz);
bool rd_window_over(uint32_t now);
bool rd_answered(uint32_t *word);
void rd_t55_memory(void);
void rd_ask_step(uint32_t now);
void rd_search_step(uint32_t now);
void rd_card_step(uint32_t now);
void rd_check_step(uint32_t now);

/* reading_felica.c */
extern uint8_t rd_back_version;
bool rd_felica_due(void);
void rd_felica_begin(uint32_t now);
void rd_felica_step(uint32_t now);
mfc_result_t rd_felica_card(void);
uint32_t rd_felica_percent(void);
void rd_felica_check_step(uint32_t now);

#endif

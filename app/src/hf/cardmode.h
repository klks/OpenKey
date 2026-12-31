/* SPDX-License-Identifier: MIT */
/* Reader 1 (back) as a card, by its card mode: docs/spec/card_mode.md. Whether it has one is found once a run.
 * Sending is stepped from the interrupt of plat_hf_tick_start(); plat_sim_stop() ends it. docs/SIMULATE.md */
#ifndef OK_APP_CARDMODE_H
#define OK_APP_CARDMODE_H

#include <stdbool.h>
#include <stdint.h>

#include "iso14443a.h"
#include "felica.h"
#include "nsc.h"

#define CM_READER  0u  /* the back */
#define CM_TICK_US 20u /* a look at the chip: the end of a reader's frame is seen this late at most */

typedef enum { CM_UNKNOWN, CM_NO, CM_YES } cm_known_t;

typedef struct {
    uint32_t heard, answers, selects; /* frames received, answered, selections to the end */
    uint32_t bursts;                  /* NSC: Transmits of three frames */
    uint32_t unsent;                  /* Transmits that did not end in time */
    uint32_t react_us;                /* longest from a frame seen to its Transmit */
    uint32_t reads, refused;          /* READ, FAST_READ, FeliCa's Read answered; refusals sent */
    uint32_t polls, other, bad;       /* FeliCa: Pollings answered, commands not simulated, frames dropped */
    uint8_t last;                     /* code of the last one of `other` */
    uint32_t logins, wrong;           /* Mifare Classic: right and wrong answers of the reader */
    uint32_t slow_us;                 /* the same as react_us, for its frames after the selection */
    uint32_t writes, changes;         /* taken: WRITE, TRANSFER, COMPAT_WRITE, INCR_CNT, FeliCa's Write; those that changed something */
    uint32_t changed;                 /* different blocks, or pages and counters, changed */
} cm_counts_t;

extern const fel_receive_t cm_fel_rx; /* SIMULATE's, and `felica listen` without values */

#define CM_LISTEN_LAST 3u  /* frames kept */
#define CM_LISTEN_DATA 20u /* first bytes of each */

typedef struct {
    uint32_t heard, gap_us; /* gap: from the last frame but one to the last */
    uint16_t error[8];      /* frames with this bit of register 06 */
    struct {
        uint8_t level, error, data[CM_LISTEN_DATA];
    } frame[CM_LISTEN_LAST]; /* number i from 0 is at i % CM_LISTEN_LAST */
} cm_listen_t;

void cm_init(void); /* not known */
cm_known_t cm_known(void);
/* reader 1 up, nothing else on it: step 6 of card_mode.md section 3, then a soft reset; remembered */
bool cm_probe(void);
/* find out when the readers are free; a step a round, free: nothing else uses them */
void cm_want(void);
void cm_step(uint32_t now, bool free);
void cm_stop(void);
/* find out now, where no round runs: boot reader 1, probe, power down. Bounded; a no-op once known */
void cm_detect(void);

/* reader 1 up: section 3 with 26 = 55; false: no card mode, soft reset. Remembered */
bool cm_setup(void);
/* after cm_setup(): answering as this card up to the selection; false: its UID cannot be.
 * c: a card whose pages or sectors are served after it (card_nt.h, card_mfc.h), stays the caller's; NULL: none.
 * A reader may write to it: cm_settle() */
bool cm_card_start(const iso_id_t *id, card_t *c);
/* the main loop: blocks or pages the reader wrote go into the card; also after the interrupt has ended. cm_counts_t.changes */
uint32_t cm_settle(void);
/* the main loop does not look at that card until false: meanwhile the interrupt does it, so that none has to be refused */
void cm_card_aside(bool on);
/* like cm_card_start, and after the select records the reader's Mifare Classic logins (docs/KEYS.md) */
bool cm_capture_start(const iso_id_t *id);
/* after cm_setup(): answering as this FeliCa card with its open blocks (card_fel.h). c stays the caller's.
 * A reader may write to it: cm_settle() */
void cm_felica_start(card_t *c);
/* after cm_setup(): takes down FeliCa frames at 212 kbit/s and answers nothing */
void cm_listen_start(const fel_receive_t *rx);
/* the present or last cm_listen_start(); NULL: something else was started since */
const cm_listen_t *cm_listened(void);
/* after cm_setup(): the frame three times by Transmit, again as soon as that ended (nsck.md 6.1, item 9) */
void cm_nsc_start(const uint8_t frame[NSC_FRAME]);
void cm_counts(cm_counts_t *c); /* of the present or last run */

#endif

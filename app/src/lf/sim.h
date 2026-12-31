/* SPDX-License-Identifier: MIT */
/* SIMULATE: the unit answers a reader as the tag in memory. docs/SIMULATE.md */
#ifndef OK_APP_SIM_H
#define OK_APP_SIM_H

#include <stdbool.h>
#include <stdint.h>

#define SIM_LIMIT_MS 300000u
#define SIM_HF_KHZ   13560u

/* SIM_ENDED: by the time limit; SIM_NO_CHIP: 13.56 MHz, the reader chip did not answer; SIM_NO_CARD_MODE: an
 * ISO 14443-A or FeliCa card, and the chip has no card mode */
typedef enum { SIM_IDLE, SIM_SENDING, SIM_ENDED, SIM_NO_CHIP, SIM_NO_CARD_MODE } sim_state_t;

void sim_init(void);
/* NULL, or why the card in memory cannot be simulated */
const char *sim_card_refused(void);
/* NULL, or why not */
const char *sim_start(bool inverted);
/* Capture keys: act as an ISO 14443-A card and record a reader's logins (docs/KEYS.md). NULL, or why not.
 * However it ends, the logins are saved: capture_save.h */
const char *sim_capture_start(void);
void sim_stop(void);
void sim_step(uint32_t now);
bool sim_busy(void); /* sending */
bool sim_iso_a(void);      /* the card in memory is answered as an ISO 14443-A card */
bool sim_felica(void);     /* it is a FeliCa card */
bool sim_blocks(void);     /* and serves its open blocks */
bool sim_pages(void);      /* and serves its pages after the selection */
bool sim_sectors(void);    /* a Mifare Classic with a known key: its sectors are served */
bool sim_written(void);    /* one of the three, and a reader may write to it */
void sim_probe(void);      /* 13.56 MHz in memory: find out whether reader 1 has card mode */
bool sim_card_mode(void);  /* sending by card mode */

/* kHz: chosen for the EM4100 in memory, else what it was made for; SIM_FDXB_KHZ for FDX-B, 125 for HID,
 * SIM_HF_KHZ for NSC, ISO 14443-A and FeliCa */
uint32_t sim_carrier(void);
const char *sim_set_carrier(uint32_t khz);
void sim_next_carrier(bool up); /* EM4100 only */
void sim_own_carrier(void);     /* forget the choice */

sim_state_t sim_state(void);
bool sim_inverted(void);      /* of the last start */
uint32_t sim_seconds(void);   /* since the start */
uint32_t sim_changed(void);   /* blocks, or pages and counters, changed by a reader in the present or last run, of the card in memory */
/* of the present or last run */
void sim_counts(uint32_t *frames, uint32_t *late);
uint32_t sim_rate(void);     /* frames a second */
uint32_t sim_round_ms(void); /* longest main-loop round */

#endif

/* SPDX-License-Identifier: MIT */
/* Reader 1 as an FM17550 with card mode (docs/spec/card_mode.md section 9), a foreign reader's frames on the
 * time line of now_us(), and the interrupt of plat_hf_tick_start(). */
#ifndef FAKE_CM_H
#define FAKE_CM_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t data[32];                          /* the first bytes; all of the last answer: fake_cm_air */
    uint16_t n;
    uint8_t bits;                              /* in the last byte, 0: 8 */
    uint8_t tx_mode, rx_mode, rf_cfg, control; /* 12, 13, 26 and 0C when it was sent */
    bool raw;                                 /* 1D = 10: the parity bits are in the data */
    uint64_t us, ends;                        /* Transmit, and the end of the answer on air */
    uint32_t after_us;                        /* from the end of the last frame heard */
} fake_cm_sent_t;

#define FAKE_CM_SENT 512u
#define FAKE_CM_AIR  1100u

extern bool fake_card_mode; /* reader 1 is such a chip: version 88, step 6 ready at the first read */
extern bool fake_cm_stuck;  /* a Transmit never ends */
extern bool fake_cm_strict; /* a frame too short for a CRC_A, as REQA, is lost while 13 asks for one */
extern fake_cm_sent_t fake_cm_sent[FAKE_CM_SENT];
extern uint32_t fake_cm_sent_n; /* the first FAKE_CM_SENT are kept */
extern uint32_t fake_cm_lost;   /* frames that came while the chip did not receive */
extern uint32_t fake_cm_ticks, fake_cm_ready_reads; /* reads of 0F, by either chip */
extern uint8_t fake_cm_air[FAKE_CM_AIR];
extern uint32_t fake_cm_late_each, fake_cm_late_us; /* every n-th tick comes that much later; 0: none */
extern uint32_t fake_cm_tick_worst; /* us in the longest tick */
/* a foreign reader: called when an answer has gone out, and after fake_cm_frame()s it may add */
extern void (*fake_cm_reader)(const fake_cm_sent_t *answer);

void fake_cm_reset(void);
/* a frame of the reader that ends at at_us; bits in its last byte, 0: 8; crc: CRC_A added */
void fake_cm_frame(uint64_t at_us, const uint8_t *data, uint32_t n, uint8_t bits, bool crc);
/* the same with these parity bits, of byte k in bit k: an encrypted frame. No CRC is added */
void fake_cm_parity(uint64_t at_us, const uint8_t *data, uint32_t n, uint32_t parity);
/* the same at 212 kbit/s in FeliCa framing: LEN first, its CRC added; good: a right one */
void fake_cm_felica(uint64_t at_us, const uint8_t *data, uint32_t n, bool good);
void fake_cm_drop(void);       /* the frames not yet heard */
void fake_cm_run(uint32_t us); /* time goes on with the interrupt */
bool fake_cm_ticking(void);
bool fake_cm_sending(void);    /* an answer is on air */
uint32_t fake_cm_every(void);  /* us between two ticks */

/* fake_rf.c, for reader 1 while fake_card_mode: true if taken */
bool fake_cm_write(uint8_t reg, uint8_t v);
bool fake_cm_read(uint8_t reg, uint8_t *v);
void fake_cm_off(void); /* plat_lf_off(): the interrupt ends */

#endif

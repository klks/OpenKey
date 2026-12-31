/* SPDX-License-Identifier: MIT */
/* FeliCa as a reader on the back, FM17550 only: docs/spec/felica.md. One exchange per call.
 * Only reading commands go out, and Write Without Encryption to a Lite-S through the lock. */
#ifndef OK_APP_FELICA_H
#define OK_APP_FELICA_H

#include <stdbool.h>
#include <stdint.h>

#include "card.h"

#define FEL_READER   0u    /* the back */
#define FEL_CHIP     0x88u /* VersionReg of an FM17550; an FM17580 (A1) has no FeliCa */
#define FEL_FIELD_MS 21u   /* field before the first Polling: card start-up 20.4 ms */
#define FEL_PACKET   62u   /* the FIFO holds LEN, the packet and maybe 2 CRC bytes */
#define FEL_SCAN     25u   /* codes in one Request Service: its answer and CRC fit the FIFO */
#define FEL_READ_MAX 3u    /* blocks in one Read Without Encryption: 13 + 16 n bytes */
#define FEL_SYS_ANY  0xFFFFu
#define FEL_SYS_LITE 0x88B4u
#define FEL_SYS_NDEF 0x12FCu /* a Lite-S too, if SYS_OP of its MC says so */

/* commands and Lite-S services and blocks */
enum { FEL_POLLING = 0x00, FEL_REQ_SERVICE = 0x02, FEL_REQ_RESPONSE = 0x04, FEL_READ = 0x06, FEL_WRITE = 0x08,
       FEL_REQ_SYSTEM = 0x0C };
#define FEL_LITE_RW     0x0009u /* write here */
#define FEL_LITE_RO     0x000Bu /* reads every block */
#define FEL_LITE_CHECK  0xA0u   /* CRC_CHECK */
#define FEL_ST_BEYOND   0xA8u   /* status 2: block number beyond the service */

typedef enum { FEL_212, FEL_424 } fel_speed_t;

/* modulation and gain on this antenna, the registers in this order: 27 GsNOn, 29 ModGsP, 26 RFCfg, 19 Demod */
typedef struct {
    uint8_t gsn, modgsp, rfcfg, demod;
} fel_tune_t;

/* as a card at 212 kbit/s, the receiver for a reader's frames: registers 18, 19, 1C, 26 */
typedef struct {
    uint8_t threshold, demod, miller, rfcfg;
} fel_receive_t;

extern const fel_tune_t fel_tune_first;
fel_tune_t *fel_tuning(void); /* in use until the next start; `felica tune` sets it */

/* reader 1 can: by its version, and card mode not known to be missing */
bool fel_able(uint8_t version);

/* from ISO 14443-A with the field on (fm_config()): FeliCa at this speed; fel_leave() gives A back */
void fel_enter(uint32_t reader, fel_speed_t speed);
void fel_leave(uint32_t reader);

typedef enum { FEL_OK, FEL_NONE, FEL_BAD, FEL_DEAD, FEL_LOCKED } fel_end_t;

typedef struct {
    uint8_t data[FEL_PACKET]; /* the packet, without LEN */
    uint8_t len;
    uint8_t fifo;   /* bytes the FIFO held, LEN included */
    uint8_t errors; /* ErrorReg, CollErr left out */
} fel_rx_t;

/* one command: code and data, LEN and CRC by the chip; limit from the end of sending to the answer */
fel_end_t fel_exchange(uint32_t reader, const uint8_t *packet, uint32_t n, uint32_t limit_us, fel_rx_t *rx);

typedef struct {
    uint8_t idm[FEL_ID], pmm[FEL_ID];
    uint8_t req[2];
    bool has_req;
} fel_poll_t;

/* slots: 0, 1, 3, 7 or 15 */
fel_end_t fel_polling(uint32_t reader, uint16_t system, uint8_t request, uint8_t slots, fel_poll_t *out, fel_rx_t *rx);
/* the card's time limit by its PMm byte (2 to 7) for n blocks or nodes, plus the answer of size bytes */
uint32_t fel_limit_us(const uint8_t pmm[FEL_ID], uint32_t byte, uint32_t n, uint32_t size);

/* the card of this IDm */
typedef struct {
    uint32_t reader;
    uint8_t idm[FEL_ID], pmm[FEL_ID];
} fel_card_t;

fel_end_t fel_request_systems(const fel_card_t *c, uint16_t *codes, uint32_t most, uint32_t *n);
/* versions: FFFF where a node does not exist */
fel_end_t fel_request_service(const fel_card_t *c, const uint16_t *codes, uint32_t n, uint16_t *versions);
fel_end_t fel_request_response(const fel_card_t *c, uint8_t *mode);
/* up to FEL_READ_MAX blocks of one service; out gets 16 bytes each when status 1 is 00 */
fel_end_t fel_read(const fel_card_t *c, uint16_t service, const uint16_t *blocks, uint32_t n, uint8_t *out,
                   uint8_t status[2]);

/* the lock: only this IDm, only these blocks (bit per S_PAD0..13 and REG), service 0009 */
void fel_lock_open(const uint8_t idm[FEL_ID], uint16_t blocks);
void fel_lock_close(void);
bool fel_lock_is_open(void);
/* one Lite-S block; FEL_LOCKED: not sent */
fel_end_t fel_write(const fel_card_t *c, uint8_t block, const uint8_t data[16], uint8_t status[2]);

/* ---- felica_read.c ---- */

typedef enum { FJ_MORE, FJ_DONE, FJ_GONE } fel_job_end_t;

/* Lite-S by behaviour (spec section 4): Polling 88B4, no answer to Request Response, CRC_CHECK readable */
typedef struct {
    uint8_t step, misses;
    bool lite;
} fel_lite_t;

void fel_lite_begin(fel_lite_t *l);
fel_job_end_t fel_lite_step(fel_lite_t *l, const fel_card_t *c); /* FJ_GONE: the card did not answer Polling */

/* READ of a card: systems, services, blocks. c->fel has IDm and PMm, and sys[0] with systems 1 where
 * Polling named its system */
typedef struct {
    uint8_t step, sys, systems, misses;
    uint8_t single;   /* blocks to read one at a time: a group was refused */
    uint8_t refound;  /* found again without an answer since: 3 and it counts as gone */
    bool lost;
    uint16_t at;      /* Request Service: next code index; reading: next block of the service */
    uint8_t service;  /* being read */
    uint16_t used;    /* blocks in data[] */
    fel_lite_t lite;
    fel_card_t card;  /* of the system being looked at */
} fel_job_t;

void fel_job_begin(fel_job_t *j, uint32_t reader, card_t *c);
fel_job_end_t fel_job_step(fel_job_t *j, card_t *c);
uint32_t fel_job_percent(const fel_job_t *j);
uint32_t fel_blocks_read(const card_t *c);
uint32_t fel_locked(const card_t *c); /* services that need a key */
/* Lite-S blocks read by the job and the write look, in this order */
extern const uint8_t fel_lite_list[];
extern const uint32_t fel_lite_count;
const char *fel_ic_name(const card_t *c);
/* the k-th block kept: its service (index), its number there and its bytes; false past the last */
bool fel_block_at(const card_t *c, uint32_t k, uint32_t *service, uint32_t *block, const uint8_t **data);

#endif

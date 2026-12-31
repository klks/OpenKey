/* SPDX-License-Identifier: MIT */
/* Single steps for a PC: any frame, one Mifare block, the Gen1a read. Not on the screen. docs/APP_BASE.md */
#ifndef OK_APP_PCRAW_H
#define OK_APP_PCRAW_H

#include <stdbool.h>
#include <stdint.h>

#include "iso14443a.h"

#define PCRAW_KEEP_MS 10000u /* a kept field goes off by itself */
#define PCRAW_JOB_MS  1000u

typedef enum { PCRAW_FRAME, PCRAW_READ, PCRAW_WRITE, PCRAW_GEN1A } pcraw_op_t;

typedef struct {
    uint8_t op, reader;
    /* PCRAW_FRAME */
    uint8_t tx[FM_TX_MAX], len, bits; /* bits of the last byte, 0 = 8 */
    bool crc, keep, nosel;
    bool ok;                             /* a frame that writes may go out */
    /* the others */
    uint8_t block, slot, key[6], data[16]; /* data: to write */
} pcraw_job_t;

typedef struct {
    const char *why;  /* NULL: it was done */
    bool selected;    /* id is of this job */
    iso_id_t id;
    fm_end_t end;     /* PCRAW_FRAME, with io */
    fm_io_t io;
    uint8_t data[16]; /* that was read */
} pcraw_result_t;

void pcraw_init(void);
const char *pcraw_start(uint32_t now, const pcraw_job_t *job); /* NULL: started */
void pcraw_step(uint32_t now);
void pcraw_stop(void); /* field off */
bool pcraw_busy(void); /* a job runs */
bool pcraw_held(void); /* the field is kept on */
const pcraw_job_t *pcraw_job(void);
const pcraw_result_t *pcraw_result(void);

#endif

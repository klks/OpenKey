/* SPDX-License-Identifier: MIT */
/* EM4100 onto an EM4305, and its erase: the question of step 1 and the writing of step 2, for write_lf.c.
 * Each takes the carrier while it runs and leaves it off. docs/WRITE.md, ERASE.md */
#ifndef OK_APP_WRITE_EM_H
#define OK_APP_WRITE_EM_H

#include "write_int.h"

/* with the carrier off now */
void write_em_look(uint32_t now);
/* 0 under way; 1: it is one; -1: not; 2: it answered like one and was not read */
int write_em_looked(uint32_t now);
uint32_t write_em_type(void);      /* em4305_type() of the one found */
uint32_t write_em_config(void);    /* its word 4, 0 if not read */
bool write_em_blank(void);         /* an EM4305 whose words 4 to 6 are the factory's */

void write_em_go(uint32_t frame_high, uint32_t frame_low, uint32_t now);
void write_em_erase(uint32_t now); /* back to the factory's words 4 to 6 */
/* 0 under way; 1: words 4 to 6 read back right; -1: the job has ended */
int write_em_step(uint32_t now);
uint32_t write_em_percent(void);
bool write_em_sending(void); /* a frame, or its programming */
void write_em_abort(void);

#endif

/* SPDX-License-Identifier: MIT */
/* Several drive sectors written as a whole or not at all: kept in the reserved area of the
 * SPI flash, then copied into place. A power cut after the commit is finished at the next start. */
#ifndef OK_APP_JOURNAL_H
#define OK_APP_JOURNAL_H

#include <stdbool.h>
#include <stdint.h>

#define JOURNAL_SLOTS 32u

/* false if an earlier commit cannot be finished */
bool journal_begin(void);
bool journal_active(void); /* drive writes go here */
void journal_abort(void);  /* nothing of them reaches the drive */
bool journal_write(uint32_t lba, const uint8_t *data);
/* false: not one of the collected sectors */
bool journal_read(uint32_t lba, void *buf, bool *ok);
bool journal_commit(void);
bool journal_pending(void);    /* committed, not all in place yet */
bool journal_apply_step(void); /* one sector; false: flash error */
void journal_recover(void);    /* at start: finishes what was committed */
void journal_forget(void);     /* before the drive is erased */

#endif

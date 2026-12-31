/* SPDX-License-Identifier: MIT */
/* ERASE: a card back to blank, by the engine of WRITE with an empty card as its source.
 * docs/ERASE.md. write_stop(), write_abort(), write_step() and write_busy() serve it too. */
#ifndef OK_APP_ERASE_H
#define OK_APP_ERASE_H

#include <stdbool.h>
#include <stdint.h>

#include "write.h"

/* each NULL, or why not */
const char *erase_look(uint32_t now);
/* uid: as erase_uid() gives it; NULL from the page */
const char *erase_go(uint32_t now, const char *uid);

write_state_t erase_state(void); /* WRITE_IDLE unless the last job was this one */
bool erase_allowed(void);
uint32_t erase_percent(void);
const char *erase_uid(void); /* as write_blank_uid() */
void erase_lines(write_line_t line, void *ctx);

/* a card with a chip for 13.56 MHz and one for 125 kHz: both were found, one is shown, and all of
 * the above is of that one */
bool erase_two(void);
bool erase_shows_lf(void);
bool erase_show(bool lf); /* false: nothing to choose */

#endif

/* SPDX-License-Identifier: MIT */
/* What a reader wrote to the simulated card is saved by itself, to a copy beside the card's file (docs/SIMULATE.md). */
#ifndef OK_APP_SIM_SAVE_H
#define OK_APP_SIM_SAVE_H

#include <stdbool.h>
#include <stdint.h>

#define SIM_SAVE_QUIET_MS 1000u  /* nothing written for this long */
#define SIM_SAVE_AGAIN_MS 5000u  /* after a failure */
#define SIM_SAVE_AFTER    12u    /* tries after the end of a run */
#define SIM_SAVE_LAST_MS  15000u /* the last one holds up a load or switching off, at most */

void sim_save_init(void);
void sim_save_begin(void);   /* a run starts */
void sim_save_written(void); /* a reader has changed the card in memory */
void sim_save_end(void);     /* the run is over, or the card may be gone soon: save now */
void sim_save_step(uint32_t now, bool sending);
bool sim_save_last(void); /* the save at the end is still to come or running */

/* of the present or last run, NULL if not so */
const char *sim_saved(void);     /* the file, as long as the card in memory is in it */
const char *sim_not_saved(void); /* why the last try failed; it is tried again */
/* the page is open or left: look for a copy of the card in memory */
void sim_save_look(bool on);
/* before a run: its name, if the card in memory is not from a copy itself; NULL: none, or not known yet */
const char *sim_save_newer(void);

#endif

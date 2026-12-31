/* SPDX-License-Identifier: MIT */
/* Watches what the PC writes and puts OpenKey UF2 blocks into the "new" area, and the asset pack
 * that comes before them into its slot (assets.h). */
#ifndef OK_APP_UPDATE_H
#define OK_APP_UPDATE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UPDATE_IDLE,
    UPDATE_RECEIVING,
    UPDATE_READY, /* a whole, valid image waits for OK */
    UPDATE_BAD,
    UPDATE_PACK   /* the own asset pack, missing until now, is installed; the app is the one running */
} update_state_t;

void update_init(void);
/* 512 bytes as the PC wrote them. Needs a layout. */
void update_block(const uint8_t *block, uint32_t now);
void update_step(uint32_t now); /* notices a file that stopped arriving */
void update_drop(void);
/* Sets state "waiting"; NULL on success, else why not. The caller restarts. */
const char *update_confirm(void);

update_state_t update_state(void);
const char *update_reason(void);  /* UPDATE_BAD */
uint32_t update_version(void);    /* UPDATE_READY */
uint32_t update_percent(void);    /* UPDATE_RECEIVING */
uint32_t update_changes(void);    /* counts new files and results */

#endif

/* SPDX-License-Identifier: MIT */
/* One work area for jobs that never run at the same time. */
#ifndef OK_APP_WORK_H
#define OK_APP_WORK_H

#include <stdbool.h>

#include "card.h"

#define WORK_SIZE sizeof(card_t) /* the largest user */

typedef enum { WORK_NONE, WORK_LIST, WORK_CARD, WORK_UPDATE, WORK_FORMAT, WORK_ERASE, WORK_WIFI } work_owner_t;

void *work_take(work_owner_t who); /* aligned for card_t; what was in it is gone */
bool work_mine(work_owner_t who);  /* false: taken since, start again */
/* for an owner that must hear of it first: lose() runs before another takes the area */
void work_keep(void (*lose)(void));
void work_leave(void); /* given back */

#endif

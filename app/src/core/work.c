/* SPDX-License-Identifier: MIT */
#include "work.h"

static union {
    card_t align;
    unsigned char bytes[WORK_SIZE];
} area;
static work_owner_t owner;
static void (*keeper)(void);

void *work_take(work_owner_t who)
{
    if (keeper && who != owner) {
        void (*lose)(void) = keeper;
        keeper = 0;
        lose();
    }
    owner = who;
    return area.bytes;
}

bool work_mine(work_owner_t who)
{
    return owner == who;
}

void work_keep(void (*lose)(void))
{
    keeper = lose;
}

void work_leave(void)
{
    keeper = 0;
    owner = WORK_NONE;
}

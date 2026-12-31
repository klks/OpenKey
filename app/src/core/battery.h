/* SPDX-License-Identifier: MIT */
/* The kinds of battery a unit can have, and their limits. */
#ifndef OK_APP_BATTERY_H
#define OK_APP_BATTERY_H

#include <stdint.h>

#define BATTERY_WRONG_MV 2500u /* below: the measurement is wrong */

typedef struct {
    const char *name;  /* in commands */
    const char *label; /* in the menu */
    uint16_t low_mv;    /* the header says "Low" below this */
    uint16_t empty_mv;  /* switches off below this */
    uint16_t update_mv; /* needed to install an update */
    uint16_t most_mv;   /* never reached by this kind: the setting looks wrong; 0: no such limit */
} battery_type_t;

extern const battery_type_t battery_types[];
extern const uint32_t battery_type_count;

#endif

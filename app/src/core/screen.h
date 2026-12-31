/* SPDX-License-Identifier: MIT */
/* Screen times and what the battery reading means. No hardware of its own. */
#ifndef OK_APP_SCREEN_H
#define OK_APP_SCREEN_H

#include <stdbool.h>
#include <stdint.h>

#define SCREEN_DIM_PERCENT 10u
#define BATTERY_SAMPLE_MS  1000u
#define BATTERY_MEAN       11u /* samples: they span 10 s */

typedef enum { BATTERY_OK, BATTERY_LOW, BATTERY_EMPTY } battery_t;

typedef struct {
    uint32_t now;
    bool usb;
    bool busy;              /* a job, or a file arriving or waiting for OK */
    uint32_t dim_s, off_s;  /* 0 = never */
    uint32_t type;          /* line in battery_types; a change starts the mean again */
    uint32_t (*battery_mv)(void); /* asked once a second, on battery */
} screen_in_t;

void screen_init(uint32_t now);
/* a key or a command that changes something; true: the screen was dim */
bool screen_touch(uint32_t now);
void screen_step(const screen_in_t *in);
void screen_wake(void); /* not dim, the time goes on */
bool screen_dim(void);
uint32_t screen_percent(uint32_t brightness); /* of the backlight */
bool screen_take_off(void); /* true once when the time to switch off has come */
battery_t screen_battery(void);
bool screen_battery_odd(void);    /* too high for the chosen kind */
uint32_t screen_battery_mv(void); /* the mean, 0 until there is one */

#endif

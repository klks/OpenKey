/* SPDX-License-Identifier: MIT */
/* The buzzer's sounds (docs/MENU.md, "Sound"). No hardware of its own. */
#ifndef OK_APP_SOUND_H
#define OK_APP_SOUND_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { SOUND_KEY, SOUND_GOOD, SOUND_BAD, SOUND_ASK, SOUND_COUNT } sound_t;

void sound_init(void);
/* As the setting allows; never with a field on. Call a result after the fields are off. */
void sound_play(sound_t s);
void sound_force(sound_t s); /* also with sound off: the buzzer test */
void sound_stop(void);
void sound_step(uint32_t now); /* after the card and file steps */
void sound_chosen(void);       /* the user has changed the setting */

const char *sound_name(sound_t s);
int sound_find(const char *name); /* -1 if unknown */
/* the last one asked for, NULL if none; count since the start */
const char *sound_last(uint32_t *count, bool *played);

/* From the timer: the pin's level, and the us until the next call; 0: done, the pin low. */
uint32_t sound_tick(bool *high);

/* the timer: buzzer_hw.c or the test fake. It calls sound_tick(). */
void plat_tone_start(void);
void plat_tone_stop(void); /* the pin is low afterwards */
bool plat_tone_running(void);

#endif

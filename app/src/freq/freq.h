/* SPDX-License-Identifier: MIT */
/* Measuring a foreign reader (docs/FREQUENCY.md), stepped from the main loop. Only listens. */
#ifndef OK_APP_FREQ_H
#define OK_APP_FREQ_H

#include <stdbool.h>
#include <stdint.h>

#define FREQ_SETTINGS  6u      /* of the antenna */
#define FREQ_GONE_MS   1000u   /* a value older than this is the last one */
#define FREQ_LIMIT_MS  120000u /* without any field */
#define FREQ_FULL      500u    /* level shown as 100 % */

typedef enum { FREQ_IDLE, FREQ_MEASURING, FREQ_STOPPED } freq_state_t;

typedef struct {
    freq_state_t state;
    uint32_t hz;      /* shown value at 125 kHz, 0: none yet */
    uint32_t age;     /* ms since it was measured */
    uint32_t level;   /* at PC1, of that measurement */
    uint32_t setting; /* 1 to 6 */
    bool hf;          /* a 13.56 MHz reader was noticed */
    uint32_t hf_age;
    bool u8_known, u8;
    bool no_reader;   /* reader 1 does not answer */
} freq_t;

void freq_init(void);
const char *freq_refused(void); /* NULL if a measurement may start */
const char *freq_start(void);
void freq_stop(void);           /* everything back; the values stay */
void freq_reset(void);          /* stopped, and the values forgotten */
void freq_step(uint32_t now);
bool freq_busy(void);
void freq_get(freq_t *f);

#endif

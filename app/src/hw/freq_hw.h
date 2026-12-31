/* SPDX-License-Identifier: MIT */
/* The pins of the frequency measurement: freq_hw.c or the test fake. */
#ifndef OK_APP_FREQ_HW_H
#define OK_APP_FREQ_HW_H

#include <stdbool.h>
#include <stdint.h>

/* carrier off, PB4 high, PB3 low, PC1 analog, pull-ups at U8's outputs */
void freq_hw_open(void);
void freq_hw_close(void);              /* all as before */
void freq_hw_adc(bool on);             /* only PC1, for freq_hw_level() */
void freq_hw_tune(uint32_t setting);   /* 0 to 5 */
uint32_t freq_hw_level(void);          /* one conversion of PC1 */
bool freq_hw_u8_low(void);             /* PC8 or PA10 seen low just now */
/* 64 rising edges at PA10, in 84 MHz ticks */
void freq_hw_capture_start(uint16_t at[64]);
bool freq_hw_capture_done(void);
void freq_hw_capture_stop(void);

#endif

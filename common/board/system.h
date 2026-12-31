/* SPDX-License-Identifier: MIT */
/* Chip set-up shared by the bootloader and the test app. No board wiring. */
#ifndef OK_SYSTEM_H
#define OK_SYSTEM_H

#include <stdint.h>

#include "stm32f4xx.h"

void clock_init(void);  /* 84 MHz core, 48 MHz USB */
void clock_reset(void); /* back to the reset clocks */
void tick_init(void);
uint32_t millis(void);
void usb_hw_init(void); /* PA11/PA12 and the OTG clock; PA13/PA14 stay as they are */
void usb_serial(char out[25]);

/* independent watchdog, /256. Cannot be stopped; a reset ends it. */
#define WATCHDOG_APP_RELOAD      1000u  /* about 8 s at 32 kHz, 5 s at the fastest LSI */
#define WATCHDOG_RECOVERY_RELOAD 0xFFFu /* about 33 s at 32 kHz, 22 s at the fastest LSI */
void watchdog_start(uint32_t reload);
void watchdog_feed(void); /* harmless if not running */

/* backup registers: needs PWR */
void backup_enable(void);

#endif

/* SPDX-License-Identifier: MIT */
/* What the hardware test needs beyond plat.h and rf_hw: hwtest_hw.c, hw.c or the test fake. */
#ifndef OK_APP_TEST_HW_H
#define OK_APP_TEST_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "wifi_hw.h"

uint32_t plat_flash_kb(void);          /* size the chip reports */
const uint8_t *plat_app_flash(void);   /* the app's image */
uint32_t plat_spi_flash_id(void);      /* maker, type, capacity; FFFFFF: nothing answers */
uint32_t plat_supply_mv(void);         /* from the internal reference */
bool plat_usb_host(void);              /* a PC has set the port up */

/* U8's outputs, PC8 and PA10: inputs with pull-up, or back to how they were */
void plat_u8_pins(bool on);
void plat_u8_sample(uint32_t n, uint32_t *pc8_high, uint32_t *pa10_high);
/* TIM1 takes the time of 64 rising edges at PA10, in 84 MHz ticks */
void plat_capture_start(uint16_t at[64]);
bool plat_capture_done(void);
void plat_capture_stop(void);          /* PA10 an input with pull-up again */

#endif

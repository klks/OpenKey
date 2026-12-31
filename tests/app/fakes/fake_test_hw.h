/* SPDX-License-Identifier: MIT */
/* The parts the hardware test looks at, good, missing or wrong. */
#ifndef FAKE_TEST_HW_H
#define FAKE_TEST_HW_H

#include <stdbool.h>
#include <stdint.h>

extern uint32_t fake_chip_id, fake_flash_kb, fake_spi_id, fake_supply;
extern bool fake_host;
extern uint32_t fake_u8[2][2];       /* [125 kHz off, on][PC8, PA10] percent high */
extern bool fake_u8_stays;           /* PC8 does not fall again */
extern uint32_t fake_ticks[2];       /* of a period at 125 and 175 kHz */
extern bool fake_no_edges;
extern int fake_wifi_ms;             /* answers an AT this long after it, -1 never */
extern const char *fake_wifi_answer; /* to each AT it hears */
extern const char *fake_wifi_boot;   /* said on open and after the reset, NULL: nothing */
extern uint32_t fake_wifi_deaf_ms;   /* hears no AT this long after open */
extern bool fake_wifi_needs_enable;  /* only with PA14 high */
extern uint32_t fake_wifi_enables, fake_wifi_sends;

void fake_test_hw_reset(void);
void fake_u8_missing(void);
bool fake_wifi_pa14(void); /* held */
bool fake_wifi_port(void); /* open */
bool fake_test_hw_idle(void); /* every pin, timer and the module as before, no field */

#endif

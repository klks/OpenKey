/* SPDX-License-Identifier: MIT */
/* The WiFi module's wires: USART1 on PB6 and PB7, its reset on PA14: wifi_hw.c or the test fake. */
#ifndef OK_APP_WIFI_HW_H
#define OK_APP_WIFI_HW_H

#include <stdbool.h>
#include <stdint.h>

/* ring: filled by DMA until plat_wifi_close(); stays the caller's */
void plat_wifi_open(uint8_t *ring, uint32_t size);
void plat_wifi_send(const char *s);
int plat_wifi_read(void);       /* the next byte received since plat_wifi_open(), -1 none */
void plat_wifi_enable(bool on); /* PA14 high, or the debug clock again */
void plat_wifi_reset(bool low); /* only while enabled */
void plat_wifi_close(void);     /* after what is being sent */

#endif

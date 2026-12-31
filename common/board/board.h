/* SPDX-License-Identifier: MIT */
/* Everything that depends on the board's wiring (docs/spec/board.md). */
#ifndef OK_BOARD_H
#define OK_BOARD_H

#include <stdbool.h>
#include <stdint.h>

#include "ok_spi.h" /* the SPI flash, also board code */

typedef enum {
    BOARD_MSG_SAVING,      /* keeping the old firmware */
    BOARD_MSG_INSTALLING,
    BOARD_MSG_RESTORING,
    BOARD_MSG_RECOVERY,    /* drive is up, waiting for a file */
    BOARD_MSG_WRITING,
    BOARD_MSG_BAD_FILE,
    BOARD_MSG_DONE,
    BOARD_MSG_COUNT
} board_msg_t;

/* Pins, SPI flash; the panel waits for the first message. Clocks still at reset (HSI 16 MHz). */
void board_init(void);
/* BACK or OTHER held */
bool board_recovery_keys(void);
/* May be called often with the same message. */
void board_show(board_msg_t msg);
/* Called all the time while the recovery drive runs (power key and the like). */
void board_poll(void);
/* The red button was held: everything to sleep, wait for release, standby. */
void board_off(void);
/* Switch off again; only returns if it cannot. Called before board_init(). */
void board_standby(void);
/* True if the USB core is to sense VBUS on PA9. */
bool board_usb_vbus_sense(void);
/* Stop board peripherals before the app starts. */
void board_release(void);
/* RCC_AHB1 bits not to reset at hand-over, e.g. the GPIO port holding power on. */
uint32_t board_keep_ahb1(void);

#endif

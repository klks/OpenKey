/* SPDX-License-Identifier: MIT */
/* Writes the captured logins to logs/captured.txt on the drive, stepped from the main loop like
 * the hardware-test report (test/hwreport.c). The PC reads the file with tools/openkey/unit.py
 * capture. docs/KEYS.md, docs/SPI_LAYOUT.md */
#ifndef OK_APP_CAPTURE_SAVE_H
#define OK_APP_CAPTURE_SAVE_H

#include <stdbool.h>
#include <stdint.h>

#define CAPTURE_FILE "logs/captured.txt"

void capture_save_init(void);
/* Write the logins now in the capture store, once the drive is free; NULL, or why not. */
const char *capture_save_start(void);
void capture_save_step(uint32_t now);
bool capture_save_busy(void);
const char *capture_save_text(void); /* the last outcome for the page, NULL until there is one */

#endif

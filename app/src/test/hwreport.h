/* SPDX-License-Identifier: MIT */
/* logs/test.txt on the drive: the unit and every test's result. Through the journal, with the PC
 * kept off the drive meanwhile. */
#ifndef OK_APP_HWREPORT_H
#define OK_APP_HWREPORT_H

#include <stdbool.h>
#include <stdint.h>

void report_init(void);
const char *report_start(void); /* NULL, or why not */
void report_step(uint32_t now);
bool report_busy(void);
const char *report_text(void); /* "Saving...", how it ended, or NULL if never asked */

#endif

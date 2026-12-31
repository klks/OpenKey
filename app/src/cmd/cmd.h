/* SPDX-License-Identifier: MIT */
/* The command port: lines of text, each answered by lines and "ok" or "error <reason>". */
#ifndef OK_APP_CMD_H
#define OK_APP_CMD_H

#include <stdbool.h>
#include <stdint.h>

#define CMD_LINE_MAX 300u /* a command with the longest file name */

void cmd_init(void);
void cmd_byte(uint8_t c); /* only while cmd_listening() */
bool cmd_listening(void); /* idle, or an answer waits for a job and some commands still run */
bool cmd_busy(void);      /* an answer is still going out: call cmd_step() */
void cmd_step(void);

#endif

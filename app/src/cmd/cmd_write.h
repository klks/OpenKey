/* SPDX-License-Identifier: MIT */
/* The commands of WRITE (docs/WRITE.md). */
#ifndef OK_APP_CMD_WRITE_H
#define OK_APP_CMD_WRITE_H

#include <stdbool.h>
#include <stdint.h>

#include "write.h"

/* as cmd_card() */
bool cmd_write(char *line, void (*print)(const char *), const char **why, bool *changed);
/* what mf magic heard */
void cmd_magic_status(void (*print)(const char *));

#endif

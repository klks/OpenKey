/* SPDX-License-Identifier: MIT */
/* The `erase` commands, docs/ERASE.md. */
#ifndef OK_APP_CMD_ERASE_H
#define OK_APP_CMD_ERASE_H

#include <stdbool.h>

/* false: not an `erase` command. why: NULL or why not; changed: the screen is to be redrawn */
bool cmd_erase(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

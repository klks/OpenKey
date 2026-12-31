/* SPDX-License-Identifier: MIT */
/* The command keys (docs/KEYS.md). */
#ifndef OK_APP_CMD_KEYS_H
#define OK_APP_CMD_KEYS_H

#include <stdbool.h>

/* False: not this command. why: NULL on success. changed: it did something. */
bool cmd_keys(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

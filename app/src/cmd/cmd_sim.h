/* SPDX-License-Identifier: MIT */
/* The command simulate (docs/SIMULATE.md). */
#ifndef OK_APP_CMD_SIM_H
#define OK_APP_CMD_SIM_H

#include <stdbool.h>

/* False: not this command. why: NULL on success. changed: it did something. */
bool cmd_sim(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

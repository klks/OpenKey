/* SPDX-License-Identifier: MIT */
/* The command of the frequency page (docs/FREQUENCY.md). */
#ifndef OK_APP_CMD_FREQ_H
#define OK_APP_CMD_FREQ_H

#include <stdbool.h>

/* as cmd_card() */
bool cmd_freq(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

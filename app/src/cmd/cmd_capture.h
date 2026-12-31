/* SPDX-License-Identifier: MIT */
#ifndef OK_APP_CMD_CAPTURE_H
#define OK_APP_CMD_CAPTURE_H

#include <stdbool.h>

/* capture | capture start | capture stop. docs/KEYS.md */
bool cmd_capture(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

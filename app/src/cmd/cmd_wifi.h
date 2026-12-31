/* SPDX-License-Identifier: MIT */
/* The command "wifi" (docs/WIFI.md). */
#ifndef OK_APP_CMD_WIFI_H
#define OK_APP_CMD_WIFI_H

#include <stdbool.h>

/* rest: the line after "wifi". true: the answer follows from cmd_wifi_step() */
bool cmd_wifi_start(char *rest);
bool cmd_wifi_step(void); /* true: answered */

#endif

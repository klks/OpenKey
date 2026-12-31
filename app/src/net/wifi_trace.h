/* SPDX-License-Identifier: MIT */
/* The last lines to and from the WiFi module, for "wifi trace". It outlives the session. */
#ifndef OK_APP_WIFI_TRACE_H
#define OK_APP_WIFI_TRACE_H

#include <stdbool.h>

#define TRACE_LINES 24u
#define TRACE_TEXT  40u  /* of a line, the rest is cut */
#define TRACE_NAME  '\1' /* a network name stands between these two */
#define TRACE_END   '\2'
#define TRACE_MAC   '\3' /* and a MAC address between this and TRACE_END; marked here */

void wifi_trace_reset(void);
/* step: a string that stays; mark: '>' sent, '<' received, '!' failed, ' ' neither */
void wifi_trace_add(const char *step, char mark, const char *text);
void wifi_trace_more(const char *step); /* one more row, counted in one line */
void wifi_trace_say(bool names, void (*print)(const char *line));

#endif

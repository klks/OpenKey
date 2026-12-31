/* SPDX-License-Identifier: MIT */
/* The command "lf hts" (docs/READ.md). */
#ifndef OK_APP_CMD_HTS_H
#define OK_APP_CMD_HTS_H

#include <stdbool.h>
#include <stdint.h>

#include "hitags.h"

/* false: the line is not "lf hts". Else *why is NULL or the usage, and *opt what is asked for */
bool cmd_hts_parse(const char *line, const char **why, hts_opt_t *opt);
/* "name: first edge ..." and the distances */
void cmd_hts_heard(const char *name, const hts_heard_t *h, void (*print)(const char *));
/* what the sessions of the last write heard (hitags.h), nothing if there is none */
void cmd_hts_trace(void (*print)(const char *));
/* prints one exchange a call, *next from 0; true when all is said, ok or error included */
bool cmd_hts_say(uint32_t *next, void (*print)(const char *));

#endif

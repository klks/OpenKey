/* SPDX-License-Identifier: MIT */
/* "hf raw", "mf block" and "mf gen1a": single steps for a PC. */
#ifndef OK_APP_CMD_PC_H
#define OK_APP_CMD_PC_H

#include <stdbool.h>

/* true: one of these; why: NULL if a job was started */
bool cmd_pc(char *line, const char **why);
/* when pcraw_busy() has ended: the answer's lines; returns why it failed or NULL */
const char *cmd_pc_say(void (*print)(const char *));

#endif

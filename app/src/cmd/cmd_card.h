/* SPDX-License-Identifier: MIT */
/* The commands of the card page (docs/CARD.md): detect, found, read, edit. */
#ifndef OK_APP_CMD_CARD_H
#define OK_APP_CMD_CARD_H

#include <stdbool.h>

/* NULL if the line is none of them; else the command's answer: why is set where it failed.
 * changed: the command did something, so the screen times start again. */
bool cmd_card(char *line, void (*print)(const char *), const char **why, bool *changed);

#endif

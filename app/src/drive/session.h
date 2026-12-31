/* SPDX-License-Identifier: MIT */
/* The firmware's own changes to the drive the PC also sees: meanwhile the PC sees no medium. */
#ifndef OK_APP_SESSION_H
#define OK_APP_SESSION_H

#include <stdbool.h>
#include <stdint.h>

#define SESSION_QUIET_MS 2000u  /* the PC has not written for this long */
#define SESSION_WAIT_MS  10000u /* at most */
#define SESSION_HIDE_MS  1500u  /* the PC sees no medium at least this long */

/* who changes the drive; flags */
typedef enum { SESSION_CARDS = 1, SESSION_KEYS = 2, SESSION_REPORT = 4 } session_t;

void session_init(void);
bool session_quiet(void); /* no PC, or it has been quiet and sends no update */
/* Hides the medium from now; it shows again once all have ended and the PC has noticed. */
void session_begin(session_t who, uint32_t now);
void session_end(session_t who);
void session_step(uint32_t now);
void session_show(void); /* at once, unless one still writes */
bool session_hidden(void);
void session_refused(void); /* the PC was told there is none */

#endif

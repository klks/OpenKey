/* SPDX-License-Identifier: MIT */
#ifndef OK_STATE_H
#define OK_STATE_H

#include <stdbool.h>
#include <stdint.h>

#include "ok_layout.h"

/* True if the SPI flash carries our layout header. Without it, nothing there is trusted. */
bool ok_layout_present(void);

/* For the app, after asking the user. Writes both copies and clears the state records. */
bool ok_layout_create(void);

/* Newest valid record. OK_STATE_NONE if there is none or no layout. */
ok_state_t ok_state_read(void);

/* Writes the older copy. Refuses without a layout. */
bool ok_state_write(uint8_t state, uint8_t attempts);

#endif

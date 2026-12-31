/* SPDX-License-Identifier: MIT */
/* Start order from step 2 on: update, trial and rollback. No hardware access of its own. */
#ifndef OK_BOOT_H
#define OK_BOOT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool recovery_asked;    /* key held or app request */
} ok_boot_in_t;

typedef enum {
    OK_BOOT_APP,
    OK_BOOT_APP_TRIAL, /* the app, on trial */
    OK_BOOT_RECOVERY
} ok_boot_action_t;

ok_boot_action_t ok_boot_run(const ok_boot_in_t *in);
/* ok_state_write(), tried a few times */
bool ok_boot_state(uint8_t state, uint8_t attempts);

#endif

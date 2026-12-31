/* SPDX-License-Identifier: MIT */
#ifndef OK_RECOVERY_H
#define OK_RECOVERY_H

/* Runs the USB drive. Restarts the chip when a new app is in place. */
void recovery_run(void) __attribute__((noreturn));

#endif

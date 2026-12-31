/* SPDX-License-Identifier: MIT */
/* The recovery drive: a FAT volume made up on the fly, taking a UF2 file for the app. */
#ifndef OK_DRIVE_H
#define OK_DRIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "uf2.h"

#define OK_DRIVE_SECTORS 0x10109u /* 512 bytes each, FAT16 */

typedef struct {
    ok_uf2_rx_t rx;
    uint8_t erased;      /* app sectors erased in this transfer */
    uint32_t first_word; /* held back until the file is complete */
    uint32_t app_len;    /* app present at start, 0 if none */
    uint32_t app_version;
    bool done;
} ok_drive_t;

typedef enum {
    OK_DRIVE_IGNORED,
    OK_DRIVE_STORED,
    OK_DRIVE_DONE, /* a complete valid app is in place */
    OK_DRIVE_BAD   /* write error or damaged file; copy it again */
} ok_drive_result_t;

void ok_drive_init(ok_drive_t *d);
void ok_drive_read(const ok_drive_t *d, uint32_t lba, uint8_t *out);
ok_drive_result_t ok_drive_write(ok_drive_t *d, const uint8_t *sector);

#endif

/* SPDX-License-Identifier: MIT
 * Block format from Microsoft UF2, via TinyUF2.
 * Copyright (c) Microsoft Corporation
 * Copyright (c) Ha Thach for Adafruit Industries
 */
#ifndef OK_UF2_H
#define OK_UF2_H

#include <stdbool.h>
#include <stdint.h>

#include "ok_layout.h"

#define UF2_MAGIC_START0     0x0A324655u
#define UF2_MAGIC_START1     0x9E5D5157u
#define UF2_MAGIC_END        0x0AB16F30u
#define UF2_FLAG_NOFLASH     0x00000001u
#define UF2_FLAG_CONTAINER   0x00001000u
#define UF2_FLAG_FAMILYID    0x00002000u

#define OK_UF2_PAYLOAD       256u
#define OK_UF2_MAX_BLOCKS    (OK_APP_MAX / OK_UF2_PAYLOAD)

typedef struct {
    uint32_t magic0, magic1, flags, addr, size, block, blocks, family;
    uint8_t data[476];
    uint32_t magic_end;
} ok_uf2_block_t;

_Static_assert(sizeof(ok_uf2_block_t) == 512, "uf2 block");

/* Receiver: decides what a 512-byte block means. The caller stores the data. */
typedef struct {
    uint32_t blocks; /* 0: no transfer yet */
    uint32_t count;
    uint8_t seen[OK_UF2_MAX_BLOCKS / 8];
} ok_uf2_rx_t;

typedef enum {
    OK_UF2_REJECT,    /* not UF2, or not for us */
    OK_UF2_FIRST,     /* a new transfer starts with this block: prepare, then store it */
    OK_UF2_NEW,       /* store it */
    OK_UF2_DUPLICATE  /* seen before; if the content differs, reset and feed again */
} ok_uf2_result_t;

void ok_uf2_reset(ok_uf2_rx_t *rx);

/* Unless rejected, *off is the image offset of b->data (OK_UF2_PAYLOAD bytes). */
ok_uf2_result_t ok_uf2_feed(ok_uf2_rx_t *rx, const ok_uf2_block_t *b, uint32_t *off);

bool ok_uf2_complete(const ok_uf2_rx_t *rx);

#endif

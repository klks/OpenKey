/* SPDX-License-Identifier: MIT */
/* The asset pack in the SPI flash: which slot holds the app's own, reading it, receiving a new one. */
#ifndef OK_APP_ASSETS_H
#define OK_APP_ASSETS_H

#include <stdbool.h>
#include <stdint.h>

#include "uf2.h"

#define ASSET_SLOTS      2u
#define ASSET_MAX_BLOCKS (OK_ASSET_MAX / OK_UF2_PAYLOAD)

/* Looks for a whole pack with id own (0: none wanted). */
void assets_init(uint32_t own);
bool assets_ok(void);        /* the own pack is there */
int assets_slot(void);       /* its slot, -1 if none */
uint32_t assets_changes(void); /* counts the times the own pack came, went or was looked for */
/* SPI offset and length of a section of the own pack */
bool assets_section(uint32_t id, uint32_t *off, uint32_t *len);
/* As ok_spi_read, but first waits a short time for a program or erase to end; false if it does not. */
bool assets_read(uint32_t off, void *buf, uint32_t len);
/* A slot holding a whole pack with this id, -1 if none. Reads the whole pack. */
int assets_find(uint32_t id);
bool assets_keeps(uint32_t off); /* the SPI sector at off holds the own pack: the first setup keeps it */

/* ---- receiving, for update.c ---- */

typedef enum {
    ASSET_RX_NONE,
    ASSET_RX_RECEIVING,
    ASSET_RX_DONE,  /* whole and sound, its header written */
    ASSET_RX_BAD
} asset_rx_state_t;

typedef enum {
    ASSET_RX_IGNORED, /* seen before with the same content */
    ASSET_RX_STORED,
    ASSET_RX_FIRST,   /* stored, the first block of a new pack */
    ASSET_RX_ENDED    /* stored; the pack is done or bad */
} asset_rx_result_t;

bool assets_rx_ours(const ok_uf2_block_t *b); /* a block of an asset segment */
void assets_rx_reset(void);
/* Stores the block in the slot that does not hold the own pack. again: start over on a block seen before. */
asset_rx_result_t assets_rx_block(const ok_uf2_block_t *b, bool again);
asset_rx_state_t assets_rx_state(void);
const char *assets_rx_reason(void); /* ASSET_RX_BAD */
uint32_t assets_rx_id(void);        /* ASSET_RX_DONE */
uint32_t assets_rx_blocks(void);    /* of the pack, 0 if none */
uint32_t assets_rx_count(void);     /* received */
bool assets_rx_adopted(void);       /* it was the own pack, missing until then */

#endif

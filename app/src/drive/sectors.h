/* SPDX-License-Identifier: MIT */
/* The OPENKEY drive: 4 KB sectors straight onto the SPI area. */
#ifndef OK_APP_SECTORS_H
#define OK_APP_SECTORS_H

#include <stdbool.h>
#include <stdint.h>

#define DRIVE_SECTOR_SIZE 4096u
#define DRIVE_SECTORS     1536u

/* Both refuse sectors outside the drive. */
bool drive_read(uint32_t lba, void *buf);
bool drive_write(uint32_t lba, const void *data); /* erases and writes only if it differs */
/* n bytes of one sector */
bool drive_peek(uint32_t lba, uint32_t at, void *buf, uint32_t n);
/* one 4 KB sector anywhere in the SPI flash, erased only if it differs */
bool sector_store(uint32_t off, const void *data);
/* the same, from another place in the flash */
bool sector_copy(uint32_t from, uint32_t to);

#endif

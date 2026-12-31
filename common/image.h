/* SPDX-License-Identifier: MIT */
#ifndef OK_IMAGE_H
#define OK_IMAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "ok_layout.h"

/* Read len bytes at offset off of an image, wherever it is stored. */
typedef bool (*ok_read_fn)(void *ctx, uint32_t off, void *buf, uint32_t len);

/* True if board, length, CRC and vectors are right. Fills *hdr if not NULL. */
bool ok_image_check(ok_read_fn read, void *ctx, ok_image_header_t *hdr);

/* Image in an SPI area. */
bool ok_image_check_spi(uint32_t area_off, ok_image_header_t *hdr);
bool ok_image_read_spi(void *area_off, uint32_t off, void *buf, uint32_t len);

#endif

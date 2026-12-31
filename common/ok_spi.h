/* SPDX-License-Identifier: MIT */
/* SPI NOR flash, implemented by each program (board or test fake). */
#ifndef OK_SPI_H
#define OK_SPI_H

#include <stdbool.h>
#include <stdint.h>

bool ok_spi_read(uint32_t off, void *buf, uint32_t len);
bool ok_spi_erase(uint32_t off);                                   /* one 4 KB sector */
bool ok_spi_program(uint32_t off, const void *data, uint32_t len); /* within one 256-byte page */
bool ok_spi_ready(uint32_t wait_us); /* no program or erase running; waits at most wait_us */

#endif

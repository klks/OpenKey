/* SPDX-License-Identifier: MIT */
#ifndef OK_CRC32_H
#define OK_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* CRC-32 as in zlib. Start with 0, pass the result back in to continue. */
uint32_t ok_crc32(uint32_t crc, const void *data, size_t len);

#endif

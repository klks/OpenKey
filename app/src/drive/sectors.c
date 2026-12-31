/* SPDX-License-Identifier: MIT */
#include "sectors.h"

#include <string.h>

#include "ok_layout.h"
#include "ok_spi.h"

static uint32_t offset_of(uint32_t lba)
{
    return OK_DRIVE_OFF + lba * DRIVE_SECTOR_SIZE;
}

bool drive_read(uint32_t lba, void *buf)
{
    return lba < DRIVE_SECTORS && ok_spi_read(offset_of(lba), buf, DRIVE_SECTOR_SIZE);
}

static bool same(uint32_t off, const uint8_t *data)
{
    uint8_t have[OK_SPI_PAGE];

    for (uint32_t i = 0; i < DRIVE_SECTOR_SIZE; i += sizeof have) {
        if (!ok_spi_read(off + i, have, sizeof have) || memcmp(have, data + i, sizeof have) != 0)
            return false;
    }
    return true;
}

static bool blank(const uint8_t *p, uint32_t n)
{
    while (n--) {
        if (*p++ != 0xFF)
            return false;
    }
    return true;
}

bool drive_peek(uint32_t lba, uint32_t at, void *buf, uint32_t n)
{
    return lba < DRIVE_SECTORS && at <= DRIVE_SECTOR_SIZE && n <= DRIVE_SECTOR_SIZE - at &&
           ok_spi_read(offset_of(lba) + at, buf, n);
}

bool sector_store(uint32_t off, const void *data)
{
    const uint8_t *p = data;

    if (same(off, p))
        return true;
    if (!ok_spi_erase(off))
        return false;
    for (uint32_t i = 0; i < DRIVE_SECTOR_SIZE; i += OK_SPI_PAGE) {
        if (!blank(p + i, OK_SPI_PAGE) && !ok_spi_program(off + i, p + i, OK_SPI_PAGE))
            return false;
    }
    return true;
}

/* page by page from the first, so a cut copy has a blank end */
bool sector_copy(uint32_t from, uint32_t to)
{
    uint8_t a[OK_SPI_PAGE], b[OK_SPI_PAGE];
    bool same = true;

    for (uint32_t i = 0; same && i < DRIVE_SECTOR_SIZE; i += sizeof a) {
        if (!ok_spi_read(from + i, a, sizeof a) || !ok_spi_read(to + i, b, sizeof b))
            return false;
        same = !memcmp(a, b, sizeof a);
    }
    if (same)
        return true;
    if (!ok_spi_erase(to))
        return false;
    for (uint32_t i = 0; i < DRIVE_SECTOR_SIZE; i += sizeof a) {
        if (!ok_spi_read(from + i, a, sizeof a) || (!blank(a, sizeof a) && !ok_spi_program(to + i, a, sizeof a)))
            return false;
    }
    return true;
}

bool drive_write(uint32_t lba, const void *data)
{
    return lba < DRIVE_SECTORS && sector_store(offset_of(lba), data);
}

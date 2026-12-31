/* SPDX-License-Identifier: MIT */
#include "image.h"

#include <stddef.h>
#include <string.h>

#include "crc32.h"
#include "ok_spi.h"

bool ok_image_check(ok_read_fn read, void *ctx, ok_image_header_t *hdr)
{
    ok_image_header_t h;
    uint32_t vec[2];
    uint8_t buf[256];

    if (!read(ctx, OK_HDR_OFFSET, &h, sizeof h) || !read(ctx, 0, vec, sizeof vec))
        return false;
    if (h.magic != OK_HDR_MAGIC || h.header_version != OK_HDR_VERSION || h.board_id != OK_BOARD_ID)
        return false;
    if (h.length < OK_HDR_OFFSET + sizeof h || h.length > OK_APP_MAX || (h.length & 3))
        return false;
    /* stack pointer in RAM, reset handler thumb and inside the image */
    if (vec[0] <= OK_RAM_BASE || vec[0] > OK_RAM_END || (vec[0] & 3))
        return false;
    if (!(vec[1] & 1) || vec[1] < OK_APP_BASE + 8 || vec[1] >= OK_APP_BASE + h.length)
        return false;

    const uint32_t field = OK_HDR_OFFSET + offsetof(ok_image_header_t, crc32);
    uint32_t crc = 0;
    for (uint32_t off = 0; off < h.length; off += sizeof buf) {
        uint32_t n = h.length - off < sizeof buf ? h.length - off : sizeof buf;
        if (!read(ctx, off, buf, n))
            return false;
        if (field >= off && field < off + n)
            memset(buf + (field - off), 0, 4);
        crc = ok_crc32(crc, buf, n);
    }
    if (crc != h.crc32)
        return false;
    if (hdr)
        *hdr = h;
    return true;
}

bool ok_image_read_spi(void *area_off, uint32_t off, void *buf, uint32_t len)
{
    return ok_spi_read(*(const uint32_t *)area_off + off, buf, len);
}

bool ok_image_check_spi(uint32_t area_off, ok_image_header_t *hdr)
{
    return ok_image_check(ok_image_read_spi, &area_off, hdr);
}

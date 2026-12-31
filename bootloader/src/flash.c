/* SPDX-License-Identifier: MIT */
#include "flash.h"

#include <string.h>

#include "ok_layout.h"

uint32_t ok_flash_sector_addr(uint32_t s)
{
    /* RM0368: 4 x 16 KB, 1 x 64 KB, 3 x 128 KB */
    if (s < 4)
        return OK_FLASH_BASE + s * 0x4000u;
    if (s == 4)
        return OK_FLASH_BASE + 0x10000u;
    return OK_FLASH_BASE + 0x20000u + (s - 5) * 0x20000u;
}

uint32_t ok_flash_sector_of(uint32_t addr)
{
    uint32_t s = 0;
    while (s + 1 < OK_FLASH_SECTORS && addr >= ok_flash_sector_addr(s + 1))
        s++;
    return s;
}

/* the one place that protects the bootloader */
static bool writable(uint32_t addr, uint32_t len)
{
    return addr >= OK_APP_BASE && addr < OK_APP_END && len <= OK_APP_END - addr;
}

bool ok_flash_erase(uint32_t sector)
{
    if (sector >= OK_FLASH_SECTORS || !writable(ok_flash_sector_addr(sector), 1))
        return false;
    return flash_ll_erase(sector);
}

bool ok_flash_write(uint32_t addr, const void *data, uint32_t len)
{
    const uint8_t *p = data;

    if (!writable(addr, len) || (addr & 3) || (len & 3))
        return false;
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t word, back;
        memcpy(&word, p + i, 4);
        if (word != 0xFFFFFFFFu && !flash_ll_program_word(addr + i, word))
            return false;
        flash_ll_read(addr + i, &back, 4);
        if (back != word)
            return false;
    }
    return true;
}

void ok_flash_read(uint32_t addr, void *buf, uint32_t len)
{
    flash_ll_read(addr, buf, len);
}

bool ok_flash_read_app(void *ctx, uint32_t off, void *buf, uint32_t len)
{
    (void)ctx;
    if (off > OK_APP_MAX || len > OK_APP_MAX - off)
        return false;
    flash_ll_read(OK_APP_BASE + off, buf, len);
    return true;
}

/* SPDX-License-Identifier: MIT */
#include "fake.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "flash.h"
#include "ok_layout.h"

#define PAGE 0x1000u

uint8_t iflash[IFLASH_SIZE];
uint8_t spi[SPI_SIZE];
static uint8_t iflash_base[IFLASH_SIZE], spi_base[SPI_SIZE];
static uint8_t iflash_dirty[IFLASH_SIZE / PAGE], spi_dirty[SPI_SIZE / PAGE];

jmp_buf power_lost;
long ops, spi_writes, iflash_erases[8];
void (*fake_on_write)(uint32_t off, bool erase);
void (*fake_on_read)(uint32_t off, uint32_t len);
static long cut_at = -1;
static int cut_torn;
long fail_read = -1, fail_erase = -1, fail_program = -1;
bool fail_more;
uint32_t fake_spi_busy_us, fake_spi_waited_us;

static bool failed(long *count)
{
    if (*count < 0)
        return false;
    if (*count) {
        --*count;
        return false;
    }
    if (!fail_more)
        *count = -1;
    return true;
}

static void die(const char *why)
{
    printf("FAKE: %s\n", why);
    exit(2);
}

void fake_snapshot(void)
{
    memcpy(iflash_base, iflash, sizeof iflash);
    memcpy(spi_base, spi, sizeof spi);
    memset(iflash_dirty, 0, sizeof iflash_dirty);
    memset(spi_dirty, 0, sizeof spi_dirty);
}

void fake_restore(void)
{
    for (uint32_t i = 0; i < IFLASH_SIZE / PAGE; i++) {
        if (iflash_dirty[i])
            memcpy(iflash + i * PAGE, iflash_base + i * PAGE, PAGE);
        iflash_dirty[i] = 0;
    }
    for (uint32_t i = 0; i < SPI_SIZE / PAGE; i++) {
        if (spi_dirty[i])
            memcpy(spi + i * PAGE, spi_base + i * PAGE, PAGE);
        spi_dirty[i] = 0;
    }
}

void fake_arm(long cut, int torn)
{
    cut_at = cut;
    cut_torn = torn;
    ops = 0;
}

/* -1: run normally; 0: die before; 1: die half way */
static int op(void)
{
    if (ops++ != cut_at)
        return -1;
    cut_at = -1;
    return cut_torn;
}

static void mark(uint8_t *dirty, uint32_t off, uint32_t len)
{
    for (uint32_t p = off / PAGE; p <= (off + len - 1) / PAGE; p++)
        dirty[p] = 1;
}

/* a half erased block: some bytes done, some bits of others, the rest old */
static void erase(uint8_t *mem, uint32_t len, int torn)
{
    if (!torn) {
        memset(mem, 0xFF, len);
        return;
    }
    for (uint32_t i = 0; i < len; i++) {
        if (i % 5 < 2)
            mem[i] = 0xFF;
        else if (i % 5 == 2)
            mem[i] |= 0x5A;
    }
}

bool flash_ll_erase(uint32_t sector)
{
    if (sector >= 8)
        die("erase of a sector that does not exist");
    uint32_t off = ok_flash_sector_addr(sector) - OK_FLASH_BASE;
    uint32_t end = sector == 7 ? IFLASH_SIZE : ok_flash_sector_addr(sector + 1) - OK_FLASH_BASE;
    int cut = op();

    if (cut == 0)
        longjmp(power_lost, 1);
    mark(iflash_dirty, off, end - off);
    erase(iflash + off, end - off, cut == 1);
    if (cut == 1)
        longjmp(power_lost, 1);
    iflash_erases[sector]++;
    return true;
}

bool flash_ll_program_word(uint32_t addr, uint32_t word)
{
    uint32_t off = addr - OK_FLASH_BASE, have;
    if (addr < OK_FLASH_BASE || off + 4 > IFLASH_SIZE || (off & 3))
        die("bad program address");
    int cut = op();

    if (cut == 0)
        longjmp(power_lost, 1);
    mark(iflash_dirty, off, 4);
    memcpy(&have, iflash + off, 4);
    have &= cut == 1 ? word | 0xFF00FF0Fu : word;
    memcpy(iflash + off, &have, 4);
    if (cut == 1)
        longjmp(power_lost, 1);
    return true;
}

void flash_ll_read(uint32_t addr, void *buf, uint32_t len)
{
    if (addr < OK_FLASH_BASE || addr - OK_FLASH_BASE + len > IFLASH_SIZE)
        die("read outside internal flash");
    memcpy(buf, iflash + (addr - OK_FLASH_BASE), len);
}

bool ok_spi_read(uint32_t off, void *buf, uint32_t len)
{
    if (off > SPI_SIZE || len > SPI_SIZE - off)
        die("SPI read out of range");
    if (fake_on_read)
        fake_on_read(off, len);
    if (failed(&fail_read))
        return false;
    memcpy(buf, spi + off, len);
    return true;
}

bool ok_spi_ready(uint32_t wait_us)
{
    uint32_t w = wait_us < fake_spi_busy_us ? wait_us : fake_spi_busy_us;

    fake_spi_waited_us += w;
    fake_spi_busy_us -= w;
    return !fake_spi_busy_us;
}

bool ok_spi_erase(uint32_t off)
{
    if (off % OK_SPI_SECTOR || off >= SPI_SIZE)
        die("bad SPI erase");
    if (fake_on_write)
        fake_on_write(off, true);
    if (failed(&fail_erase))
        return false;
    int cut = op();

    if (cut == 0)
        longjmp(power_lost, 1);
    mark(spi_dirty, off, OK_SPI_SECTOR);
    erase(spi + off, OK_SPI_SECTOR, cut == 1);
    spi_writes++;
    if (cut == 1)
        longjmp(power_lost, 1);
    return true;
}

bool ok_spi_program(uint32_t off, const void *data, uint32_t len)
{
    const uint8_t *p = data;
    if (!len || off >= SPI_SIZE || len > SPI_SIZE - off || off / OK_SPI_PAGE != (off + len - 1) / OK_SPI_PAGE)
        die("bad SPI program");
    if (fake_on_write)
        fake_on_write(off, false);
    if (failed(&fail_program))
        return false;
    int cut = op();

    if (cut == 0)
        longjmp(power_lost, 1);
    mark(spi_dirty, off, len);
    for (uint32_t i = 0; i < (cut == 1 ? len / 2 : len); i++)
        spi[off + i] &= p[i];
    spi_writes++;
    if (cut == 1)
        longjmp(power_lost, 1);
    return true;
}

void board_show(board_msg_t msg)
{
    (void)msg;
}

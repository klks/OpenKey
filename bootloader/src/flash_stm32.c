/* SPDX-License-Identifier: MIT */
#include <string.h>

#include "flash.h"
#include "stm32f4xx.h"

#define FLASH_ERRORS (FLASH_SR_WRPERR | FLASH_SR_PGAERR | FLASH_SR_PGPERR | FLASH_SR_PGSERR | FLASH_SR_RDERR)
#define PSIZE_WORD   FLASH_CR_PSIZE_1 /* needs 2.7 V or more */
#define BUSY_SPIN    0x4000000u       /* seconds; a 128 KB erase takes up to 4 */

static bool idle(void)
{
    for (uint32_t n = 0; n < BUSY_SPIN; n++) {
        if (!(FLASH->SR & FLASH_SR_BSY))
            return true;
    }
    return false;
}

static void unlock(void)
{
    idle();
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
    FLASH->SR = FLASH_ERRORS;
}

static bool finish(void)
{
    __DSB();
    bool ok = idle() && !(FLASH->SR & FLASH_ERRORS);
    FLASH->CR = FLASH_CR_LOCK;
    return ok;
}

/* cached copies of erased or written words are stale */
static void flush_cache(void)
{
    uint32_t acr = FLASH->ACR;

    FLASH->ACR = acr & ~(FLASH_ACR_DCEN | FLASH_ACR_ICEN);
    FLASH->ACR |= FLASH_ACR_DCRST | FLASH_ACR_ICRST;
    FLASH->ACR &= ~(FLASH_ACR_DCRST | FLASH_ACR_ICRST);
    FLASH->ACR = acr;
}

bool flash_ll_erase(uint32_t sector)
{
    unlock();
    FLASH->CR = PSIZE_WORD | FLASH_CR_SER | (sector << FLASH_CR_SNB_Pos);
    FLASH->CR |= FLASH_CR_STRT;
    bool ok = finish();
    flush_cache();
    return ok;
}

bool flash_ll_program_word(uint32_t addr, uint32_t word)
{
    unlock();
    FLASH->CR = PSIZE_WORD | FLASH_CR_PG;
    *(volatile uint32_t *)addr = word;
    bool ok = finish();
    flush_cache();
    return ok;
}

void flash_ll_read(uint32_t addr, void *buf, uint32_t len)
{
    memcpy(buf, (const void *)addr, len);
}

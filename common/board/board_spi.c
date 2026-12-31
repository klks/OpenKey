/* SPDX-License-Identifier: MIT */
/* SPI1 and the 8 MB NOR flash on it. */
#include "board_hw.h"
#include "ok_spi.h"
#include "system.h"

#define SPI_SPIN        100000u    /* loops; a byte takes far less */
#define FLASH_HZ        42000000u
#define FLASH_BYTES     0x800000u
#define PAGE_TIMEOUT_MS 100u       /* typical maximum 3 ms */
#define ERASE_TIMEOUT_MS 3000u     /* typical maximum 400 ms */

static bool present;

void spi_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;
    (void)RCC->APB2ENR;
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~0xFFF00000u) | 0x55500000u; /* PA5..7 AF5 */
    pin_setup(GPIOA, 5, PIN_AF, PULL_NONE, 3);
    pin_setup(GPIOA, 6, PIN_AF, PULL_NONE, 3);
    pin_setup(GPIOA, 7, PIN_AF, PULL_NONE, 3);
    spi_speed(FLASH_HZ);
}

void spi_wait_idle(void)
{
    for (uint32_t n = 0; n < SPI_SPIN && (SPI1->SR & SPI_SR_BSY); n++) {
    }
}

/* mode 0, MSB first, fastest setting not above max_hz (APB2 runs at the core clock) */
void spi_speed(uint32_t max_hz)
{
    uint32_t br = 0;

    while (br < 7 && (SystemCoreClock >> (br + 1)) > max_hz)
        br++;
    spi_wait_idle();
    SPI1->CR1 = 0;
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | (br << SPI_CR1_BR_Pos);
    SPI1->CR1 |= SPI_CR1_SPE;
}

uint8_t spi_xfer(uint8_t out)
{
    uint32_t n;

    for (n = 0; n < SPI_SPIN && !(SPI1->SR & SPI_SR_TXE); n++) {
    }
    SPI1->DR = out;
    for (n = 0; n < SPI_SPIN && !(SPI1->SR & SPI_SR_RXNE); n++) {
    }
    return (uint8_t)SPI1->DR;
}

void spi_send(uint8_t out)
{
    for (uint32_t n = 0; n < SPI_SPIN && !(SPI1->SR & SPI_SR_TXE); n++) {
    }
    SPI1->DR = out;
}

void spi_send_end(void)
{
    for (uint32_t n = 0; n < SPI_SPIN && !(SPI1->SR & SPI_SR_TXE); n++) {
    }
    spi_wait_idle();
    (void)SPI1->DR; /* drop what came back, and the overrun flag with it */
    (void)SPI1->SR;
}

/* ---- flash chip ---- */

static void select_flash(void)
{
    spi_speed(FLASH_HZ);
    pin_write(PIN_FLASH_CS, false);
}

static void release_flash(void)
{
    spi_wait_idle();
    pin_write(PIN_FLASH_CS, true);
}

static void command(uint8_t c)
{
    select_flash();
    spi_xfer(c);
    release_flash();
}

static void address(uint8_t c, uint32_t off)
{
    spi_xfer(c);
    spi_xfer((uint8_t)(off >> 16));
    spi_xfer((uint8_t)(off >> 8));
    spi_xfer((uint8_t)off);
}

static uint8_t status(void)
{
    select_flash();
    spi_xfer(0x05);
    uint8_t s = spi_xfer(0xFF);
    release_flash();
    return s;
}

static bool wait_ready(uint32_t timeout_ms)
{
    for (uint32_t us = 0; us < timeout_ms * 1000u; us += 10) {
        if (!(status() & 1))
            return true;
        delay_us(10);
    }
    return false;
}

bool ok_spi_ready(uint32_t wait_us)
{
    for (uint32_t us = 0; present; us += 10) {
        if (!(status() & 1))
            return true;
        if (us >= wait_us)
            break;
        delay_us(10);
    }
    return false;
}

void flash_chip_init(void)
{
    command(0xAB); /* it stays in deep power-down across an MCU reset */
    delay_us(100);
    uint8_t s = status();
    if (s != 0xFF && (s & 1)) /* a reset in the middle of an erase */
        wait_ready(ERASE_TIMEOUT_MS);

    select_flash();
    spi_xfer(0x9F);
    spi_xfer(0xFF);
    spi_xfer(0xFF);
    present = spi_xfer(0xFF) == 0x17; /* 8 MB, any maker */
    release_flash();
}

uint32_t flash_chip_id(void)
{
    select_flash();
    spi_xfer(0x9F);
    uint32_t id = 0;
    for (int i = 0; i < 3; i++)
        id = id << 8 | spi_xfer(0xFF);
    release_flash();
    return id;
}

void flash_chip_sleep(void)
{
    if (present)
        command(0xB9);
}

static bool inside(uint32_t off, uint32_t len)
{
    return present && off < FLASH_BYTES && len <= FLASH_BYTES - off;
}

bool ok_spi_read(uint32_t off, void *buf, uint32_t len)
{
    uint8_t *p = buf;

    if (!inside(off, len))
        return false;
    select_flash();
    address(0x03, off);
    while (len--)
        *p++ = spi_xfer(0xFF);
    release_flash();
    return true;
}

bool ok_spi_erase(uint32_t off)
{
    if (!inside(off, 0x1000) || (off & 0xFFF))
        return false;
    command(0x06);
    select_flash();
    address(0x20, off);
    release_flash();
    return wait_ready(ERASE_TIMEOUT_MS);
}

bool ok_spi_program(uint32_t off, const void *data, uint32_t len)
{
    const uint8_t *p = data;

    if (!inside(off, len) || !len || len > 256 - (off & 255))
        return false;
    command(0x06);
    select_flash();
    address(0x02, off);
    while (len--)
        spi_xfer(*p++);
    release_flash();
    return wait_ready(PAGE_TIMEOUT_MS);
}

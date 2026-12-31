/* SPDX-License-Identifier: MIT */
/* Inside the board code: pins, delays, the SPI1 bus. Wiring: docs/spec/board.md */
#ifndef OK_BOARD_HW_H
#define OK_BOARD_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "stm32f4xx.h"

#define PIN(port, n)      port, (n)

/* shared SPI1 bus */
#define PIN_PANEL_CS      PIN(GPIOC, 4)
#define PIN_PANEL_DC      PIN(GPIOB, 0)
#define PIN_PANEL_RESET   PIN(GPIOC, 5)
#define PIN_PANEL_POWER   PIN(GPIOB, 9)
#define PIN_FLASH_CS      PIN(GPIOB, 1)
#define PIN_BACKLIGHT     PIN(GPIOA, 1)
#define PIN_RED_BUTTON    PIN(GPIOA, 0)

typedef enum { PIN_IN, PIN_OUT, PIN_AF } pin_mode_t;
typedef enum { PULL_NONE, PULL_UP, PULL_DOWN } pin_pull_t;

/* Never call with PA13 or PA14. */
static inline void pin_setup(GPIO_TypeDef *p, uint32_t n, pin_mode_t mode, pin_pull_t pull, uint32_t speed)
{
    p->OSPEEDR = (p->OSPEEDR & ~(3u << (2 * n))) | (speed << (2 * n));
    p->PUPDR = (p->PUPDR & ~(3u << (2 * n))) | ((uint32_t)pull << (2 * n));
    p->MODER = (p->MODER & ~(3u << (2 * n))) | ((uint32_t)mode << (2 * n));
}

static inline void pin_write(GPIO_TypeDef *p, uint32_t n, bool high)
{
    p->BSRR = high ? 1u << n : 1u << (n + 16);
}

static inline bool pin_read(GPIO_TypeDef *p, uint32_t n)
{
    return p->IDR & (1u << n);
}

/* busy delays on the cycle counter, any clock */
void delay_us(uint32_t us);
void delay_ms(uint32_t ms);

void spi_init(void);
void spi_speed(uint32_t max_hz);
uint8_t spi_xfer(uint8_t out);
void spi_wait_idle(void); /* before a chip select or D/C changes */
void spi_send(uint8_t out); /* send only; spi_send_end() before anything else */
void spi_send_end(void);

void flash_chip_init(void);
uint32_t flash_chip_id(void); /* maker, type, capacity */
void flash_chip_sleep(void);

bool panel_start(void); /* true if it was off */
void panel_window(uint32_t x, uint32_t y, uint32_t w, uint32_t h); /* then pixels, then panel_end() */
void panel_pixel(uint16_t rgb565);
void panel_pixels(const uint16_t *p, uint32_t n);
void panel_end(void);
void panel_backlight(bool on);
void panel_off(void); /* dark, asleep, unpowered */

#endif

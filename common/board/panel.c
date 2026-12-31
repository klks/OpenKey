/* SPDX-License-Identifier: MIT */
/* 240x320 panel, ST7789 or ILI9341. */
#include "board_hw.h"

#define ST7789_HZ  42000000u
#define ILI9341_HZ 10500000u /* its datasheet's limit, about */
#define ID_HZ      2625000u
#define ID_TRIES   3

static bool powered;
static uint32_t write_hz;

static void command(uint8_t c, const uint8_t *data, uint32_t n)
{
    pin_write(PIN_PANEL_DC, false);
    pin_write(PIN_PANEL_CS, false);
    spi_xfer(c);
    spi_wait_idle();
    pin_write(PIN_PANEL_DC, true);
    while (n--)
        spi_xfer(*data++);
    spi_wait_idle();
    pin_write(PIN_PANEL_CS, true);
}

/* Voltages, timing and gamma stay as the reset loads them: the chip's defaults or the panel maker's own. */
static void format(bool st)
{
    static const uint8_t rgb565 = 0x55, rgb = 0x00, bgr = 0x08;
    static const uint8_t reversed[] = {0x0A, 0xA2}; /* the default, with the columns from S720 to S1 */

    command(0x3A, &rgb565, 1);
    command(0x36, st ? &rgb : &bgr, 1);
    if (!st)
        command(0xB6, reversed, sizeof reversed);
}

static bool is_st7789(void)
{
    spi_speed(ID_HZ);
    delay_ms(1);
    for (int attempt = 0; attempt < ID_TRIES; attempt++) {
        uint8_t id[3];

        command(0x04, 0, 0); /* CS must go high before the answer */
        pin_write(PIN_PANEL_CS, false);
        spi_xfer(0xFF); /* dummy */
        for (int i = 0; i < 3; i++)
            id[i] = spi_xfer(0xFF);
        spi_wait_idle();
        pin_write(PIN_PANEL_CS, true);
        if (id[0] == 0x42 && id[1] == 0xA9 && id[2] == 0x00)
            return true;
    }
    return false;
}

static void start(void)
{
    pin_write(PIN_PANEL_POWER, true);
    pin_write(PIN_PANEL_RESET, true);
    delay_ms(5);
    pin_write(PIN_PANEL_RESET, false);
    delay_ms(10);
    pin_write(PIN_PANEL_RESET, true);
    delay_ms(120);

    bool st = is_st7789();
    write_hz = st ? ST7789_HZ : ILI9341_HZ;
    spi_speed(write_hz);
    command(0x11, 0, 0);
    delay_ms(120);
    format(st);
    command(0x29, 0, 0);
    powered = true;
}

bool panel_start(void)
{
    if (powered)
        return false;
    start();
    return true;
}

/* select a rectangle and leave the panel ready for its pixels */
void panel_window(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t x1 = x + w - 1, y1 = y + h - 1;
    const uint8_t cols[4] = {(uint8_t)(x >> 8), (uint8_t)x, (uint8_t)(x1 >> 8), (uint8_t)x1};
    const uint8_t rows[4] = {(uint8_t)(y >> 8), (uint8_t)y, (uint8_t)(y1 >> 8), (uint8_t)y1};

    spi_speed(write_hz);
    command(0x2A, cols, 4);
    command(0x2B, rows, 4);
    pin_write(PIN_PANEL_DC, false);
    pin_write(PIN_PANEL_CS, false);
    spi_xfer(0x2C);
    spi_wait_idle();
    pin_write(PIN_PANEL_DC, true);
}


void panel_pixel(uint16_t c)
{
    spi_xfer((uint8_t)(c >> 8));
    spi_xfer((uint8_t)c);
}

/* send without waiting for the bytes that come back */
void panel_pixels(const uint16_t *p, uint32_t n)
{
    while (n--) {
        uint32_t c = *p++;
        spi_send((uint8_t)(c >> 8));
        spi_send((uint8_t)c);
    }
}

void panel_end(void)
{
    spi_send_end();
    pin_write(PIN_PANEL_CS, true);
}

void panel_backlight(bool on)
{
    pin_write(PIN_BACKLIGHT, on);
}

void panel_off(void)
{
    pin_write(PIN_BACKLIGHT, false);
    if (powered) {
        spi_speed(write_hz);
        command(0x10, 0, 0); /* sleep */
        delay_ms(5);
    }
    pin_write(PIN_PANEL_POWER, false);
    powered = false;
}

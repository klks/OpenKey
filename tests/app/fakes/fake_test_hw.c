/* SPDX-License-Identifier: MIT */
#include "fake_test_hw.h"

#include <string.h>

#include "fake.h"
#include "fake_plat.h"
#include "fake_rf.h"
#include "fake_wifi.h"
#include "ok_layout.h"
#include "test_hw.h"

uint32_t fake_chip_id = 0x10016433, fake_flash_kb = 512, fake_spi_id = 0xEF4017, fake_supply = 3300;
bool fake_host = true, fake_u8_stays, fake_no_edges, fake_wifi_needs_enable;
uint32_t fake_u8[2][2], fake_ticks[2], fake_wifi_enables, fake_wifi_sends;
int fake_wifi_ms = -1;
const char *fake_wifi_answer, *fake_wifi_boot;
uint32_t fake_wifi_deaf_ms;

static bool pins, capturing, wifi_open, enabled, was_on;
static uint16_t *capture_to;
static uint32_t capture_at, wifi_at;

/* what is on its way from the module */
static struct {
    const char *text;
    uint32_t at;
} said[16];
static uint32_t said_n, said_at, said_pos;

static void module_says(const char *text, uint32_t in_ms)
{
    if (text && said_n < sizeof said / sizeof said[0]) {
        said[said_n].text = text;
        said[said_n++].at = fake_now + in_ms;
    }
}

void fake_test_hw_reset(void)
{
    fake_chip_id = 0x10016433;
    fake_flash_kb = 512;
    fake_spi_id = 0xEF4017;
    fake_supply = 3300;
    fake_host = true;
    fake_u8_stays = fake_no_edges = fake_wifi_needs_enable = false;
    fake_u8[0][0] = fake_u8[0][1] = 0;
    fake_u8[1][0] = 100;
    fake_u8[1][1] = 53;
    fake_ticks[0] = 672;
    fake_ticks[1] = 480;
    fake_wifi_ms = 20;
    fake_wifi_answer = "AT\r\r\n\r\nOK\r\n"; /* the echo first */
    fake_wifi_boot = NULL;
    fake_wifi_deaf_ms = 0;
    said_n = said_at = said_pos = 0;
    fake_wifi_enables = fake_wifi_sends = 0;
    pins = capturing = wifi_open = enabled = was_on = false;
    fake_wm_reset();
}

void fake_u8_missing(void)
{
    for (int f = 0; f < 2; f++)
        fake_u8[f][0] = fake_u8[f][1] = 100;
    fake_no_edges = true;
}

bool fake_test_hw_idle(void)
{
    return !pins && !capturing && !wifi_open && !enabled && fake_all_off();
}

uint32_t plat_flash_kb(void) { return fake_flash_kb; }
const uint8_t *plat_app_flash(void) { return iflash + (OK_APP_BASE - OK_FLASH_BASE); }
uint32_t plat_spi_flash_id(void) { return fake_spi_id; }
uint32_t plat_supply_mv(void) { return fake_supply; }
bool plat_usb_host(void) { return fake_usb && fake_host; }

void plat_u8_pins(bool on)
{
    pins = on;
    was_on = false;
}

void plat_u8_sample(uint32_t n, uint32_t *pc8, uint32_t *pa10)
{
    bool on = fake_lf_khz() != 0;

    was_on |= on;
    *pc8 = n * fake_u8[on || (fake_u8_stays && was_on)][0] / 100;
    *pa10 = n * fake_u8[on][1] / 100;
    if (!pins)
        *pc8 = *pa10 = 0; /* floating: nothing to judge */
}

void plat_capture_start(uint16_t at[64])
{
    capturing = true;
    capture_to = at;
    capture_at = fake_now;
}

bool plat_capture_done(void)
{
    uint32_t khz = fake_lf_khz();

    if (!capturing || !khz || fake_no_edges || !pins || fake_now - capture_at < 1)
        return false;
    for (uint32_t i = 0; i < 64; i++)
        capture_to[i] = (uint16_t)(60000u + i * fake_ticks[khz == 175]); /* the counter wraps */
    return true;
}

void plat_capture_stop(void) { capturing = false; }

bool fake_wifi_pa14(void) { return enabled; }
bool fake_wifi_port(void) { return wifi_open; }

void plat_wifi_open(uint8_t *ring, uint32_t size)
{
    (void)ring;
    (void)size;
    wifi_open = true;
    if (fake_wm.on) {
        fake_wm_open();
        return;
    }
    wifi_at = fake_now;
    said_n = said_at = said_pos = 0;
    if (!fake_wifi_needs_enable)
        module_says(fake_wifi_boot, 1);
}

void plat_wifi_send(const char *s)
{
    if (fake_wm.on) {
        fake_wm_send(s);
        return;
    }
    if (strcmp(s, "AT\r\n") != 0)
        return;
    fake_wifi_sends++;
    if (fake_wifi_ms >= 0 && (!fake_wifi_needs_enable || enabled) && fake_now - wifi_at >= fake_wifi_deaf_ms)
        module_says(fake_wifi_answer, (uint32_t)fake_wifi_ms);
}

int plat_wifi_read(void)
{
    if (fake_wm.on)
        return wifi_open ? fake_wm_read() : -1;
    if (!wifi_open || said_at >= said_n || (int32_t)(fake_now - said[said_at].at) < 0)
        return -1;
    char c = said[said_at].text[said_pos++];
    if (!said[said_at].text[said_pos]) {
        said_at++;
        said_pos = 0;
    }
    return (uint8_t)c;
}

void plat_wifi_enable(bool on)
{
    if (on && !enabled) {
        fake_wifi_enables++;
        if (fake_wifi_needs_enable)
            module_says(fake_wifi_boot, 1);
    }
    enabled = on;
    if (fake_wm.on)
        fake_wm_power(on);
}

void plat_wifi_reset(bool low)
{
    if (fake_wm.on && enabled)
        fake_wm_nrst(low);
}

void plat_wifi_close(void) { wifi_open = false; }

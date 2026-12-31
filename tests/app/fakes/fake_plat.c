/* SPDX-License-Identifier: MIT */
#include "fake_plat.h"

#include <string.h>

#include "fake.h"
#include "fake_test_hw.h"
#include "plat.h"
#include "sound.h"

uint32_t fake_now, fake_mv = 3900;
bool fake_usb = true;
int fake_reboots, fake_recoveries, fake_offs, fake_hangs, fake_keys_seen;
char out[1 << 19];
uint32_t out_len;

uint32_t fake_page;

void fake_plat_reset(void)
{
    fake_mv = 3900;
    fake_usb = true;
    fake_reboots = fake_recoveries = fake_offs = fake_hangs = fake_keys_seen = 0;
    out_len = 0;
    fake_page = 0;
    fake_tone_clear();
}

/* ---- the buzzer's timer ---- */

fake_part_t fake_parts[FAKE_PARTS];
uint32_t fake_part_count, fake_starts;
bool fake_buzzer;
static bool tone_on;
static uint64_t tone_next;

void fake_tone_clear(void)
{
    fake_part_count = fake_starts = 0;
    fake_buzzer = tone_on = false;
}

static void tone_tick(void)
{
    bool high;
    uint32_t us = sound_tick(&high);
    bool rise = high && !fake_buzzer;

    fake_buzzer = high;
    if (!us) {
        tone_on = false;
        return;
    }
    tone_next += us;
    fake_part_t *p = fake_part_count ? &fake_parts[fake_part_count - 1] : NULL;
    if (!p || p->half_us != us) {
        if (fake_part_count >= FAKE_PARTS)
            return;
        p = &fake_parts[fake_part_count++];
        *p = (fake_part_t){us, 0, 0};
    }
    p->halves++;
    p->rises += rise;
}

static void tone_run(void)
{
    while (tone_on && tone_next <= (uint64_t)fake_now * 1000u)
        tone_tick();
}

void plat_tone_start(void)
{
    fake_starts++;
    tone_on = true;
    tone_next = (uint64_t)fake_now * 1000u;
    tone_tick();
}

void plat_tone_stop(void)
{
    tone_run();
    tone_on = fake_buzzer = false;
}

bool plat_tone_running(void)
{
    tone_run();
    return tone_on;
}

uint32_t plat_millis(void) { return fake_now; }
bool plat_usb_power(void) { return fake_usb; }
uint32_t plat_battery_mv(void) { return fake_mv; }
const char *plat_reset_reason(void) { return "power-on"; }
uint32_t plat_chip_id(void) { return fake_chip_id; }
const char *plat_serial(void) { return "000000000000000000000000"; }
uint32_t plat_version(void) { return 0x00010000; }
uint32_t plat_build_time(void) { return 1798000000u; }

/* the app in the fake internal flash */
void plat_app_header(ok_image_header_t *h)
{
    memcpy(h, iflash + (OK_APP_BASE - OK_FLASH_BASE) + OK_HDR_OFFSET, sizeof *h);
}

void plat_stack(uint32_t *now, uint32_t *worst) { *now = 100; *worst = 200; }
void plat_reboot(void) { fake_reboots++; }
void plat_recovery(void) { fake_recoveries++; }
void plat_off(void) { fake_offs++; }
void plat_hang(void) { fake_hangs++; }

void plat_serial_write(const char *s, uint32_t len)
{
    if (len > sizeof out - 1 - out_len)
        len = (uint32_t)sizeof out - 1 - out_len;
    memcpy(out + out_len, s, len);
    out_len += len;
    out[out_len] = 0;
}
void (*fake_breathe)(void); /* what the PC does between two sector writes */
void plat_breathe(void)
{
    if (fake_breathe)
        fake_breathe();
}

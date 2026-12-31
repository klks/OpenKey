/* SPDX-License-Identifier: MIT */
/* The app: one main loop does everything that touches the SPI bus.
 * Built with OK_APP_BAD it never marks itself good and hangs, to exercise the rollback. */
#include <stdbool.h>

#include "app.h"
#include "board.h"
#include "cmd.h"
#include "hw.h"
#include "input.h"
#include "ok_layout.h"
#include "plat.h"
#include "rf_hw.h"
#include "screen.h"
#include "serial_out.h"
#include "settings.h"
#include "system.h"
#include "tusb.h"
#include "ui.h"
#include "usb.h"

#define BAD_HANG_MS 3000u

/* image.py fills in the rest, the asset pack too */
__attribute__((section(".ok_header"), used))
const ok_image_header_t app_header = {
    .magic = OK_HDR_MAGIC, .header_version = OK_HDR_VERSION, .board_id = OK_BOARD_ID};

static void serial_step(void)
{
    bool pending = cmd_busy();

    if (pending) {
        cmd_step();
        if (!cmd_busy())
            return;
    }
    /* one command a round; fewer while an answer is pending */
    for (uint32_t n = 0; n < 128 && cmd_listening() && tud_cdc_available(); n++) {
        uint8_t c = (uint8_t)tud_cdc_read_char();
        bool end = c == '\r' || c == '\n';
        if (end)
            serial_out_retry();
        cmd_byte(c);
        if (end)
            break;
    }
}

int main(void)
{
    uint32_t sampled = 0;

    SCB->VTOR = OK_APP_BASE;
    hw_stack_paint();
    board_init();
    clock_init();
    backup_enable();
    tick_init();
    hw_init();
    rf_hw_init();
    input_init(hw_keys());
    watchdog_feed();
    app_init();
    cmd_init();
    ui_init();
    watchdog_feed();
    usb_start();

    for (;;) {
        if (hw_hung()) {
            for (;;) {
            }
        }
        watchdog_feed(); /* the bootloader starts it for every app; only fed here */
        serial_out_round();
        tud_task();
        serial_step();
        /* the time of the moment for every step: USB and commands take a while */
        if (millis() - sampled >= KEY_SAMPLE_MS) {
            sampled = millis();
            input_sample(millis(), hw_keys());
        } else {
            input_step(millis());
        }
        for (ok_key_t k; input_next(&k);)
            ui_key(k);
#ifdef OK_APP_BAD
        app_step(millis(), false);
        if (millis() > BAD_HANG_MS)
            plat_hang();
#else
        app_step(millis(), ui_works() && tud_inited() && hw_flash_ok());
#endif
        hw_step(millis());
        ui_step(millis());
        hw_backlight(ui_works() ? screen_percent(ui_test_brightness(settings_get(SET_BRIGHTNESS))) : 0);
    }
}

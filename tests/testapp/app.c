/* SPDX-License-Identifier: MIT */
/* Test app: a USB serial port taking lines: info, recovery, reboot, hang.
 * Built with TESTAPP_BAD it never marks itself good and hangs, to exercise the rollback. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "ok_layout.h"
#include "state.h"
#include "system.h"
#include "tusb.h"

#define GOOD_AFTER_MS 2000u /* of running main loop */

__attribute__((section(".ok_header"), used))
static const ok_image_header_t header = {
    .magic = OK_HDR_MAGIC, .header_version = OK_HDR_VERSION, .board_id = OK_BOARD_ID};

static int hung;

void OTG_FS_IRQHandler(void)
{
    tusb_int_handler(0, true);
}

static void reply(const char *s)
{
    tud_cdc_write_str(s);
    tud_cdc_write_flush();
}

static void command(const char *cmd)
{
    char line[96];

    if (!strcmp(cmd, "info")) {
        ok_state_t st = ok_state_read();
        uint32_t v = *(const volatile uint32_t *)&header.version;
        snprintf(line, sizeof line, "testapp %u.%u.%u layout=%d state=%u attempts=%u reset=%08lx\r\n",
                 (unsigned)(v >> 24), (unsigned)((v >> 16) & 0xFF), (unsigned)(v & 0xFFFF),
                 ok_layout_present(), st.state, st.attempts, (unsigned long)RTC->BKP1R);
        reply(line);
    } else if (!strcmp(cmd, "recovery") || !strcmp(cmd, "reboot")) {
        if (cmd[2] == 'c') {
            backup_enable();
            RTC->BKP0R = OK_RECOVERY_REQUEST;
        }
        reply("ok\r\n");
        for (uint32_t t = millis(); millis() - t < 100;)
            tud_task();
        tud_disconnect();
        NVIC_SystemReset();
    } else if (!strcmp(cmd, "hang")) {
        reply("ok\r\n");
        hung = 1;
    } else {
        reply("commands: info recovery reboot hang\r\n");
    }
}

int main(void)
{
    const tusb_rhport_init_t init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
    tud_configure_param_t cfg = {.dwc2 = CFG_TUD_CONFIGURE_DWC2_DEFAULT};
    char cmd[32];
    uint32_t n = 0;
#ifndef TESTAPP_BAD
    int checked = 0;
#endif

    board_init();
    clock_init();
    backup_enable();
    tick_init();
    usb_hw_init();
    cfg.dwc2.vbus_sensing = board_usb_vbus_sense();
    tud_configure(0, TUD_CFGID_DWC2, &cfg);
    tusb_init(0, &init);

    for (;;) {
        if (hung)
            continue; /* no USB, no watchdog feed */
        watchdog_feed(); /* the bootloader starts it for every app */
        tud_task();
        board_poll();
#ifdef TESTAPP_BAD
        if (millis() > GOOD_AFTER_MS)
            hung = 1;
#else
        if (!checked && millis() > GOOD_AFTER_MS) {
            if (ok_state_read().state == OK_STATE_TRIAL)
                ok_state_write(OK_STATE_GOOD, 0);
            checked = 1;
        }
#endif
        while (tud_cdc_available()) {
            char c = (char)tud_cdc_read_char();
            if (c == '\r' || c == '\n') {
                cmd[n] = 0;
                if (n)
                    command(cmd);
                n = 0;
            } else if (n < sizeof cmd - 1) {
                cmd[n++] = c;
            }
        }
    }
}

/* ---- descriptors ---- */

/* pid.codes test ID: for development only */
static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1209,
    .idProduct = 0x0002,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t desc_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, CONFIG_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(0, 0, 0x81, 8, 0x02, 0x82, 64),
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return desc_config;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t desc[32];
    static char serial[25];
    const char *s;
    uint32_t n = 0;

    (void)langid;
    switch (index) {
    case 0:
        desc[1] = 0x0409;
        n = 1;
        break;
    case 1:
    case 2:
    case 3:
        usb_serial(serial);
        s = index == 1 ? "OpenKey" : index == 2 ? "OpenKey test app" : serial;
        while (s[n] && n < 31) {
            desc[1 + n] = (uint8_t)s[n];
            n++;
        }
        break;
    default:
        return NULL;
    }
    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return desc;
}

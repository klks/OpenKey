/* SPDX-License-Identifier: MIT */
#include "recovery.h"

#include <string.h>

#include "board.h"
#include "drive.h"
#include "system.h"
#include "tusb.h"

#define RESTART_DELAY_MS 500u /* lets the host finish its transfer */

static ok_drive_t drive;
static uint32_t done_at;

void OTG_FS_IRQHandler(void)
{
    tusb_int_handler(0, true);
}

void recovery_run(void)
{
    const tusb_rhport_init_t init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
    tud_configure_param_t cfg = {.dwc2 = CFG_TUD_CONFIGURE_DWC2_DEFAULT};

    ok_drive_init(&drive);
    board_show(BOARD_MSG_RECOVERY);
    watchdog_start(WATCHDOG_RECOVERY_RELOAD); /* before TinyUSB: its waits have no limit */
    tick_init();
    usb_hw_init();
    cfg.dwc2.vbus_sensing = board_usb_vbus_sense();
    tud_configure(0, TUD_CFGID_DWC2, &cfg);
    tusb_init(0, &init);

    for (;;) {
        watchdog_feed();
        tud_task();
        board_poll();
        if (drive.done && done_at && millis() - done_at > RESTART_DELAY_MS) {
            tud_disconnect();
            for (uint32_t t = millis(); millis() - t < 100;) {
            }
            NVIC_SystemReset();
        }
    }
}

/* ---- mass storage ---- */

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4])
{
    (void)lun;
    memcpy(vendor, "OpenKey ", 8);
    memcpy(product, "Recovery drive  ", 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    (void)lun;
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size)
{
    (void)lun;
    *count = OK_DRIVE_SECTORS;
    *size = 512;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t len)
{
    (void)lun;
    if (offset)
        return -1;
    for (uint32_t i = 0; i + 512 <= len; i += 512)
        ok_drive_read(&drive, lba + i / 512, (uint8_t *)buffer + i);
    return (int32_t)len;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t len)
{
    (void)lun;
    (void)lba; /* UF2 blocks say themselves where they belong */
    (void)offset;
    for (uint32_t i = 0; i + 512 <= len; i += 512) {
        switch (ok_drive_write(&drive, buffer + i)) {
        case OK_DRIVE_STORED:
            board_show(BOARD_MSG_WRITING);
            break;
        case OK_DRIVE_BAD:
            board_show(BOARD_MSG_BAD_FILE);
            break;
        case OK_DRIVE_DONE:
            board_show(BOARD_MSG_DONE);
            break;
        default:
            break;
        }
    }
    return (int32_t)len;
}

void tud_msc_write10_complete_cb(uint8_t lun)
{
    (void)lun;
    if (drive.done)
        done_at = millis() | 1;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buffer, uint16_t len)
{
    (void)cmd;
    (void)buffer;
    (void)len;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00); /* invalid command */
    return -1;
}

/* ---- descriptors ---- */

/* the vendor number as in the app, app/src/drive/usb.c */
#define USB_VID 0x6300
#define USB_PID 0x1992

static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)

static const uint8_t desc_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CONFIG_LEN, 0, 100),
    TUD_MSC_DESCRIPTOR(0, 0, 0x01, 0x81, 64),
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
        s = index == 1 ? "OpenKey" : index == 2 ? "OpenKey recovery" : serial;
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

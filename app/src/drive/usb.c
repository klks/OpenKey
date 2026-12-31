/* SPDX-License-Identifier: MIT */
#include "usb.h"

#include <string.h>

#include "app.h"
#include "board.h"
#include "sectors.h"
#include "serial_out.h"
#include "plat.h"
#include "system.h"
#include "tusb.h"

void OTG_FS_IRQHandler(void)
{
    tusb_int_handler(0, true);
}

void usb_start(void)
{
    const tusb_rhport_init_t init = {.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
    tud_configure_param_t cfg = {.dwc2 = CFG_TUD_CONFIGURE_DWC2_DEFAULT};

    usb_hw_init();
    cfg.dwc2.vbus_sensing = board_usb_vbus_sense();
    tud_configure(0, TUD_CFGID_DWC2, &cfg);
    tusb_init(0, &init);
}

void plat_breathe(void)
{
    watchdog_feed();
    if (tud_inited())
        tud_task();
}

/* ---- serial port ---- */

static uint32_t port_write(const char *s, uint32_t len)
{
    return tud_cdc_write(s, len);
}

static void port_flush(void)
{
    tud_cdc_write_flush();
}

static void port_task(void)
{
    tud_task();
}

void plat_serial_write(const char *s, uint32_t len)
{
    static const serial_port_t port = {port_write, port_flush, tud_ready, port_task, millis};

    serial_out_write(&port, s, len);
}

void tud_cdc_tx_complete_cb(uint8_t itf)
{
    (void)itf;
    serial_out_taken();
}

/* ---- mass storage ---- */

static void refuse(uint8_t lun)
{
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00); /* medium not present */
    app_medium_refused();
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4])
{
    (void)lun;
    memcpy(vendor, "OpenKey ", 8);
    memcpy(product, "OPENKEY drive   ", 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (!app_medium_present()) {
        refuse(lun);
        return false;
    }
    if (app_medium_changed()) {
        tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00);
        return false;
    }
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size)
{
    (void)lun;
    *count = app_medium_present() ? DRIVE_SECTORS : 0;
    *size = DRIVE_SECTOR_SIZE;
}

/* the buffer holds one sector, so transfers come in whole sectors */
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t len)
{
    if (!app_medium_present() || app_medium_stale()) { /* nothing until the PC knows of the change */
        refuse(lun);
        return -1;
    }
    if (offset || len < DRIVE_SECTOR_SIZE || !drive_read(lba, buffer))
        return -1;
    return DRIVE_SECTOR_SIZE;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t len)
{
    if (!app_medium_present() || app_medium_stale()) {
        refuse(lun);
        return -1;
    }
    if (offset || len < DRIVE_SECTOR_SIZE || !app_usb_write(lba, buffer))
        return -1;
    return DRIVE_SECTOR_SIZE;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buffer, uint16_t len)
{
    (void)buffer;
    (void)len;
    if (cmd[0] == 0x35) /* synchronize cache: nothing is held back */
        return 0;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00); /* invalid command */
    return -1;
}

/* ---- descriptors ---- */

/* the numbers of the original firmware's drive */
#define USB_VID 0x6300
#define USB_PID 0x5200

static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0200,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CONFIG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MSC_DESC_LEN)

/* all four endpoints of the F401: 0, serial notify 1, serial data 2, drive 3 */
static const uint8_t desc_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 3, 0, CONFIG_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(0, 0, 0x81, 8, 0x02, 0x82, 64),
    TUD_MSC_DESCRIPTOR(2, 0, 0x03, 0x83, 64),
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
        s = index == 3 ? plat_serial() : "OpenKey";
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

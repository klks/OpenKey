#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a USB device firmware that enumerates over OTG_FS.

    uv run python tools/make_usb_firmware.py

Writes ``tests/boards/f4discovery/usbdev.{elf,bin}``, run by
``tests/boards/f4discovery/usbdev.yaml`` and
``tests/test_usb.py::TestEnumeration``.

Why this exists as *firmware* rather than as another Python test: none of the
other test images drives OTG_FS, so the tests have no vendor driver to judge
the peripheral against (see ``peripherals/usb.py``). Writing the
device side in C at least makes the emulator answer the register sequence a
driver actually performs, in the order the reference manual prescribes, rather
than the sequence a Python test found convenient.

It does not remove the self-agreement risk, and nothing here pretends
otherwise. What limits that risk is where the two sides get their
expectations: this file follows RM0090's device-mode programming model
(core reset handshake, then DCFG/DCTL, then the RXFLVL loop), and the host in
``peripherals/usb.py`` follows USB 2.0 chapter 9. The descriptors below are
laid out to the spec's tables, so a host that misreads them fails against any
real device too.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from armbuild import available, build  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "tests" / "boards" / "f4discovery"

SOURCE = r"""
#define RCC_BASE      0x40023800UL
#define RCC_AHB2ENR   REG32(RCC_BASE + 0x34)

#define OTG_BASE      0x50000000UL
#define GOTGCTL       REG32(OTG_BASE + 0x000)
#define GAHBCFG       REG32(OTG_BASE + 0x008)
#define GUSBCFG       REG32(OTG_BASE + 0x00c)
#define GRSTCTL       REG32(OTG_BASE + 0x010)
#define GINTSTS       REG32(OTG_BASE + 0x014)
#define GINTMSK       REG32(OTG_BASE + 0x018)
#define GRXSTSP       REG32(OTG_BASE + 0x020)
#define GRXFSIZ       REG32(OTG_BASE + 0x024)
#define DIEPTXF0      REG32(OTG_BASE + 0x028)
#define GCCFG         REG32(OTG_BASE + 0x038)

#define DCFG          REG32(OTG_BASE + 0x800)
#define DCTL          REG32(OTG_BASE + 0x804)
#define DSTS          REG32(OTG_BASE + 0x808)
#define DIEPMSK       REG32(OTG_BASE + 0x810)
#define DOEPMSK       REG32(OTG_BASE + 0x814)
#define DAINTMSK      REG32(OTG_BASE + 0x81c)

#define DIEPCTL(n)    REG32(OTG_BASE + 0x900 + 0x20 * (n))
#define DIEPINT(n)    REG32(OTG_BASE + 0x908 + 0x20 * (n))
#define DIEPTSIZ(n)   REG32(OTG_BASE + 0x910 + 0x20 * (n))
#define DOEPCTL(n)    REG32(OTG_BASE + 0xb00 + 0x20 * (n))
#define DOEPINT(n)    REG32(OTG_BASE + 0xb08 + 0x20 * (n))
#define DOEPTSIZ(n)   REG32(OTG_BASE + 0xb10 + 0x20 * (n))
#define DFIFO(n)      REG32(OTG_BASE + 0x1000 + 0x1000 * (n))

#define GINTSTS_RXFLVL   (1u << 4)
#define GINTSTS_USBRST   (1u << 12)
#define GINTSTS_ENUMDNE  (1u << 13)
#define GINTSTS_OEPINT   (1u << 19)

#define PKTSTS_OUT_DATA        2
#define PKTSTS_OUT_COMPLETE    3
#define PKTSTS_SETUP_COMPLETE  4
#define PKTSTS_SETUP_DATA      6

#define EPCTL_CNAK    (1u << 26)
#define EPCTL_EPENA   (1u << 31)
#define EPCTL_USBAEP  (1u << 15)

/* -------------------------------------------------------------------------
 * Descriptors, laid out to USB 2.0 tables 9-8, 9-10, 9-12 and 9-13. A host
 * that misreads these misreads every real device too.
 * ---------------------------------------------------------------------- */
static const uint8_t device_descriptor[18] = {
    18, 0x01,                   /* bLength, DEVICE */
    0x00, 0x02,                 /* bcdUSB 2.00 */
    0x00, 0x00, 0x00,           /* class/subclass/protocol: per interface */
    64,                         /* bMaxPacketSize0 */
    0x83, 0x04,                 /* idVendor  0x0483, ST */
    0x40, 0x57,                 /* idProduct 0x5740 */
    0x00, 0x02,                 /* bcdDevice 2.00 */
    1, 2, 3,                    /* manufacturer, product, serial strings */
    1,                          /* bNumConfigurations */
};

static const uint8_t config_descriptor[32] = {
    9, 0x02,                    /* bLength, CONFIGURATION */
    32, 0x00,                   /* wTotalLength: this whole block */
    1,                          /* bNumInterfaces */
    1,                          /* bConfigurationValue */
    0,                          /* iConfiguration */
    0x80,                       /* bmAttributes: bus powered */
    50,                         /* bMaxPower: 100 mA */

    9, 0x04,                    /* INTERFACE */
    0, 0, 2,                    /* number, alternate, two endpoints */
    0xFF, 0x00, 0x00,           /* vendor specific */
    0,                          /* iInterface */

    7, 0x05,                    /* ENDPOINT */
    0x81,                       /* IN 1 */
    0x02,                       /* bulk */
    64, 0x00,                   /* wMaxPacketSize */
    0,                          /* bInterval */

    7, 0x05,                    /* ENDPOINT */
    0x01,                       /* OUT 1 */
    0x02, 64, 0x00, 0,
};

/* Language ID descriptor: English (US), USB 2.0 section 9.6.7. */
static const uint8_t string0[4] = { 4, 0x03, 0x09, 0x04 };

static uint32_t setup[2];
static int address_pending = -1;

/* Counters the test reads out of memory, so it can tell "the firmware never
   ran" from "the firmware ran and answered wrongly". */
volatile uint32_t usb_resets, usb_setups, usb_unknown, usb_configured;

static void write_packet(int ep, const uint8_t *data, uint32_t len)
{
    DIEPTSIZ(ep) = (1u << 19) | len;        /* one packet, len bytes */
    DIEPCTL(ep) |= EPCTL_EPENA | EPCTL_CNAK;
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t word = 0;
        for (uint32_t b = 0; b < 4 && i + b < len; b++)
            word |= (uint32_t)data[i + b] << (8 * b);
        DFIFO(ep) = word;
    }
    /* Arm after the data is staged, which is the order the manual gives:
       the endpoint is enabled, then the FIFO is filled. Doing it the other
       way round works on hardware too, so the model must accept both. */
    DIEPCTL(ep) |= EPCTL_EPENA | EPCTL_CNAK;
}

static void send_zlp(void)
{
    DIEPTSIZ(0) = (1u << 19);
    DIEPCTL(0) |= EPCTL_EPENA | EPCTL_CNAK;
}

static void handle_setup(void)
{
    uint8_t  bmRequestType = setup[0] & 0xFF;
    uint8_t  bRequest      = (setup[0] >> 8) & 0xFF;
    uint16_t wValue        = (setup[0] >> 16) & 0xFFFF;
    uint16_t wLength       = (setup[1] >> 16) & 0xFFFF;

    usb_setups++;

    if (bmRequestType == 0x80 && bRequest == 0x06) {      /* GET_DESCRIPTOR */
        uint8_t type = wValue >> 8;
        const uint8_t *data = 0;
        uint32_t len = 0;
        if (type == 0x01)      { data = device_descriptor; len = 18; }
        else if (type == 0x02) { data = config_descriptor; len = 32; }
        else if (type == 0x03) { data = string0;           len = 4;  }
        if (data) {
            if (len > wLength)
                len = wLength;
            write_packet(0, data, len);
            return;
        }
    } else if (bmRequestType == 0x00 && bRequest == 0x05) {  /* SET_ADDRESS */
        /* The address must not take effect until the status stage has been
           acknowledged -- USB 2.0 section 9.4.6. Latch it and apply it when
           the zero-length IN goes out. */
        address_pending = wValue & 0x7F;
        send_zlp();
        return;
    } else if (bmRequestType == 0x00 && bRequest == 0x09) {  /* SET_CONFIG */
        usb_configured = wValue;
        /* Open the two bulk endpoints the configuration declares. */
        DIEPCTL(1) = EPCTL_USBAEP | (1u << 22) | 64;    /* bulk, IN 1 */
        DOEPCTL(1) = EPCTL_USBAEP | (1u << 22) | 64;
        send_zlp();
        return;
    }

    usb_unknown++;
    send_zlp();
}

static void drain_rx(void)
{
    uint32_t status = GRXSTSP;
    uint32_t pktsts = (status >> 17) & 0xF;
    uint32_t bytes  = (status >> 4) & 0x7FF;

    if (pktsts == PKTSTS_SETUP_DATA) {
        setup[0] = DFIFO(0);
        setup[1] = DFIFO(0);
    } else if (bytes) {
        /* Whole packet must be read as words, padding included. */
        for (uint32_t i = 0; i < bytes; i += 4)
            (void)DFIFO(0);
    }

    if (pktsts == PKTSTS_SETUP_COMPLETE)
        handle_setup();
}

static void usb_init(void)
{
    RCC_AHB2ENR |= (1u << 7);              /* OTGFSEN */

    GUSBCFG |= (1u << 30);                 /* FDMOD: force device mode */
    GCCFG   |= (1u << 16) | (1u << 19);    /* PWRDWN, VBUSBSEN */

    /* The handshake every DWC2 driver opens with. Both loops spin forever
       against plain register storage, which is why OTG_FS had a model at all
       before this firmware existed. */
    while (!(GRSTCTL & (1u << 31)))        /* AHBIDL: master idle */
        ;
    GRSTCTL |= 1u;                         /* CSRST */
    while (GRSTCTL & 1u)
        ;

    DCFG |= 3u;                            /* DSPD: full speed */
    GRXFSIZ  = 128;
    DIEPTXF0 = (64u << 16) | 128;

    GINTMSK = GINTSTS_RXFLVL | GINTSTS_USBRST | GINTSTS_ENUMDNE | GINTSTS_OEPINT;
    GAHBCFG |= 1u;                         /* GINTMSK: global interrupt enable */

    DCTL &= ~(1u << 1);                    /* clear SDIS: attach the pull-up */
}

static void usb_poll(void)
{
    uint32_t status = GINTSTS;

    if (status & GINTSTS_USBRST) {
        GINTSTS = GINTSTS_USBRST;
        usb_resets++;
        /* EP0 out, 64-byte packets, ready to receive a SETUP. */
        DOEPTSIZ(0) = (1u << 29) | (1u << 19) | 64;
        DOEPCTL(0) |= EPCTL_EPENA | EPCTL_CNAK;
        DAINTMSK = 1u | (1u << 16);
        DIEPMSK = 1u;
        DOEPMSK = 1u | (1u << 3);
    }
    if (status & GINTSTS_ENUMDNE) {
        GINTSTS = GINTSTS_ENUMDNE;
        DIEPCTL(0) = 0;                    /* 64-byte max packet */
    }
    while (GINTSTS & GINTSTS_RXFLVL)
        drain_rx();
    if (status & GINTSTS_OEPINT) {
        uint32_t pending = DOEPINT(0);
        DOEPINT(0) = pending;
        /* Re-arm EP0 OUT so the next SETUP is accepted. */
        DOEPTSIZ(0) = (1u << 29) | (1u << 19) | 64;
        DOEPCTL(0) |= EPCTL_EPENA | EPCTL_CNAK;
    }
    if (address_pending >= 0 && !(DIEPCTL(0) & EPCTL_EPENA)) {
        DCFG = (DCFG & ~(0x7Fu << 4)) | ((uint32_t)address_pending << 4);
        address_pending = -1;
    }
}

int main(void)
{
    initialise_monitor_handles();
    puts("usb device: bringing up OTG_FS");
    usb_init();
    puts("usb device: attached, polling");

    for (;;)
        usb_poll();
}
"""


def main() -> int:
    if not available():
        print("error: no arm-none-eabi toolchain in compiler/bin", file=sys.stderr)
        return 1
    elf, binary = build(
        SOURCE, OUT_DIR, "usbdev", cpu="cortex-m4", flash="128K", ram="64K"
    )
    for path in (elf, binary):
        print(f"wrote {path} ({path.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

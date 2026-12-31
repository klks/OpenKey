# SPDX-License-Identifier: GPL-3.0-or-later
"""ILI9341-style TFT display controller.

The firmware drives this either over FSMC (one address line doubles as the
command/data select, which is why the address matters) or over SPI with a
separate D/C GPIO pin. Either way the protocol is the same: a command byte,
then parameters, with ``RAMWR`` switching into a pixel stream bounded by the
column and page windows.

Rendering that stream into a framebuffer is what turns an opaque firmware into
a picture of its own UI.

RAMRD (0x2E), THE READ DIRECTION, AND WHERE EACH FACT COMES FROM
----------------------------------------------------------------
Reading GRAM back is how a firmware can screenshot itself on real hardware,
where nothing can look inside a device model. The model below is written from
PUBLISHED controller behaviour, not from the firmware it is used to test --
otherwise a capture would only prove the firmware agrees with itself.

* ``RAMRD`` is **0x2E**, ``RAMWR`` is 0x2C, and the rectangle both walk is the
  one ``CASET`` (0x2A) / ``PASET`` (0x2B) set. ILI9341 datasheet v1.11 command
  table (§8.1); identical numbering in the ST7789V datasheet.
* **The read is 18-bit 6-6-6 even when writes are 16-bit 5-6-5.** ILI9341 §8.8
  ("Data Coloring Coding") and the RAMRD timing figures: the frame memory is
  18 bits deep, a 16-bit write is expanded into it, and a read returns three
  bytes per pixel with each 6-bit component in the HIGH six bits of its byte
  (D[7:2]); D[1:0] are not driven. So the model returns ``component & 0xFC``
  and a host that wants RGB565 back must re-pack.
* **One dummy byte after the command, before the first pixel byte.** ILI9341
  §8.2.2 read timing for the 4-line serial interface.
* **Not every panel answers.** ST7789 in 4-line serial commonly multiplexes
  read data back onto SDA rather than driving a separate SDO, so a board that
  wires MISO to such a panel gets nothing. ``read_supported: false`` models
  that, and it answers a constant rather than plausible pixels.

What is deliberately NOT modelled: the controller's LSB fill rule when it
expands a 5-6-5 write into 18-bit frame memory. Datasheets differ on whether
the spare low bit is zero or a copy of the MSB, and no capture here can depend
on it -- a re-pack that keeps the TOP 5/6/5 bits of each returned byte recovers
the original 5-6-5 exactly under either rule.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import DisplayConfig
from ..framebuffer import Framebuffer
from ..util import parse_pin
from .base import MemDevice, SerialDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

CMD_NOP = 0x00
CMD_SWRESET = 0x01
CMD_RDDID = 0x04
CMD_SLPOUT = 0x11
CMD_INVOFF = 0x20
CMD_INVON = 0x21
CMD_DISPOFF = 0x28
CMD_DISPON = 0x29
CMD_CASET = 0x2A
CMD_PASET = 0x2B
CMD_RAMWR = 0x2C
CMD_RAMRD = 0x2E
CMD_MADCTL = 0x36
CMD_COLMOD = 0x3A
#: Write Memory Continue: more pixels from where RAMWR left off, NOT from the
#: window origin (ILI9341 §8.2.34, ST7789 likewise).
CMD_RAMWRC = 0x3C

#: COLMOD's MCU-interface field (bits 2:0): 16-bit 5-6-5, 18-bit 6-6-6.
COLMOD_16 = 0b101
COLMOD_18 = 0b110

CMD_NAMES = {
    CMD_NOP: "NOP", CMD_SWRESET: "SWRESET", CMD_RDDID: "RDDID",
    CMD_SLPOUT: "SLPOUT", CMD_INVOFF: "INVOFF", CMD_INVON: "INVON",
    CMD_DISPOFF: "DISPOFF", CMD_DISPON: "DISPON", CMD_CASET: "CASET",
    CMD_PASET: "PASET", CMD_RAMWR: "RAMWR", CMD_RAMRD: "RAMRD",
    CMD_MADCTL: "MADCTL", CMD_COLMOD: "COLMOD", CMD_RAMWRC: "RAMWRC",
}

# MADCTL bits: how frame memory is scanned onto the panel.
MADCTL_MY = 0x80    # row address order (vertical mirror)
MADCTL_MX = 0x40    # column address order (horizontal mirror)
MADCTL_MV = 0x20    # row/column exchange (transpose)
MADCTL_ML = 0x10    # vertical refresh order; invisible in a framebuffer
MADCTL_BGR = 0x08   # panel colour filter is B-G-R rather than R-G-B


class DisplayCore:
    """Command interpreter shared by the FSMC and SPI front-ends."""

    def __init__(self, config: DisplayConfig, framebuffer: Framebuffer):
        self.config = config
        self.fb = framebuffer
        self.name = config.name or "display"
        self.replies = {r.cmd: list(r.data) for r in config.replies}

        self.command = CMD_NOP
        self.params: list[int] = []
        self.reply_queue: list[int] = []

        self.x0 = self.y0 = 0
        self.x1 = framebuffer.width - 1
        self.y1 = framebuffer.height - 1
        self.cursor_x = 0
        self.cursor_y = 0
        self.madctl = 0
        self.colmod = 0x55  # 16 bits/pixel
        self.writing_pixels = False
        self._pixel_half: int | None = None
        #: Bytes of an 18-bit pixel received so far (three make one).
        self._pixel_bytes: list[int] = []
        #: Formats already warned about, so an unmodelled one says so once.
        self._warned_formats: set[int] = set()
        self.frames = 0

        # -- the read direction (RAMRD). See the module docstring.
        self.read_supported = bool(config.read_supported)
        self.read_dummy_bytes = int(config.read_dummy_bytes)
        self.reading_pixels = False
        self.read_x = 0
        self.read_y = 0
        #: Bytes already produced and waiting to be clocked out, oldest first.
        self._read_pending: list[int] = []
        #: How many pixels RAMRD has handed back. A count, so a runner can
        #: assert on it instead of inferring success from an empty iteration.
        self.pixels_read = 0

    # -- protocol -----------------------------------------------------------

    def on_command(self, value: int) -> None:
        self.command = value & 0xFF
        self.params.clear()
        self.writing_pixels = self.command in (CMD_RAMWR, CMD_RAMWRC)
        self._pixel_half = None
        self._pixel_bytes = []
        if self.command == CMD_RAMWR:
            # Only RAMWR restarts at the window origin; RAMWRC carries on.
            self.cursor_x, self.cursor_y = self.x0, self.y0
        # RAMRD restarts at the window origin exactly as RAMWR does, and the
        # controller inserts its dummy byte(s) before the first pixel byte.
        self.reading_pixels = self.command == CMD_RAMRD
        self._read_pending = []
        if self.reading_pixels:
            self.read_x, self.read_y = self.x0, self.y0
            self._read_pending = [0x00] * self.read_dummy_bytes
        self.reply_queue = list(self.replies.get(self.command, ()))
        if log.isEnabledFor(5):
            log.log(5, "%s: cmd %s", self.name,
                    CMD_NAMES.get(self.command, f"0x{self.command:02x}"))

    def on_data(self, value: int, bits: int = 8) -> None:
        if self.reading_pixels:
            # SPI is full duplex, so a master reading GRAM still clocks a byte
            # OUT on every pixel byte it clocks in (drivers commonly send
            # 0xFF). Those bytes are not command parameters and appending them
            # would silently re-arm CASET/PASET mid-capture.
            return
        if self.writing_pixels:
            fmt = self.colmod & 0b111
            if fmt != COLMOD_16:
                if fmt == COLMOD_18 and bits == 8:
                    # 18-bit over an 8-bit bus: three bytes per pixel, each
                    # component in the top six bits (ILI9341 §8.8) -- the
                    # same layout RAMRD hands back.
                    self._pixel_bytes.append(value & 0xFC)
                    if len(self._pixel_bytes) == 3:
                        r, g, b = self._pixel_bytes
                        self._pixel_bytes = []
                        self._put_rgb(r | r >> 6, g | g >> 6, b | b >> 6)
                    return
                self._warn_format(fmt, bits)
            if bits == 16:
                self._put_pixel(value & 0xFFFF)
            else:
                # 8-bit bus: two writes make one RGB565 pixel, high byte first.
                if self._pixel_half is None:
                    self._pixel_half = value & 0xFF
                else:
                    self._put_pixel((self._pixel_half << 8) | (value & 0xFF))
                    self._pixel_half = None
            return

        # Command parameters are byte-wide even on a 16-bit bus: the controller
        # latches the low byte and ignores the rest. Only pixel data (handled
        # above) uses the full 16-bit width.
        self.params.append(value & 0xFF)
        self._apply_params()

    def _apply_params(self) -> None:
        p = self.params
        if self.command == CMD_CASET and len(p) >= 4:
            self.x0 = (p[0] << 8) | p[1]
            self.x1 = (p[2] << 8) | p[3]
            p.clear()
            log.log(5, "%s: column window %d..%d", self.name, self.x0, self.x1)
        elif self.command == CMD_PASET and len(p) >= 4:
            self.y0 = (p[0] << 8) | p[1]
            self.y1 = (p[2] << 8) | p[3]
            p.clear()
            log.log(5, "%s: page window %d..%d", self.name, self.y0, self.y1)
        elif self.command == CMD_MADCTL and len(p) >= 1:
            self.madctl = p[0]
            p.clear()
            log.debug(
                "%s: MADCTL=0x%02x (%s)", self.name, self.madctl,
                "landscape" if self.madctl & MADCTL_MV else "portrait",
            )
        elif self.command == CMD_COLMOD and len(p) >= 1:
            self.colmod = p[0]
            p.clear()
        elif self.command == CMD_DISPON:
            log.info("%s: display on", self.name)

    def _map_to_panel(self, x: int, y: int) -> tuple[int, int]:
        """Map a frame-memory address to a panel pixel through MADCTL.

        MADCTL does not move the drawing window -- CASET/RASET stay in memory
        coordinates -- it changes how the controller scans that memory onto the
        glass. So the cursor advances normally and the transform is applied
        here: exchange first, then mirror each axis.

        *** THE READ PATH USES THIS SAME FUNCTION, WHICH IS THE POINT OF IT
        BEING ONE. ***  RAMRD reads the same frame memory RAMWR wrote, so it
        must land on the same pixel; two copies of this transform would drift
        and a capture would come back subtly transposed while every count
        agreed.
        """
        madctl = self.madctl
        if madctl & MADCTL_MV:
            x, y = y, x
        if madctl & MADCTL_MX:
            x = (self.fb.width - 1) - x
        if madctl & MADCTL_MY:
            y = (self.fb.height - 1) - y
        return x, y

    def _put_pixel(self, rgb565: int) -> None:
        x, y = self._map_to_panel(self.cursor_x, self.cursor_y)
        # MADCTL's BGR bit is deliberately not applied.  It describes how the panel's
        # colour filter is wired, and software sets it to match, so the RGB565 it sends
        # reaches the glass as written.  Swapping here would double-correct.
        self.fb.set_pixel_rgb565(x, y, rgb565)
        self._advance()

    def _put_rgb(self, r: int, g: int, b: int) -> None:
        x, y = self._map_to_panel(self.cursor_x, self.cursor_y)
        self.fb.set_pixel(x, y, r, g, b)
        self._advance()

    def _warn_format(self, fmt: int, bits: int) -> None:
        """A pixel format this model does not draw: say so once, and fall
        back to 5-6-5 rather than guessing. It used to be stored and ignored,
        so an 18-bit panel rendered as garbage without a word."""
        key = (fmt << 8) | bits
        if key in self._warned_formats:
            return
        self._warned_formats.add(key)
        log.warning("%s: COLMOD 0x%02x over a %d-bit bus is not modelled; drawing "
                    "as 16-bit 5-6-5, so the picture will be wrong",
                    self.name, self.colmod, bits)

    def _advance(self) -> None:
        self.cursor_x += 1
        if self.cursor_x > self.x1:
            self.cursor_x = self.x0
            self.cursor_y += 1
            if self.cursor_y > self.y1:
                self.cursor_y = self.y0
                self.frames += 1

    # -- the read direction -------------------------------------------------

    def _read_pixel_bytes(self) -> list[int]:
        """Three bytes for the pixel under the read cursor, then advance it.

        18-bit 6-6-6, each component left-aligned in its own byte (D[7:2]) --
        see the module docstring for the datasheet reference. The framebuffer
        holds RGB888 that was itself expanded from RGB565 by bit replication,
        so masking to the top six bits and letting the host keep the top
        5/6/5 recovers the original 5-6-5 word exactly.
        """
        x, y = self._map_to_panel(self.read_x, self.read_y)
        r, g, b = self.fb.get_pixel(x, y)
        self.pixels_read += 1

        self.read_x += 1
        if self.read_x > self.x1:
            self.read_x = self.x0
            self.read_y += 1
            if self.read_y > self.y1:
                self.read_y = self.y0
        return [r & 0xFC, g & 0xFC, b & 0xFC]

    def next_reply(self) -> int:
        if self.reply_queue:
            return self.reply_queue.pop(0)
        if self.reading_pixels:
            if not self.read_supported:
                # A panel that does not drive read data back. Answering a
                # CONSTANT rather than pixels is deliberate: garbage that
                # varies would render as a plausible-looking picture, and the
                # whole reason to model this case is that a capture off such a
                # panel must be obviously wrong rather than subtly wrong.
                return 0xFF
            if not self._read_pending:
                self._read_pending = self._read_pixel_bytes()
            return self._read_pending.pop(0)
        return 0


class FsmcDisplay(MemDevice):
    """Display on the FSMC bus; one address bit selects command vs data."""

    SNAPSHOT_CHILDREN = ("core",)

    def __init__(self, config: DisplayConfig, framebuffer: Framebuffer):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "FSMC display"
        self.core = DisplayCore(config, framebuffer)
        self.cmd_addr_bit = config.cmd_addr_bit

    def read(self, sys: "System", addr: int, size: int = 2) -> int:
        return self.core.next_reply()

    def write(self, sys: "System", addr: int, value: int, size: int = 2) -> None:
        bits = 16 if size >= 2 else 8
        if addr & self.cmd_addr_bit:
            self.core.on_data(value, bits)
        else:
            self.core.on_command(value)

    def finish(self, sys: "System") -> None:
        log.info(
            "%s: %d pixels written, %d full frames, %d pixels read back",
            self.name, self.core.fb.pixels_written, self.core.frames,
            self.core.pixels_read,
        )


class SpiDisplay(SerialDevice):
    """Display on SPI; a GPIO pin selects command (low) vs data (high)."""

    #: The command interpreter holds the real state -- current command, the
    #: drawing window, the cursor -- so a snapshot has to reach into it.
    SNAPSHOT_CHILDREN = ("core",)

    def __init__(self, config: DisplayConfig, framebuffer: Framebuffer, gpio_bus):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "SPI display"
        self.core = DisplayCore(config, framebuffer)
        self.data_mode = False
        if config.dc_pin:
            port, pin = parse_pin(config.dc_pin)
            gpio_bus.add_write_callback(port, pin, self._on_dc)

    def _on_dc(self, sys: "System", level: bool) -> None:
        self.data_mode = level

    def xfer(self, sys: "System", value: int) -> int:
        if self.data_mode:
            self.core.on_data(value, 8)
            return self.core.next_reply()
        self.core.on_command(value)
        # *** A CONTROLLER CANNOT ANSWER A COMMAND IN THE SAME BYTE IT IS
        # STILL BEING TOLD. ***  SPI is full duplex, so something comes back
        # on MOSI's own clocks, but it is not this command's answer: the
        # ILI9341's dummy clock and the first data byte both follow the
        # command byte.
        #
        # This cost a real defect.  Consuming a reply here ate the dummy byte
        # of a RAMRD, so every pixel the firmware read was assembled from the
        # tail of one pixel and the head of the next - and the capture still
        # compared BYTE-IDENTICAL over its first 2,048 bytes, because that
        # part of the screen is a solid background and a one-pixel shift in a
        # uniform region is invisible.  Only the whole-screen checksum saw it.
        return 0x00

    def finish(self, sys: "System") -> None:
        log.info(
            "%s: %d pixels written, %d full frames, %d pixels read back",
            self.name, self.core.fb.pixels_written, self.core.frames,
            self.core.pixels_read,
        )


def build_display(config: DisplayConfig, framebuffers, gpio_bus):
    fb = framebuffers.require(config.framebuffer)
    if config.peripheral.upper().startswith("FSMC") or config.peripheral.upper().startswith("FMC"):
        return FsmcDisplay(config, fb)
    return SpiDisplay(config, fb, gpio_bus)

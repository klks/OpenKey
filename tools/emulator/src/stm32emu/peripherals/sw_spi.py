# SPDX-License-Identifier: GPL-3.0-or-later
"""Software (bit-banged) SPI.

Not a real peripheral: firmware sometimes drives SPI by toggling GPIO pins
directly, so there is no SPI register block to hook. Instead this watches the
configured CS/CLK/MOSI pins, reassembles the bit stream into bytes on the
active clock edge, and presents them to an attached device as if a hardware SPI
controller had clocked them out.

Declared in config::

    peripherals:
      software_spi:
        - name: SW_SPI_LCD
          cs: PA15
          clk: PC7
          mosi: PG3
          miso: PC6
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import SoftwareSpiConfig
from ..devices.base import SerialDevice
from ..util import parse_pin

if TYPE_CHECKING:
    from ..system import System
    from .gpio import GpioBus

log = logging.getLogger(__name__)


class SoftwareSpi:
    """Reassembles a bit-banged SPI stream into bytes."""

    def __init__(self, config: SoftwareSpiConfig, bus: "GpioBus", device: SerialDevice | None):
        self.name = config.name
        self.config = config
        self.device = device
        self.bits = config.bits

        self.selected = False
        self.clk = False
        self.mosi = False
        self.tx_bits = 0
        self.tx_count = 0
        self.rx_shift = 0
        #: Shift edges seen in the current frame: which MISO bit is on the
        #: wire. See on_miso.
        self.shift_count = 0
        #: The byte the device drives during the current frame, fetched the
        #: first time firmware looks at MISO in it.
        self.out: int | None = None
        #: Mode 0/2: the shift edge right after a frame's last sample is the
        #: *next* frame's first bit being presented, not its second.
        self._frame_just_ended = False
        self.bytes_transferred = 0

        cs_port, cs_pin = parse_pin(config.cs)
        clk_port, clk_pin = parse_pin(config.clk)
        bus.add_write_callback(cs_port, cs_pin, self.on_cs)
        bus.add_write_callback(clk_port, clk_pin, self.on_clk)

        if config.mosi:
            port, pin = parse_pin(config.mosi)
            bus.add_write_callback(port, pin, self.on_mosi)
        if config.miso:
            port, pin = parse_pin(config.miso)
            bus.add_read_callback(port, pin, self.on_miso)

    # -- pin events ---------------------------------------------------------

    def on_cs(self, sys: "System", level: bool) -> None:
        # Chip select is active low.
        selected = not level
        if selected == self.selected:
            return
        self.selected = selected
        self.tx_bits = 0
        self.tx_count = 0
        self.shift_count = 0
        self.out = None
        self._frame_just_ended = False
        log.log(5, "%s CS %s", self.name, "asserted" if selected else "released")
        if self.device is not None:
            self.device.chip_select(sys, selected)

    def on_mosi(self, sys: "System", level: bool) -> None:
        self.mosi = level

    def on_clk(self, sys: "System", level: bool) -> None:
        if not self.selected:
            self.clk = level
            return
        previous, self.clk = self.clk, level
        # Sample on the edge selected by CPOL/CPHA; the other edge shifts.
        sampling_edge = (not self.config.cpol) ^ self.config.cpha
        rising = level and not previous
        falling = previous and not level
        if not (rising or falling):
            return
        if not (rising if sampling_edge else falling):
            if self._frame_just_ended and not self.config.cpha:
                # Mode 0/2: this shift edge ends the last bit of the frame
                # just sampled and presents the first bit of the next one.
                self._frame_just_ended = False
                self.out = None
                self.shift_count = 0
            else:
                self.shift_count += 1
            return
        self._frame_just_ended = False

        self.tx_bits = ((self.tx_bits << 1) | int(self.mosi)) & 0xFFFF
        self.tx_count += 1
        if self.tx_count < self.bits:
            return

        value = self.tx_bits & ((1 << self.bits) - 1)
        self.tx_bits = 0
        self.tx_count = 0
        self.bytes_transferred += 1
        if self.out is None:
            self._fetch_out(sys)        # nobody looked at MISO this frame
        if self.device is not None:
            self.rx_shift = self.device.xfer(sys, value)
        else:
            log.log(5, "%s -> 0x%02x (no device)", self.name, value)
        if self.config.cpha:
            self.out = None
            self.shift_count = 0
        else:
            # Mode 0/2: the last bit stays on MISO until the next shift edge
            # -- firmware reads it after this, the frame's final sampling
            # edge. Moving on here made every byte's LSB the next one's MSB.
            self._frame_just_ended = True

    def _fetch_out(self, sys: "System") -> None:
        """The byte the device drives during this frame.

        On a real bus the reply to frame k is on MISO *while* frame k is
        clocked, before the device has the whole of MOSI -- so it can only
        depend on earlier bytes, which is true of every device here. Such a
        device says what it will drive through `next_miso`. One that cannot
        falls back to its previous reply, which is one frame late.
        """
        out = None
        if self.device is not None:
            out = self.device.next_miso(sys)
        self.out = (self.rx_shift if out is None else out) & ((1 << self.bits) - 1)

    def on_miso(self, sys: "System") -> bool:
        """MISO level: the current bit of the device's reply, MSB first.

        This used to be the top bit of the *previous* reply on every clock,
        never shifted -- a JEDEC ID read back as `01 ff fe 00`.
        """
        if self.out is None:
            self._fetch_out(sys)
        index = self.shift_count - (1 if self.config.cpha else 0)
        index = min(max(index, 0), self.bits - 1)
        return bool((self.out >> (self.bits - 1 - index)) & 1)


def build_software_spi(config, gpio_bus, devices) -> list[SoftwareSpi]:
    """Instantiate every software-SPI bus declared in config."""
    out = []
    for entry in config.peripherals.software_spi:
        device = devices.find_serial(entry.name)
        if device is not None:
            log.info("%s <- %s", entry.name, device.connect(entry.name))
        else:
            log.warning("software SPI %s has no device attached", entry.name)
        out.append(SoftwareSpi(entry, gpio_bus, device))
    return out

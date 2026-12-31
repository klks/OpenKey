# SPDX-License-Identifier: GPL-3.0-or-later
"""I2C EEPROM (24Cxx family).

Boards use these to persist settings -- language, sound on/off, calibration.
Firmware that reads garbage here often takes a first-boot or error path, so
having a plausible (or dumped) image matters for reaching interesting code.
"""

from __future__ import annotations

import logging
from pathlib import Path
from typing import TYPE_CHECKING

from ..config import I2cEepromConfig
from .base import SerialDevice

if TYPE_CHECKING:
    from ..config import PathResolver
    from ..system import System

log = logging.getLogger(__name__)


class I2cEeprom(SerialDevice):
    def __init__(self, config: I2cEepromConfig, paths: "PathResolver"):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or f"24C EEPROM @0x{config.address:02x}"
        self.address = config.address
        self.size = config.size
        self.addr_bytes = config.addr_bytes
        self.page_size = config.page_size
        #: Device addresses answered: one, or one per 256-byte block for a
        #: 24C04/08/16, whose block bits ride in the device address.
        self.blocks = max(1, self.size // 256) if self.addr_bytes == 1 else 1
        self.path: Path | None = None

        self.data = bytearray(b"\xff" * self.size)
        if config.file:
            path = paths.resolve(config.file)
            self.path = path
            if path.is_file():
                content = path.read_bytes()[: self.size]
                self.data[: len(content)] = content
                log.info("%s: loaded %d bytes from %s", self.name, len(content), path.name)

        self.selected = False
        self.dirty = False
        self._reset()

    def _reset(self) -> None:
        self.reading = False
        self.addressed = False
        self.pointer = 0
        self._addr_bytes_left = 0

    def chip_select(self, sys: "System", selected: bool) -> None:
        self.selected = selected
        if not selected:
            self.addressed = False
            self._addr_bytes_left = 0

    def xfer(self, sys: "System", value: int) -> int:
        value &= 0xFF

        if not self.addressed:
            # First byte after START is the device address + R/W bit.
            device = value >> 1
            block = device - self.address
            if not 0 <= block < self.blocks:
                return 0xFF
            self.addressed = True
            self.reading = bool(value & 1)
            if not self.reading:
                self._addr_bytes_left = self.addr_bytes
                # Latch the word address from scratch, as the part does --
                # starting from the block bits a 24C04/08/16 carries in the
                # device address, which the word byte is shifted in below.
                # (Those parts answered only their first 256 bytes, and
                # writes to 0x51+ vanished without a NACK.)
                self.pointer = block
            return 0xFF

        if self._addr_bytes_left:
            self.pointer = ((self.pointer << 8) | value) % self.size
            self._addr_bytes_left -= 1
            if self._addr_bytes_left == 0:
                log.log(5, "%s: pointer set to 0x%04x", self.name, self.pointer)
            return 0xFF

        if self.reading:
            byte = self.data[self.pointer]
            self.pointer = (self.pointer + 1) % self.size
            return byte

        self.data[self.pointer] = value
        self.dirty = True
        page = self.page_size
        if page:
            # A page write wraps within its page, as the part does: firmware
            # that runs across a page boundary overwrites the page's start.
            base = self.pointer - self.pointer % page
            self.pointer = base + (self.pointer + 1) % page
        else:
            self.pointer = (self.pointer + 1) % self.size
        return 0xFF

    def acks_address(self, sys: "System", address: int) -> bool:
        return self.addressed

    def rx_pending(self, sys: "System") -> bool:
        return self.addressed and self.reading

    def rx_byte(self, sys: "System") -> int:
        return self.xfer(sys, 0xFF)

    def finish(self, sys: "System") -> None:
        if self.config.writeback and self.dirty and self.path is not None:
            self.path.write_bytes(bytes(self.data))
            log.info("%s: wrote contents back to %s", self.name, self.path)

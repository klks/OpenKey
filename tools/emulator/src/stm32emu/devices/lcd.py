# SPDX-License-Identifier: GPL-3.0-or-later
"""Monochrome/greyscale panel driver reached over a bit-banged bus.

Stands in for the FPGA or panel controller that a mask/print head hangs off:
it consumes a raw pixel stream and paints it into a framebuffer, so you can
see what the firmware intended to display even when the real target is an
LCD panel rather than a UI screen.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import LcdConfig
from ..framebuffer import Framebuffer
from .base import SerialDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Lcd(SerialDevice):
    def __init__(self, config: LcdConfig, framebuffer: Framebuffer):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "LCD panel"
        self.fb = framebuffer
        self.x = 0
        self.y = 0
        self.bytes_received = 0

    def chip_select(self, sys: "System", selected: bool) -> None:
        if selected:
            self.x = 0
            self.y = 0

    def xfer(self, sys: "System", value: int) -> int:
        self.bytes_received += 1
        # Interpret each byte as a greyscale level for one pixel.
        self.fb.set_pixel_gray(self.x, self.y, value & 0xFF)
        self.x += 1
        if self.x >= self.fb.width:
            self.x = 0
            self.y += 1
            if self.y >= self.fb.height:
                self.y = 0
        return 0x00

    def finish(self, sys: "System") -> None:
        if self.bytes_received:
            log.info("%s: %d bytes of pixel data", self.name, self.bytes_received)

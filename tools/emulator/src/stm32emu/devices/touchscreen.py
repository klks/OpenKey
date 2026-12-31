# SPDX-License-Identifier: GPL-3.0-or-later
"""ADS7846 / XPT2046 resistive touch controller.

The firmware clocks a control byte selecting a channel (X, Y or the two
pressure measurements) and reads back a 12- or 8-bit result. Mouse position in
the framebuffer window becomes the touch coordinate, so the emulated UI is
actually clickable.

Many designs also route a dedicated PENIRQ pin to the MCU and ignore the panel
entirely until it asserts, so driving that pin is not optional.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import TouchscreenConfig
from ..framebuffer import Framebuffer
from ..util import parse_pin
from .base import SerialDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

# Control byte: S A2 A1 A0 MODE SER/DFR PD1 PD0
CHANNEL_Y = 0b001
CHANNEL_Z1 = 0b011
CHANNEL_Z2 = 0b100
CHANNEL_X = 0b101

CHANNEL_NAMES = {
    CHANNEL_X: "X", CHANNEL_Y: "Y", CHANNEL_Z1: "Z1", CHANNEL_Z2: "Z2",
}

#: Full-scale ADC reading.
ADC_MAX = 4095


class Touchscreen(SerialDevice):
    def __init__(self, config: TouchscreenConfig, framebuffer: Framebuffer, gpio_bus):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "touchscreen"
        self.fb = framebuffer
        self.gpio_bus = gpio_bus

        self.pending: list[int] = []
        self.last_channel: int | None = None
        self.eight_bit = False
        self.touches = 0
        self._was_touched = False

        self.irq_pin = None
        if config.irq_pin:
            self.irq_pin = parse_pin(config.irq_pin)
            # PENIRQ idles high and goes low while the panel is touched.
            gpio_bus.add_read_callback(*self.irq_pin, self._read_irq_pin)

    # -- input --------------------------------------------------------------

    def _touch_position(self) -> tuple[int, int] | None:
        return self.fb.touch

    def _read_irq_pin(self, sys: "System") -> bool:
        return self._touch_position() is None  # active low

    def poll(self, sys: "System") -> None:
        """Called from the emulator pump so PENIRQ edges reach EXTI."""
        touched = self._touch_position() is not None
        if touched == self._was_touched:
            return
        self._was_touched = touched
        if touched:
            self.touches += 1
            log.debug("%s: touch at %s", self.name, self._touch_position())
        if self.irq_pin is not None:
            self.gpio_bus.set_input(sys, self.irq_pin[0], self.irq_pin[1], not touched)

    # -- measurement --------------------------------------------------------

    def _measure(self, channel: int) -> int:
        pos = self._touch_position()
        if pos is None:
            # Not touched: X/Y read as rails, pressure reads as no contact.
            return 0 if channel in (CHANNEL_Z1,) else ADC_MAX if channel == CHANNEL_Z2 else 0

        x, y = pos
        scale = max(1, self.config.scale_down)
        x *= scale
        y *= scale

        if self.config.swap_x_y:
            x, y = y, x
        width = self.fb.height if self.config.swap_x_y else self.fb.width
        height = self.fb.width if self.config.swap_x_y else self.fb.height
        if self.config.flip_x:
            x = width - 1 - x
        if self.config.flip_y:
            y = height - 1 - y

        if channel == CHANNEL_X:
            return int(x * ADC_MAX / max(1, width - 1)) & ADC_MAX
        if channel == CHANNEL_Y:
            return int(y * ADC_MAX / max(1, height - 1)) & ADC_MAX
        if channel == CHANNEL_Z1:
            return ADC_MAX // 8  # some pressure
        if channel == CHANNEL_Z2:
            return ADC_MAX // 2
        return 0

    def next_miso(self, sys: "System") -> int | None:
        return self.pending[0] if self.pending else 0x00

    def xfer(self, sys: "System", value: int) -> int:
        value &= 0xFF

        if value & 0x80:  # start bit: this is a control byte
            # Overlapped ("15-clock") conversion: the next control byte is
            # sent during the previous result's low byte, so that byte is on
            # the wire now and must not be lost to the restart. XPT2046
            # drivers doing `transfer16(0xC1)` read 1696 for 1713 without it.
            out = self.pending.pop(0) if self.pending else 0x00
            channel = (value >> 4) & 0x7
            self.eight_bit = bool(value & 0x08)
            reading = self._measure(channel)
            self.last_channel = channel
            if self.eight_bit:
                reading >>= 4
                self.pending = [reading & 0xFF, 0x00]
            else:
                # 12-bit result, left-aligned across two bytes.
                shifted = (reading << 3) & 0xFFFF
                self.pending = [(shifted >> 8) & 0xFF, shifted & 0xFF]
            log.log(
                5, "%s: measure %s -> %d",
                self.name, CHANNEL_NAMES.get(channel, channel), reading,
            )
            return out

        if self.pending:
            return self.pending.pop(0)
        return 0x00

    def chip_select(self, sys: "System", selected: bool) -> None:
        if not selected:
            self.pending.clear()

    def finish(self, sys: "System") -> None:
        if self.touches:
            log.info("%s: %d touch events", self.name, self.touches)

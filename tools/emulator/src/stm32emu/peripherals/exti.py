# SPDX-License-Identifier: GPL-3.0-or-later
"""External interrupt controller, plus the pin-mux peripheral that feeds it.

EXTI itself has the same register layout on F1 and F4, and the line-to-IRQ
mapping is identical. What differs is which peripheral selects the source port
for lines 0..15: AFIO on F1, SYSCFG on F4 -- both through an EXTICR[4] array
with the same format, so one implementation covers both.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from .base import Peripheral
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


def line_to_irq(line: int) -> int | None:
    """EXTI line -> NVIC IRQ number (same on F1 and F4)."""
    if 0 <= line <= 4:
        return 6 + line  # EXTI0..EXTI4 -> IRQ6..IRQ10
    if 5 <= line <= 9:
        return 23  # EXTI9_5
    if 10 <= line <= 15:
        return 40  # EXTI15_10
    # PVD, RTC alarm, USB/OTG_FS wakeup, ETH wakeup, OTG_HS wakeup, tamper,
    # RTC wakeup. 19 and 20 exist on F4 (and 19 on the F107's Ethernet).
    return {16: 1, 17: 41, 18: 42, 19: 62, 20: 76, 21: 2, 22: 3}.get(line)


#: Every EXTI line, grouped by the NVIC vector it raises.
LINES_BY_IRQ: dict[int, int] = {}
for _line in range(23):
    _irq = line_to_irq(_line)
    if _irq is not None:
        LINES_BY_IRQ[_irq] = LINES_BY_IRQ.get(_irq, 0) | (1 << _line)


class ExtiCr(Peripheral):
    """AFIO (F1) / SYSCFG (F4): selects the GPIO port driving each EXTI line."""

    def __init__(self, name, base, size, svd=None, exticr_offset: int = 0x08):
        super().__init__(name, base, size, svd)
        self.exticr_offset = exticr_offset
        self.exticr = [0, 0, 0, 0]
        self.regs: dict[int, int] = {}

    def source_port(self, line: int) -> int:
        """Which GPIO port (0=A) currently drives EXTI line 0..15."""
        if not 0 <= line < 16:
            return 0
        return (self.exticr[line // 4] >> ((line % 4) * 4)) & 0xF

    def _is_exticr(self, offset: int) -> int | None:
        idx = (offset - self.exticr_offset) // 4
        if 0 <= idx < 4 and offset >= self.exticr_offset and (offset - self.exticr_offset) % 4 == 0:
            return idx
        return None

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        idx = self._is_exticr(offset)
        if idx is not None:
            return self.exticr[idx]
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        idx = self._is_exticr(offset)
        if idx is not None:
            old = self.exticr[idx]
            self.exticr[idx] = value & 0xFFFF
            if log.isEnabledFor(logging.DEBUG) and old != self.exticr[idx]:
                for slot in range(4):
                    line = idx * 4 + slot
                    port = (value >> (slot * 4)) & 0xF
                    if ((old >> (slot * 4)) & 0xF) != port:
                        log.debug(
                            "EXTI%d source -> P%s%d", line, chr(ord("A") + port), line
                        )
            return
        self.regs[offset] = value


class Exti(Peripheral):
    """External interrupt/event controller."""

    OFF_IMR = 0x00
    OFF_EMR = 0x04
    OFF_RTSR = 0x08
    OFF_FTSR = 0x0C
    OFF_SWIER = 0x10
    OFF_PR = 0x14

    W1C_OFFSETS = frozenset({OFF_PR})

    def __init__(self, name, base, size, nvic, gpio_bus, cr: ExtiCr | None, svd=None):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.cr = cr
        self.imr = 0
        self.emr = 0
        self.rtsr = 0
        self.ftsr = 0
        self.pr = 0
        #: SWIER bits read back set until the matching PR bit is cleared.
        self.swier = 0
        gpio_bus.add_listener(self.on_pin_change)
        # EXTI holds each vector's line up while PR & IMR has a bit in its
        # group -- a level, which is what makes a shared EXTI9_5 handler that
        # services one line re-enter for the other.
        for irq, lines in LINES_BY_IRQ.items():
            nvic.add_level_source(
                EXC_IRQ0 + irq, lambda sys, _lines=lines: bool(self.pr & self.imr & _lines))

    def _update_irqs(self) -> None:
        asserted = self.pr & self.imr
        if not asserted:
            return
        for irq, lines in LINES_BY_IRQ.items():
            if asserted & lines:
                self.nvic.pend(EXC_IRQ0 + irq)

    # -- pin plumbing -------------------------------------------------------

    def on_pin_change(self, sys: "System", port: int, pin: int, level: bool) -> None:
        """A GPIO pin changed: fire EXTI if this port is the selected source
        and the relevant edge is enabled."""
        if self.cr is not None and self.cr.source_port(pin) != port:
            return
        self.trigger(sys, pin, rising=level)

    def trigger(self, sys: "System", line: int, rising: bool) -> None:
        edge_enabled = (self.rtsr if rising else self.ftsr) & (1 << line)
        if not edge_enabled:
            return
        self.pr |= 1 << line
        if self.imr & (1 << line):
            log.log(5, "EXTI%d %s edge -> IRQ%s", line, "rising" if rising else "falling",
                    line_to_irq(line))
            self._update_irqs()

    # -- registers ----------------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        return {
            self.OFF_IMR: self.imr,
            self.OFF_EMR: self.emr,
            self.OFF_RTSR: self.rtsr,
            self.OFF_FTSR: self.ftsr,
            self.OFF_SWIER: self.swier,
            self.OFF_PR: self.pr,
        }.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_IMR:
            # Unmasking a line whose PR is already set raises it now.
            self.imr = value
            self._update_irqs()
        elif offset == self.OFF_EMR:
            self.emr = value
        elif offset == self.OFF_RTSR:
            self.rtsr = value
        elif offset == self.OFF_FTSR:
            self.ftsr = value
        elif offset == self.OFF_SWIER:
            # RM0008/RM0090: a 0->1 write sets PR only for a line enabled in
            # IMR, and the bit reads back set until PR is cleared.
            rising = value & ~self.swier & self.imr & 0x7F_FFFF
            self.swier |= rising
            self.pr |= rising
            self._update_irqs()
        elif offset == self.OFF_PR:
            self.pr &= ~value  # write 1 to clear
            self.swier &= ~value


def build_exti_cr(ctx) -> Peripheral | None:
    if ctx.family == "f1" and ctx.name == "AFIO":
        return ExtiCr(ctx.name, ctx.base, max(ctx.size, 0x20), ctx.svd, exticr_offset=0x08)
    if ctx.family != "f1" and ctx.name == "SYSCFG":
        return ExtiCr(ctx.name, ctx.base, max(ctx.size, 0x20), ctx.svd, exticr_offset=0x08)
    return None


def build_exti(ctx) -> Peripheral | None:
    if ctx.name != "EXTI":
        return None
    return Exti(
        ctx.name,
        ctx.base,
        max(ctx.size, 0x18),
        ctx.machine.nvic,
        ctx.gpio,
        ctx.machine.exti_cr,
        ctx.svd,
    )

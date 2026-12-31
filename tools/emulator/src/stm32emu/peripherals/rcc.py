# SPDX-License-Identifier: GPL-3.0-or-later
"""Reset and Clock Control.

Firmware spins waiting for oscillators and PLLs to lock, so the essential job
here is to make every "ready" bit follow its "enable" bit immediately. The
second job is diagnostic: peripheral clock-enable registers are decoded via the
SVD field names, so a trace shows *which* peripherals firmware brought up --
usually the fastest way to orient yourself in an unknown binary.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from .base import Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class RccBase(Peripheral):
    """Shared clock-control behaviour."""

    #: (enable_bit, ready_bit) pairs in CR that must track each other.
    CR_READY_PAIRS: tuple[tuple[int, int], ...] = ()
    #: Offsets of CR, CFGR, BDCR, CSR.
    OFF_CR = 0x00
    OFF_CFGR = 0x04
    OFF_BDCR = 0x20
    OFF_CSR = 0x24
    #: Bit positions of SW / SWS in CFGR.
    SW_SHIFT = 0
    SWS_SHIFT = 2
    SW_WIDTH = 2
    #: Offsets whose bits are peripheral clock enables, for tracing.
    ENABLE_REGS: dict[int, str] = {}

    #: RCC_CSR reset-cause flags, bits 31..25, and RMVF (bit 24) clears them.
    RMVF = 1 << 24
    PINRSTF = 1 << 26
    PORRSTF = 1 << 27
    SFTRSTF = 1 << 28
    RESET_FLAGS = 0xFE00_0000
    #: What a cold start leaves in CSR (per family, overridden below).
    POWER_ON_FLAGS = PORRSTF | PINRSTF

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        # Every register starts at its documented reset value -- PLLCFGR is
        # 0x24003010 on F4, not 0 -- so firmware that read-modify-writes a
        # clock register from reset keeps the bits it does not touch. They
        # used to start at 0.
        if svd is not None:
            for off, reg in svd.registers.items():
                if reg.reset_value:
                    self.regs[off] = reg.reset_value
        self.regs[self.OFF_CR] = 0x0000_0083  # HSION | HSIRDY set out of reset
        # And the reset cause: a power-on reset, so firmware that asks why it
        # started (a bootloader deciding whether to stay) gets an answer.
        self.regs[self.OFF_CSR] = (self.regs.get(self.OFF_CSR, 0) & ~self.RESET_FLAGS) \
            | self.POWER_ON_FLAGS
        self._clock_names: dict[int, dict[int, str]] = {}
        if svd is not None:
            for off in self.ENABLE_REGS:
                reg = svd.registers.get(off)
                if reg is not None:
                    self._clock_names[off] = {f.bit_offset: f.name for f in reg.fields}

    # -- helpers ------------------------------------------------------------

    def _apply_ready_bits(self, value: int) -> int:
        """Mirror each enable bit into its ready bit, so PLL/oscillator waits
        complete on the next poll."""
        for enable, ready in self.CR_READY_PAIRS:
            if value & (1 << enable):
                value |= 1 << ready
            else:
                value &= ~(1 << ready)
        return value & 0xFFFF_FFFF

    def _trace_enables(self, offset: int, old: int, new: int) -> None:
        if not log.isEnabledFor(logging.DEBUG):
            return
        changed = (old ^ new) & 0xFFFF_FFFF
        if not changed:
            return
        names = self._clock_names.get(offset, {})
        reg_name = self.ENABLE_REGS.get(offset, f"0x{offset:02x}")
        on, off_ = [], []
        while changed:
            bit = (changed & -changed).bit_length() - 1
            changed &= changed - 1
            label = names.get(bit, f"bit{bit}")
            (on if new & (1 << bit) else off_).append(label)
        parts = []
        if on:
            parts.append("enabled " + ", ".join(on))
        if off_:
            parts.append("disabled " + ", ".join(off_))
        log.debug("%s clocks: %s", reg_name, "; ".join(parts))

    def reset_flags(self) -> int:
        return self.regs.get(self.OFF_CSR, 0) & self.RESET_FLAGS

    def set_reset_flags(self, flags: int) -> None:
        csr = self.regs.get(self.OFF_CSR, 0)
        self.regs[self.OFF_CSR] = (csr & ~self.RESET_FLAGS) | (flags & self.RESET_FLAGS)

    # -- access -------------------------------------------------------------

    def poll_safe(self, offset: int) -> bool:
        return True             # plain storage

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR:
            self.regs[offset] = self._apply_ready_bits(value)
            return

        if offset == self.OFF_CFGR:
            # SWS (clock switch status) mirrors SW: the switch always succeeds.
            mask = (1 << self.SW_WIDTH) - 1
            sw = (value >> self.SW_SHIFT) & mask
            value = (value & ~(mask << self.SWS_SHIFT)) | (sw << self.SWS_SHIFT)
            old = self.regs.get(offset, 0)
            if log.isEnabledFor(logging.DEBUG) and ((old >> self.SW_SHIFT) & mask) != sw:
                log.debug("system clock source -> %s", self.SW_NAMES.get(sw, sw))
            self.regs[offset] = value
            return

        if offset == self.OFF_BDCR:
            # LSEON -> LSERDY
            if value & 1:
                value |= 1 << 1
            else:
                value &= ~(1 << 1)
            self.regs[offset] = value
            return

        if offset == self.OFF_CSR:
            # LSION -> LSIRDY
            if value & 1:
                value |= 1 << 1
            else:
                value &= ~(1 << 1)
            # The reset flags are read-only; writing RMVF (itself not stored)
            # is the only way to clear them.
            flags = 0 if value & self.RMVF else self.reset_flags()
            self.regs[offset] = (value & ~(self.RESET_FLAGS | self.RMVF)) | flags
            return

        if offset in self.ENABLE_REGS:
            self._trace_enables(offset, self.regs.get(offset, 0), value)

        self.regs[offset] = value

    SW_NAMES: dict[int, str] = {}


class RccF1(RccBase):
    """STM32F1 RCC."""

    # HSI, HSE, PLL, and the connectivity line's PLL2/PLL3 (F105/F107 only;
    # reserved on the rest, so harmless there). CMSIS SetSysClockTo72 for
    # STM32F10X_CL spins on PLL2RDY before anything else.
    CR_READY_PAIRS = ((0, 1), (16, 17), (24, 25), (26, 27), (28, 29))
    OFF_CR = 0x00
    OFF_CFGR = 0x04
    OFF_BDCR = 0x20
    OFF_CSR = 0x24
    SW_NAMES = {0: "HSI", 1: "HSE", 2: "PLL"}
    ENABLE_REGS = {0x14: "AHBENR", 0x18: "APB2ENR", 0x1C: "APB1ENR"}


class RccF4(RccBase):
    """STM32F4 RCC."""

    # HSI, HSE, PLL, PLLI2S, PLLSAI
    CR_READY_PAIRS = ((0, 1), (16, 17), (24, 25), (26, 27), (28, 29))
    #: RM0090: CSR resets to 0x0E000000 -- BORRSTF as well as POR and pin.
    POWER_ON_FLAGS = (1 << 25) | (1 << 26) | (1 << 27)
    OFF_CR = 0x00
    OFF_CFGR = 0x08
    OFF_BDCR = 0x70
    OFF_CSR = 0x74
    SW_NAMES = {0: "HSI", 1: "HSE", 2: "PLL", 3: "PLL-R"}
    ENABLE_REGS = {
        0x30: "AHB1ENR",
        0x34: "AHB2ENR",
        0x38: "AHB3ENR",
        0x40: "APB1ENR",
        0x44: "APB2ENR",
    }

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        # PWR domain: firmware polls PWR_CSR.VOSRDY, handled in misc.Pwr.
        self.regs[0x00] = 0x0000_0083


def build_rcc(ctx) -> Peripheral | None:
    if ctx.name != "RCC":
        return None
    size = max(ctx.size, 0x90)
    if ctx.family == "f1":
        return RccF1(ctx.name, ctx.base, size, ctx.svd)
    return RccF4(ctx.name, ctx.base, size, ctx.svd)

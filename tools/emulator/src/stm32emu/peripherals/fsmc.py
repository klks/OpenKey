# SPDX-License-Identifier: GPL-3.0-or-later
"""Flexible Static Memory Controller.

FSMC exists to drive external parallel memory, but firmware for these boards
usually uses it to drive a TFT panel: 16 data lines written in one store
instruction is far faster than bit-banging, and one address line doubles as the
command/data select. That is why a display attaches to ``FSMC.BANK1`` and reads
``cmd_addr_bit`` out of the address.

This peripheral therefore covers two disjoint areas: the four external banks at
0x60000000-0xA0000000, and the control registers at 0xA0000000.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..devices.base import MemDevice
from .base import Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

BANK_BASE = 0x6000_0000
BANK_SIZE = 0x1000_0000
REG_BASE = 0xA000_0000
REG_SIZE = 0x1000

#: Bank 1 is the NOR/PSRAM bank, split into **four chip selects** 64 MB apart,
#: NE1..NE4, each with its own pin -- that is how a board hangs two parallel
#: devices off one controller.  Routing must keep them apart.
CHIP_SELECTS = {
    "FSMC.NE1": 0x6000_0000,
    "FSMC.NE2": 0x6400_0000,
    "FSMC.NE3": 0x6800_0000,
    "FSMC.NE4": 0x6C00_0000,
}

BANKS = {
    "FSMC.BANK1": 0x6000_0000,
    "FSMC.BANK2": 0x7000_0000,
    "FSMC.BANK3": 0x8000_0000,
    "FSMC.BANK4": 0x9000_0000,
}


class Fsmc(Peripheral):
    """External memory banks plus the FSMC/FMC register block."""

    def __init__(self, name, devices, svd=None):
        # One span covering banks and registers; the registers sit at the top.
        super().__init__(name, BANK_BASE, (REG_BASE + REG_SIZE) - BANK_BASE, svd)
        self.regs: dict[int, int] = {}
        #: Devices addressed by chip select within bank 1, keyed by their base.
        self.cs_devices: dict[int, MemDevice] = {}
        #: Devices addressed by whole bank, keyed by base. Bank 1's entry is
        #: the catch-all: it answers for any chip select nothing else claims.
        self.bank_devices: dict[int, MemDevice] = {}
        for name_, base in CHIP_SELECTS.items():
            device = devices.find_mem(name_)
            if device is not None:
                self.cs_devices[base] = device
                log.info("%s <- %s", name_, device.connect(name_))
        for bank_name, base in BANKS.items():
            device = devices.find_mem(bank_name)
            if device is not None:
                self.bank_devices[base] = device
                log.info("%s <- %s", bank_name, device.connect(bank_name))
        #: Warn once per attachment point about traffic with nothing attached.
        self._warned: set[int] = set()

    wants_raw_access = True

    def _bank_of(self, addr: int) -> tuple[int, MemDevice | None]:
        """Resolve to (base, device), preferring a named chip select.

        The base returned is what the device's offsets are measured from, so a
        device on NE4 sees offset 0 at 0x6C000000 -- addressing its own chip,
        not the bank. A catch-all bank-1 device keeps seeing offsets from
        0x60000000, which is what it always saw.
        """
        if BANK_BASE <= addr < BANKS["FSMC.BANK2"]:
            cs_base = addr & 0xFC00_0000
            device = self.cs_devices.get(cs_base)
            if device is not None:
                return cs_base, device
        base = addr & 0xF000_0000
        return base, self.bank_devices.get(base)

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        addr = self.base + offset
        if addr >= REG_BASE:
            return self.regs.get(addr - REG_BASE, 0)
        base, device = self._bank_of(addr)
        if device is None:
            self._warn(base, addr)
            return 0
        return device.read(sys, addr - base, size)

    def peek(self, sys: "System", offset: int) -> int:
        # A bank read is a bus cycle to a device -- a display's read pipeline,
        # say -- so the debugger sees the control registers only.
        addr = self.base + offset
        if addr >= REG_BASE:
            return self.regs.get(addr - REG_BASE, 0)
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        addr = self.base + offset
        if addr >= REG_BASE:
            self.regs[addr - REG_BASE] = value
            return
        base, device = self._bank_of(addr)
        if device is None:
            self._warn(base, addr)
            return
        device.write(sys, addr - base, value, size)

    def _warn(self, base: int, addr: int) -> None:
        if base in self._warned:
            return
        self._warned.add(base)
        known = {**BANKS, **CHIP_SELECTS}
        name = next((n for n, b in known.items() if b == base), f"0x{base:08x}")
        log.warning("FSMC traffic on %s (addr 0x%08x) with no device attached", name, addr)


def build_fsmc(ctx) -> Peripheral | None:
    if ctx.name not in ("FSMC", "FMC"):
        return None
    return Fsmc(ctx.name, ctx.devices, ctx.svd)

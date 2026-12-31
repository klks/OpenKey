# SPDX-License-Identifier: GPL-3.0-or-later
"""Peripheral base classes.

Every memory-mapped peripheral is a :class:`Peripheral` with ``read``/``write``
taking an offset from the peripheral base. The bus (see :mod:`.bus`) handles
address decoding, sub-word accesses and bit-banding before dispatching here.
"""

from __future__ import annotations

import logging
from collections.abc import Callable
from typing import TYPE_CHECKING

from ..svd import Peripheral as SvdPeripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Peripheral:
    """A memory-mapped peripheral occupying ``[base, base+size)``."""

    #: Set by subclasses that need to see raw, unaligned accesses (FSMC).
    wants_raw_access = False

    def __init__(self, name: str, base: int, size: int, svd: SvdPeripheral | None = None):
        self.name = name
        self.base = base
        self.size = size
        self.svd = svd

    # -- required interface -------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        raise NotImplementedError

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        raise NotImplementedError

    # -- optional hooks -----------------------------------------------------

    def reset(self, sys: "System") -> None:
        """Called once before execution starts."""

    def tick(self, sys: "System", cycles: int) -> None:
        """Called periodically from the emulator pump. `cycles` is elapsed
        virtual cycles since the previous call. Only invoked for peripherals
        that set :attr:`needs_tick`."""

    #: Set True by peripherals that must advance with time (timers, systick).
    needs_tick = False

    #: Offsets of write-1-to-clear (or write-1-to-act) registers. A narrow
    #: store to one of these must leave the other byte lanes *unwritten*,
    #: which for such a register means zero -- merging the current value in
    #: would write ones back and clear every flag in the neighbouring bytes.
    W1C_OFFSETS: frozenset[int] = frozenset()

    def peek(self, sys: "System", offset: int) -> int:
        """Read a 32-bit register WITHOUT side effects.

        Used wherever the emulator, rather than the firmware, wants a value:
        merging a narrow store, a debugger's memory read, a `--watch` trace.
        The default is :meth:`read`, which is correct for every register that
        is plain storage. A peripheral whose reads *consume* something -- a
        receive FIFO, a clear-on-read flag, a latch -- must override this, or
        a `strh` to its data register or a GDB `x` over it silently eats data.
        """
        return self.read(sys, offset, 4)

    def merge_narrow(self, sys: "System", offset: int, value: int, mask: int) -> int:
        """The 32-bit word a byte/halfword store of ``value`` (already shifted
        into place, lanes selected by ``mask``) amounts to.

        Real AHB/APB byte-lane strobes leave unwritten lanes alone. For a
        storage register that is "keep the current bits"; for a W1C register
        it is "write zeros". Never merge against :meth:`read`: on a data
        register the read pops the receive queue, which is how every F1
        `USART1->DR = c` (a `strh` through CMSIS's `uint16_t` DR) used to
        discard one received byte.
        """
        if offset in self.W1C_OFFSETS:
            return value & mask
        return (self.peek(sys, offset) & ~mask) | (value & mask)

    # -- wait skipping -------------------------------------------------------

    def poll_safe(self, offset: int) -> bool:
        """True if reading `offset` changes nothing and its value only moves
        with a pump or an event, so a polling loop on it may be skipped."""
        return False

    def repeat_write(self, offset: int, value: int, times: int) -> bool:
        """Account for `times` skipped writes of `value`.  False (the default)
        means this write has effects and must be executed."""
        return False

    # -- DMA ----------------------------------------------------------------
    #
    # The DMA engine asks two questions before moving anything, and moves each
    # item as one access of the channel's PSIZE width. The defaults describe a
    # plain register: always requesting, never running dry, accessed through
    # the bus exactly as a CPU store or load of that width would be.

    def dma_request(self, sys: "System", offset: int, to_peripheral: bool) -> bool:
        """Is this peripheral asking for DMA on `offset`? (USART DMAT/DMAR,
        SPI TXDMAEN/RXDMAEN, ADC CR2.DMA.) A channel enabled before its
        peripheral asks waits, as on hardware."""
        return True

    def dma_available(self, sys: "System", offset: int) -> int | None:
        """How many items a peripheral-to-memory transfer can take now, or
        None for "as many as asked" (a register that is simply read)."""
        return None

    def read_dma(self, sys: "System", offset: int, count: int, width: int) -> list[int]:
        """`count` reads of `width` bytes at `offset`, as the CPU would do them."""
        bus = sys.peripherals
        addr = self.base + offset
        return [bus.read(sys, addr, width) for _ in range(count)]

    def write_dma(self, sys: "System", offset: int, items: list[int], width: int) -> None:
        """One write of `width` bytes per item at `offset`."""
        bus = sys.peripherals
        addr = self.base + offset
        for value in items:
            bus.write(sys, addr, width, value)

    # -- helpers ------------------------------------------------------------

    def reg_name(self, offset: int) -> str:
        if self.svd is not None:
            return self.svd.reg_name(offset)
        return f"0x{offset:04x}"

    def __repr__(self) -> str:
        return f"<{type(self).__name__} {self.name} @ 0x{self.base:08x}+0x{self.size:x}>"


class GenericPeripheral(Peripheral):
    """Fallback for peripherals with no behavioural model.

    Registers act as plain storage seeded with their SVD reset values. This is
    strictly better than reading as zero: firmware doing read-modify-write on a
    config register sees its own bits back. Firmware polling a hardware status
    bit that never sets will still spin, which is the signal that the
    peripheral needs a real implementation.
    """

    def __init__(self, name: str, base: int, size: int, svd: SvdPeripheral | None = None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        if svd is not None:
            for off, reg in svd.registers.items():
                if reg.reset_value:
                    self.regs[off] = reg.reset_value

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        self.regs[offset] = value


class StubPeripheral(Peripheral):
    """Reads as zero, swallows writes. For explicitly disabled peripherals."""

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        pass


class RegisterFile(Peripheral):
    """Convenience base for peripherals implemented as an offset->handler map.

    Subclasses populate ``self.readers`` / ``self.writers`` with callables, and
    anything unhandled falls through to plain storage.
    """

    def __init__(self, name: str, base: int, size: int, svd: SvdPeripheral | None = None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.readers: dict[int, Callable[["System"], int]] = {}
        self.writers: dict[int, Callable[["System", int], None]] = {}

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        fn = self.readers.get(offset)
        if fn is not None:
            return fn(sys)
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        fn = self.writers.get(offset)
        if fn is not None:
            fn(sys, value)
        else:
            self.regs[offset] = value


def first_irq(svd: SvdPeripheral | None) -> int | None:
    """The IRQ number a peripheral raises, taken from the SVD.

    Saves hardcoding per-family interrupt tables: the SVD already says that
    USART1 is IRQ 37 on F1 and F4, TIM2 is IRQ 28, and so on.

    *** THE SVD CAN BE WRONG ABOUT WHICH INTERRUPTS BELONG TO A PERIPHERAL. ***
    ST's STM32F401 and STM32F411 files list USART1's interrupts as OTG_FS_WKUP
    (42) and OTG_FS (67) and give USART2/USART6 none, so this returned 42 and
    every USART1 byte pended the wrong vector; the firmware's handler on IRQ 37
    never ran. Use `named_irq`
    where the peripheral's own name is known.
    """
    if svd is not None and svd.interrupts:
        return min(i.value for i in svd.interrupts)
    return None


def named_irq(svd: SvdPeripheral | None, name: str) -> int | None:
    """The SVD interrupt NAMED after the peripheral (`USART1` -> `USART1`), or
    None when the SVD lists none - which is the case to distrust, because the
    SVD then attributes some other block's interrupt to this peripheral."""
    if svd is not None and svd.interrupts:
        named = [i.value for i in svd.interrupts if i.name.upper().startswith(name.upper())]
        if named:
            return min(named)
    return None


#: A factory inspects an SVD peripheral and returns an implementation, or None
#: if it does not handle that peripheral.
PeripheralFactory = Callable[["PeripheralContext"], "Peripheral | None"]


class PeripheralContext:
    """Everything a factory needs to decide whether/how to build a peripheral."""

    __slots__ = ("name", "base", "size", "svd", "config", "family", "devices", "gpio", "machine")

    def __init__(
        self,
        name: str,
        base: int,
        size: int,
        svd: SvdPeripheral | None,
        config,
        family: str,
        devices,
        gpio,
        machine,
    ):
        self.name = name
        self.base = base
        self.size = size
        self.svd = svd
        self.config = config
        self.family = family
        self.devices = devices
        self.gpio = gpio
        self.machine = machine

    def __repr__(self) -> str:
        return f"<PeripheralContext {self.name} @ 0x{self.base:08x}>"

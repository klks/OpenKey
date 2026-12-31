# SPDX-License-Identifier: GPL-3.0-or-later
"""The ARM debug components in the private peripheral bus: DWT, ITM, FPB, TPIU.

None of these affect emulated execution, which is why they were plain storage
for a long time. Two of them turned out to matter anyway, both for the reason
:mod:`.misc` documents: firmware polls a bit that storage never sets.

* **DWT** owns ``CYCCNT``, the free-running cycle counter behind every
  hand-rolled ``DWT_Delay_us()``. Against storage it never advances and the
  delay never ends.
* **ITM** is the SWO printf path. ``ITM_SendChar`` waits for the stimulus port
  to read back non-zero ("FIFO ready") before writing the character, and a
  port that reads zero forever hangs on the first character. Modelling it also
  means we can *capture* the output, which is the whole point of SWO.

FPB and TPIU are storage: firmware writes them and never waits on them.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from .base import GenericPeripheral, Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

ITM_BASE = 0xE000_0000
DWT_BASE = 0xE000_1000
FPB_BASE = 0xE000_2000
TPIU_BASE = 0xE004_0000


class Dwt(Peripheral):
    """Data Watchpoint and Trace unit -- really just ``CYCCNT``.

    ``CYCCNT`` counts core clock cycles. The emulator's virtual clock counts
    *instructions*, and everything else that keeps time here -- SysTick, the
    timers -- already equates the two, so CYCCNT does the same rather than
    inventing a second, inconsistent notion of a cycle. A ``DWT_Delay_us``
    calibrated for 72 MHz therefore waits for roughly the number of
    instructions it would have waited cycles.

    Resolution is one execution chunk: ``clock.cycles`` only advances when the
    run loop pumps, so a delay shorter than ``--interrupt-period`` overshoots
    to one chunk. That is the same bound interrupt latency has, and it is the
    reason the counter is read from the clock rather than ticked -- a delay
    loop reads CYCCNT thousands of times per chunk and every read would
    otherwise be wasted work.
    """

    OFF_CTRL = 0x00
    OFF_CYCCNT = 0x04
    OFF_CPICNT = 0x08
    OFF_EXCCNT = 0x0C
    OFF_SLEEPCNT = 0x10
    OFF_LSUCNT = 0x14
    OFF_FOLDCNT = 0x18
    OFF_PCSR = 0x1C

    CTRL_CYCCNTENA = 1 << 0
    #: NOCYCCNT clear (we have a cycle counter), NUMCOMP = 4 comparators.
    CTRL_READONLY = 4 << 28

    def __init__(self, name: str = "DWT", base: int = DWT_BASE, size: int = 0x1000, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.ctrl = 0
        #: Cycle count at which the counter last started or was written.
        self._mark = 0
        #: Counter value at that moment.
        self._offset = 0
        #: Reads within the current chunk, and the clock reading they belong
        #: to. See cyccnt().
        self._nudge = 0
        self._nudge_at = -1

    def _now(self, sys: "System") -> int:
        clock = getattr(sys, "clock", None)
        return clock.cycles if clock is not None else 0

    @property
    def enabled(self) -> bool:
        return bool(self.ctrl & self.CTRL_CYCCNTENA)

    def cyccnt(self, sys: "System", advance: bool = False) -> int:
        """The counter. With `advance`, a read: +1 per read within a chunk.

        The clock only moves between chunks, so two reads in one chunk used
        to return the same value, and the usual "is the counter running?"
        check -- `CYCCNT = 0; nop; nop; nop; if (CYCCNT == 0) fail` -- failed.
        Each read costs at least one real instruction, so counting one per
        read never runs AHEAD of the instructions executed, and the nudge is
        dropped when the clock advances by the whole chunk: the value stays
        monotonic and never exceeds the truth.
        """
        if not self.enabled:
            return self._offset & 0xFFFF_FFFF
        now = self._now(sys)
        if now != self._nudge_at:
            self._nudge_at, self._nudge = now, 0
        if advance:
            # The read is itself an instruction, so it counts before it
            # answers: CYCCNT = 0 followed by a read gives at least 1.
            self._nudge += 1
        return (self._offset + now - self._mark + self._nudge) & 0xFFFF_FFFF

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CTRL:
            return self.ctrl | self.CTRL_READONLY
        if offset == self.OFF_CYCCNT:
            return self.cyccnt(sys, advance=True)
        if offset == self.OFF_PCSR:
            # Program counter sample register: the current PC is a truthful
            # answer and costs nothing, since a profiler reading it is not in
            # a hot loop.
            clock = getattr(sys, "clock", None)
            if clock is not None:
                try:
                    from unicorn import arm_const as ac

                    return sys.uc.reg_read(ac.UC_ARM_REG_PC)
                except Exception:
                    return 0
            return 0
        return self.regs.get(offset, 0)

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_CYCCNT:
            return self.cyccnt(sys)          # looking does not count as a read
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CTRL:
            was = self.enabled
            # Latch the count so far before the enable state changes under it.
            self._offset = self.cyccnt(sys)
            self._mark = self._now(sys)
            self.ctrl = value & ~self.CTRL_READONLY
            if self.enabled and not was:
                log.debug("DWT cycle counter enabled")
            return
        if offset == self.OFF_CYCCNT:
            # Firmware zeroes it before timing something; rebase from here.
            self._offset = value & 0xFFFF_FFFF
            self._mark = self._now(sys)
            self._nudge_at, self._nudge = self._mark, 0
            return
        self.regs[offset] = value


class Itm(Peripheral):
    """Instrumentation Trace Macrocell -- the SWO ``printf`` path.

    ``ITM_SendChar`` from CMSIS is::

        if ((ITM->TCR & ITMENA) && (ITM->TER & 1)) {
            while (ITM->PORT[0].u32 == 0);   /* wait for FIFO space */
            ITM->PORT[0].u8 = ch;
        }

    so a stimulus port must read back non-zero or the first character never
    goes out. Ports here are always ready, and what firmware writes to them is
    collected per port and logged a line at a time -- the same treatment
    :class:`~stm32emu.devices.usart_probe.UsartProbe` gives a UART, because it
    is the same thing arriving through a different pipe.
    """

    #: The width of a store to a stimulus port is the number of bytes it
    #: emits, so this peripheral has to see the real access rather than the
    #: bus's normalised 32-bit one. `ITM_SendChar` writes a single byte.
    wants_raw_access = True

    NUM_PORTS = 32
    OFF_PORTS_END = 0x80
    OFF_TER = 0xE00
    OFF_TPR = 0xE40
    OFF_TCR = 0xE80
    OFF_LAR = 0xFB0

    TCR_ITMENA = 1 << 0
    LAR_UNLOCK = 0xC5AC_CE55

    def __init__(self, name: str = "ITM", base: int = ITM_BASE, size: int = 0x1000, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.tcr = 0
        self.ter = 0
        self.unlocked = False
        #: Everything written to each stimulus port, for tests to assert on.
        self.ports: dict[int, bytearray] = {}
        self._pending: dict[int, bytearray] = {}

    # -- output -------------------------------------------------------------

    def output(self, port: int = 0) -> bytes:
        """Everything firmware has written to a stimulus port."""
        return bytes(self.ports.get(port, b""))

    def _emit(self, port: int, value: int, size: int) -> None:
        data = (value & 0xFFFF_FFFF).to_bytes(4, "little")[: max(1, min(size, 4))]
        self.ports.setdefault(port, bytearray()).extend(data)
        line = self._pending.setdefault(port, bytearray())
        for byte in data:
            if byte in (0x0A, 0x0D):
                if line:
                    log.info("[ITM%d] %s", port, line.decode("utf-8", "replace"))
                    line.clear()
            else:
                line.append(byte)

    def flush(self) -> None:
        """Log any partial line. Called when the run ends."""
        for port, line in self._pending.items():
            if line:
                log.info("[ITM%d] %s", port, line.decode("utf-8", "replace"))
                line.clear()

    # -- registers ----------------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset < self.OFF_PORTS_END:
            # Non-zero means "FIFO has room". Zero here is the hang.
            return 1
        if offset == self.OFF_TCR:
            # BUSY (bit 23) always clear: nothing is queued behind us.
            return self.tcr & ~(1 << 23)
        if offset == self.OFF_TER:
            return self.ter
        if offset == self.OFF_LAR:
            return 0
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset < self.OFF_PORTS_END:
            self._emit(offset // 4, value, size)
            return
        if offset == self.OFF_TCR:
            self.tcr = value
            return
        if offset == self.OFF_TER:
            self.ter = value
            return
        if offset == self.OFF_LAR:
            self.unlocked = value == self.LAR_UNLOCK
            return
        self.regs[offset] = value


def build_core_debug(bus) -> list[Peripheral]:
    """The debug block, minus any address the SVD already claimed.

    Returned rather than added directly so :meth:`Machine.build` keeps one
    place where peripherals reach the bus.
    """
    out: list[Peripheral] = [
        Itm(),
        Dwt(),
        GenericPeripheral("FPB", FPB_BASE, 0x1000),
        GenericPeripheral("TPIU", TPIU_BASE, 0x1000),
    ]
    return [
        p for p in out
        if not any(q.base <= p.base < q.base + q.size for q in bus)
    ]

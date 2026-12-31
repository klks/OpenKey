# SPDX-License-Identifier: GPL-3.0-or-later
"""Cortex-M System Control Space: NVIC, SCB and SysTick.

Unicorn emulates the CPU but not the interrupt controller, so exception entry
and return are implemented here by hand: we build the stack frame, set
``EXC_RETURN`` in LR, and vector the PC. On the way back, firmware branching to
an ``EXC_RETURN`` value makes QEMU raise ``EXCP_EXCEPTION_EXIT`` (intno 8),
which the emulator routes to :meth:`Nvic.exception_return`.

The whole 0xE000E000..0xE000F000 block is served by one peripheral because the
SVD files carve it up inconsistently (F103 exposes only "NVIC" covering
everything; F407 splits it into STK/SCB/NVIC/FPU fragments) and because
SysTick, NVIC and SCB share 1 KiB pages.
"""

from __future__ import annotations

import logging
import struct
from typing import TYPE_CHECKING

from unicorn.arm_const import (
    UC_ARM_REG_BASEPRI,
    UC_ARM_REG_CONTROL,
    UC_ARM_REG_FAULTMASK,
    UC_ARM_REG_FPSCR,
    UC_ARM_REG_IPSR,
    UC_ARM_REG_LR,
    UC_ARM_REG_MSP,
    UC_ARM_REG_PC,
    UC_ARM_REG_PRIMASK,
    UC_ARM_REG_PSP,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R12,
    UC_ARM_REG_S0,
    UC_ARM_REG_XPSR,
)

from .base import Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

SCS_BASE = 0xE000_E000
SCS_SIZE = 0x1000

# Exception numbers (== index into the vector table).
EXC_RESET = 1
EXC_NMI = 2
EXC_HARDFAULT = 3
EXC_MEMMANAGE = 4
EXC_BUSFAULT = 5
EXC_USAGEFAULT = 6
EXC_SVCALL = 11
EXC_DEBUGMON = 12
EXC_PENDSV = 14
EXC_SYSTICK = 15
EXC_IRQ0 = 16

MAX_EXCEPTIONS = 16 + 240

#: Priorities of the exceptions that are not programmable.
FIXED_PRIORITIES = {EXC_RESET: -3, EXC_NMI: -2, EXC_HARDFAULT: -1}

EXC_NAMES = {
    EXC_RESET: "Reset",
    EXC_NMI: "NMI",
    EXC_HARDFAULT: "HardFault",
    EXC_MEMMANAGE: "MemManage",
    EXC_BUSFAULT: "BusFault",
    EXC_USAGEFAULT: "UsageFault",
    EXC_SVCALL: "SVCall",
    EXC_DEBUGMON: "DebugMon",
    EXC_PENDSV: "PendSV",
    EXC_SYSTICK: "SysTick",
}

_BASIC_FRAME_REGS = (
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R12,
    UC_ARM_REG_LR,
)

#: Registers read together on every interrupt-priority check.
_MASK_REGS = (UC_ARM_REG_FAULTMASK, UC_ARM_REG_PRIMASK, UC_ARM_REG_BASEPRI)

#: The extended (floating-point) part of an exception frame.
_FP_FRAME_REGS = tuple(UC_ARM_REG_S0 + i for i in range(16)) + (UC_ARM_REG_FPSCR,)


class Nvic:
    """Interrupt controller: pending/enable/active state and exception entry."""

    def __init__(self, vector_table: int, prio_bits: int = 4, has_fpu: bool = False):
        self.vtor = vector_table
        self.prio_bits = prio_bits
        self.prio_mask = (0xFF << (8 - prio_bits)) & 0xFF
        self.has_fpu = has_fpu

        self.enabled = 0  # bitmask over exception numbers
        self.pending = 0
        self.active = 0
        self.priorities = bytearray(MAX_EXCEPTIONS)
        #: AIRCR.PRIGROUP: priority bits [PRIGROUP:0] are subpriority, which
        #: orders pending exceptions but never lets one preempt another.
        self.prigroup = 0
        #: exception number -> callables `(sys) -> bool` saying whether a
        #: peripheral is holding that interrupt line asserted. See
        #: add_level_source.
        self.level_sources: dict[int, list] = {}

        #: Exception numbers currently on the stack, innermost last.
        self.stack: list[int] = []
        self.irq_names: dict[int, str] = {}
        #: Set when the emulator must stop and re-enter at a new PC.
        self.redirect_pc: int | None = None
        self.stkalign = True
        self.total_taken = 0
        #: How many times each exception number has been entered. The GUI's
        #: exception panel is built from this, so a firmware that is quietly
        #: taking a fault over and over is visible without turning on tracing.
        self.taken: dict[int, int] = {}

        # System exceptions that are always enabled.
        for exc in (EXC_NMI, EXC_HARDFAULT, EXC_SVCALL, EXC_PENDSV, EXC_SYSTICK):
            self.enabled |= 1 << exc

    # -- naming -------------------------------------------------------------

    def exc_name(self, exc: int) -> str:
        if exc in EXC_NAMES:
            return EXC_NAMES[exc]
        irq = exc - EXC_IRQ0
        return self.irq_names.get(irq, f"IRQ{irq}")

    # -- pending / enabling -------------------------------------------------

    def pend(self, exc: int) -> None:
        """Mark an exception pending by exception number."""
        if not 0 < exc < MAX_EXCEPTIONS:
            raise ValueError(f"exception number out of range: {exc}")
        self.pending |= 1 << exc
        log.log(5, "pend %s", self.exc_name(exc))

    def pend_irq(self, irq: int) -> None:
        """Mark an external interrupt pending by IRQ number (IRQ0 == exc 16)."""
        self.pend(EXC_IRQ0 + irq)

    def unpend(self, exc: int) -> None:
        self.pending &= ~(1 << exc)

    # -- level-sensitive lines ----------------------------------------------

    def add_level_source(self, exc: int, source) -> None:
        """Register `source(sys) -> bool`: is this peripheral asserting `exc`?

        A peripheral interrupt is a *level*: the line stays up while a flag
        and its enable are both set. The NVIC latches it as pending, clears
        the latch on entry, and -- the part a pulse model misses -- latches
        it again on exit if the line is still up. Without that a handler that
        services one of two EXTI lines on a shared vector, or reads one byte
        of two, is never re-entered for the rest.
        """
        self.level_sources.setdefault(exc, []).append(source)

    def refresh_level(self, sys: "System", exc: int) -> None:
        """Pend `exc` if any source is holding its line up."""
        for source in self.level_sources.get(exc, ()):
            if source(sys):
                self.pend(exc)
                return

    def priority_of(self, exc: int) -> int:
        if exc in FIXED_PRIORITIES:
            return FIXED_PRIORITIES[exc]
        return self.priorities[exc]

    @property
    def group_mask(self) -> int:
        """Bits of an 8-bit priority that are *group* (preemption) priority."""
        return (0xFF << (self.prigroup + 1)) & 0xFF

    def group_priority(self, exc: int) -> int:
        if exc in FIXED_PRIORITIES:
            return FIXED_PRIORITIES[exc]
        return self.priorities[exc] & self.group_mask

    # -- priority arbitration ----------------------------------------------

    def execution_priority(self, sys: "System") -> int:
        """Current execution priority; lower number == higher priority.

        Built from *group* priorities: subpriority decides which of several
        pending exceptions goes first, never whether one may preempt.
        """
        prio = 256  # thread mode / base level
        for exc in self.stack:
            p = self.group_priority(exc)
            if p < prio:
                prio = p

        faultmask, primask, basepri = sys.uc.reg_read_batch(_MASK_REGS)
        if faultmask & 1:
            prio = min(prio, -1)
        if primask & 1:
            prio = min(prio, 0)
        basepri &= 0xFF
        if basepri:
            prio = min(prio, basepri & self.prio_mask & self.group_mask)
        return prio

    def _highest_pending(self, candidates: int) -> int | None:
        """The pending exception that goes first: lowest full priority, then
        lowest exception number."""
        best_exc = None
        best_prio = 0x1000
        bits = candidates
        while bits:
            exc = (bits & -bits).bit_length() - 1
            bits &= bits - 1
            p = self.priority_of(exc)
            if p < best_prio:
                best_prio, best_exc = p, exc
        return best_exc

    def can_preempt(self, sys: "System", exc: int) -> bool:
        # Strictly less: equal group priority does not preempt.
        return self.group_priority(exc) < self.execution_priority(sys)

    def next_exception(self, sys: "System") -> int | None:
        """Highest-priority pending+enabled exception that may preempt now."""
        candidates = self.pending & self.enabled
        if not candidates:
            return None
        best = self._highest_pending(candidates)
        if best is not None and self.can_preempt(sys, best):
            return best
        return None

    # -- exception entry ----------------------------------------------------

    def pump(self, sys: "System") -> bool:
        """Take a pending exception if one is due. Returns True if we did.

        The caller must stop and restart execution at :attr:`redirect_pc`.
        """
        exc = self.next_exception(sys)
        if exc is None:
            return False
        self.take_exception(sys, exc)
        return True

    def take_exception(self, sys: "System", exc: int) -> None:
        uc = sys.uc
        vector = self.read_vector(sys, exc)
        if vector == 0:
            log.error(
                "%s (exc %d) has a null vector at 0x%08x; ignoring",
                self.exc_name(exc), exc, self.vtor + 4 * exc,
            )
            self.unpend(exc)
            return

        control, pc = uc.reg_read_batch((UC_ARM_REG_CONTROL, UC_ARM_REG_PC))
        if self.redirect_pc is not None:
            # An entry already decided on this chunk boundary -- an SVC taken
            # synchronously, a semihosting resume -- whose target has not
            # reached the register file yet. That is where execution would
            # have gone, so it is what this exception must return to: a
            # higher-priority interrupt arriving as SVCall is entered runs
            # first and then returns into the SVC handler (late arrival).
            pc = self.redirect_pc
        in_handler = bool(self.stack)
        # Thread mode may run on PSP; handler mode always uses MSP.
        use_psp = (not in_handler) and bool(control & 2)
        extended = self.has_fpu and bool(control & 4)  # CONTROL.FPCA

        self._push_frame(sys, pc & ~1, use_psp, extended)

        # EXC_RETURN: bit4 = basic frame, bit3 = return to thread, bit2 = PSP.
        exc_return = 0xFFFF_FFE0
        if not extended:
            exc_return |= 1 << 4
        if not in_handler:
            exc_return |= 1 << 3
        if use_psp:
            exc_return |= 1 << 2
        exc_return |= 1  # bit0 is reserved-one

        uc.reg_write_batch((
            (UC_ARM_REG_LR, exc_return),
            (UC_ARM_REG_IPSR, exc),
            # Handler mode always runs on the main stack, and starts with no
            # floating-point context of its own (FPCA clear). Leaving FPCA
            # set made a handler that never touched the FPU stack an
            # *extended* frame for anything preempting it.
            (UC_ARM_REG_CONTROL, control & ~(2 | 4) if self.has_fpu else control & ~2),
        ))

        self.unpend(exc)
        self.active |= 1 << exc
        self.stack.append(exc)
        self.total_taken += 1
        self.taken[exc] = self.taken.get(exc, 0) + 1
        self.redirect_pc = vector

        log.log(
            5,
            "enter %s vector=0x%08x lr=0x%08x depth=%d",
            self.exc_name(exc), vector, exc_return, len(self.stack),
        )

    def read_vector(self, sys: "System", exc: int) -> int:
        data = sys.uc.mem_read(self.vtor + 4 * exc, 4)
        return int.from_bytes(data, "little")

    def _push_frame(self, sys: "System", return_addr: int, use_psp: bool, extended: bool) -> None:
        uc = sys.uc
        sp_reg = UC_ARM_REG_PSP if use_psp else UC_ARM_REG_MSP
        sp = uc.reg_read(sp_reg)
        xpsr = uc.reg_read(UC_ARM_REG_XPSR)

        # CCR.STKALIGN: force 8-byte alignment, recording the adjustment in
        # xPSR bit 9 so the unstack can undo it.
        if self.stkalign and (sp & 4):
            sp -= 4
            xpsr |= 1 << 9
        else:
            xpsr &= ~(1 << 9)

        words = [v & 0xFFFF_FFFF for v in uc.reg_read_batch(_BASIC_FRAME_REGS)]
        words.append(return_addr & 0xFFFF_FFFF)
        words.append(xpsr & 0xFFFF_FFFF)

        if extended:
            words.extend(v & 0xFFFF_FFFF for v in uc.reg_read_batch(_FP_FRAME_REGS))
            words.append(0)  # reserved

        sp -= 4 * len(words)
        uc.mem_write(sp, struct.pack(f"<{len(words)}I", *words))
        uc.reg_write(sp_reg, sp)

    # -- exception return ---------------------------------------------------

    def exception_return(self, sys: "System") -> None:
        """Handle EXCP_EXCEPTION_EXIT: unwind the frame LR points at."""
        uc = sys.uc
        # The EXC_RETURN value is whatever was *branched to*, which QEMU has
        # already put in PC. It is only in LR when the handler happened not to
        # clobber it -- firmware returning with `pop {pc}` or `bx rN` after a
        # `bl` very often has something else in LR by then.
        pc, lr = uc.reg_read_batch((UC_ARM_REG_PC, UC_ARM_REG_LR))
        if (pc & 0xFFFF_FF00) == 0xFFFF_FF00:
            exc_return = pc
        elif (lr & 0xFFFF_FF00) == 0xFFFF_FF00:
            exc_return = lr
        else:
            exc_return = lr
            log.warning(
                "exception return with no EXC_RETURN in sight (pc=0x%08x lr=0x%08x)", pc, lr
            )

        extended = not (exc_return & (1 << 4))
        to_thread = bool(exc_return & (1 << 3))
        use_psp = bool(exc_return & (1 << 2))

        if self.stack:
            exc = self.stack.pop()
            self.active &= ~(1 << exc)
        else:
            exc = None
            log.warning("exception return with no active exception")

        self._pop_frame(sys, use_psp, extended)

        control, self.redirect_pc = uc.reg_read_batch((UC_ARM_REG_CONTROL, UC_ARM_REG_PC))
        control = (control | 2) if (to_thread and use_psp) else (control & ~2)
        if self.has_fpu:
            # FPCA = NOT EXC_RETURN[4]: the context being returned to had FP
            # state exactly when its frame was the extended one. Without this
            # a task resumed from an extended frame could next be preempted
            # with a basic one, and FreeRTOS's PendSV (`tst lr, #0x10`) would
            # skip saving s16-s31.
            control = (control | 4) if extended else (control & ~4)
        uc.reg_write_batch((
            (UC_ARM_REG_CONTROL, control),
            (UC_ARM_REG_IPSR, self.stack[-1] if self.stack else 0),
        ))
        # A level-sensitive line still asserted on exit pends again.
        if exc is not None and exc in self.level_sources:
            self.refresh_level(sys, exc)
        log.log(
            5,
            "leave %s -> pc=0x%08x depth=%d",
            self.exc_name(exc) if exc is not None else "?",
            self.redirect_pc,
            len(self.stack),
        )

    def _pop_frame(self, sys: "System", use_psp: bool, extended: bool) -> None:
        uc = sys.uc
        sp_reg = UC_ARM_REG_PSP if use_psp else UC_ARM_REG_MSP
        sp = uc.reg_read(sp_reg)

        count = 26 if extended else 8
        raw = uc.mem_read(sp, 4 * count)
        words = struct.unpack(f"<{count}I", raw)

        xpsr = words[7]
        writes = list(zip(_BASIC_FRAME_REGS, words))
        writes.append((UC_ARM_REG_PC, words[6]))
        writes.append((UC_ARM_REG_XPSR, xpsr))
        if extended:
            writes.extend(zip(_FP_FRAME_REGS, words[8:25]))
        uc.reg_write_batch(writes)

        sp += 4 * count
        if self.stkalign and (xpsr & (1 << 9)):
            sp += 4
        uc.reg_write(sp_reg, sp)


class SysTick:
    """The 24-bit system timer.

    Counts down in *virtual cycles* supplied by the emulator's clock (see
    :mod:`stm32emu.emulator`), which approximates instructions rather than
    real core cycles.
    """

    CTRL_ENABLE = 1 << 0
    CTRL_TICKINT = 1 << 1
    CTRL_CLKSOURCE = 1 << 2
    CTRL_COUNTFLAG = 1 << 16

    def __init__(self, nvic: Nvic, forced_period: int | None = None):
        self.nvic = nvic
        self.ctrl = 0
        self.reload = 0
        self.current = 0
        self.countflag = False
        self.forced_period = forced_period
        self._accum = 0
        #: Set once the "CVR cannot move" warning below has been given.
        self._warned_coarse = False

    @property
    def enabled(self) -> bool:
        return bool(self.ctrl & self.CTRL_ENABLE)

    def period(self) -> int:
        if self.forced_period:
            return self.forced_period
        n = (self.reload & 0x00FF_FFFF) + 1
        # CLKSOURCE=0 selects HCLK/8 on STM32.
        if not (self.ctrl & self.CTRL_CLKSOURCE):
            n *= 8
        return max(n, 1)

    def tick(self, cycles: int) -> None:
        if not self.enabled:
            return
        if not (self.reload & 0x00FF_FFFF) and not self.forced_period:
            # ARMv7-M: RELOAD=0 disables the counter on its next wrap -- no
            # exception, no COUNTFLAG. period() would otherwise make it 1 (or
            # 8) and fire continuously.
            self.current = 0
            return
        period = self.period()
        if cycles >= period and not self._warned_coarse:
            # CVR only moves when the run loop pumps, so a period at or below
            # the chunk size means it advances a whole sweep (or more) between
            # observations -- and the usual `elapsed += prev - cur` delay sees
            # the *same* value every time and accumulates nothing. That is a
            # silent hang in firmware that is doing nothing wrong.
            self._warned_coarse = True
            log.warning(
                "SysTick period (%d) is not longer than the execution chunk "
                "(%d), so CVR reads the same value every time firmware looks "
                "and delay loops built on it cannot finish. Raise "
                "peripherals.systick_period above %d, or lower "
                "--interrupt-period.",
                period, cycles, cycles,
            )
        self._accum += cycles
        if self._accum >= period:
            wraps, self._accum = divmod(self._accum, period)
            self.countflag = True
            if self.ctrl & self.CTRL_TICKINT:
                self.nvic.pend(EXC_SYSTICK)
            if wraps > 1:
                log.log(5, "systick fell behind by %d periods", wraps - 1)
        self._refresh_current(period)

    def _refresh_current(self, period: int) -> None:
        """CVR counts *down* from RVR to zero across each period.

        It has to move between wraps, because a delay loop such as
        `do { cur = CVR; } while (cur == prev);` waits for exactly that.  And it is
        reported in register units, not the scaled units `period()` works in (times
        8 for HCLK/8), so it never reads larger than RVR.
        """
        reload_value = (self.reload & 0x00FF_FFFF) + 1
        remaining = period - self._accum
        self.current = min(
            remaining * reload_value // period, reload_value - 1
        ) & 0x00FF_FFFF

    def read_ctrl(self) -> int:
        value = self.ctrl
        if self.countflag:
            value |= self.CTRL_COUNTFLAG
            self.countflag = False  # read-to-clear
        return value


class Scb:
    """System Control Block registers we care about."""

    def __init__(self, nvic: Nvic, cpuid: int = 0x410F_C241):
        self.nvic = nvic
        self.cpuid = cpuid
        self.scr = 0
        self.ccr = 0x0000_0200  # STKALIGN
        self.shcsr = 0
        self.cfsr = 0
        self.hfsr = 0
        self.mmfar = 0
        self.bfar = 0
        self.cpacr = 0
        self.aircr_vectkey = 0xFA05


class SystemControlSpace(Peripheral):
    """MMIO front-end for SysTick + NVIC + SCB at 0xE000E000."""

    def __init__(self, nvic: Nvic, systick: SysTick, scb: Scb, svd=None):
        super().__init__("SCS", SCS_BASE, SCS_SIZE, svd)
        self.nvic = nvic
        self.systick = systick
        self.scb = scb

    # Offsets are relative to 0xE000E000.
    OFF_SYST_CSR = 0x010
    OFF_SYST_RVR = 0x014
    OFF_SYST_CVR = 0x018
    OFF_SYST_CALIB = 0x01C
    OFF_NVIC_ISER = 0x100
    OFF_NVIC_ICER = 0x180
    OFF_NVIC_ISPR = 0x200
    OFF_NVIC_ICPR = 0x280
    OFF_NVIC_IABR = 0x300
    OFF_NVIC_IPR = 0x400
    OFF_CPUID = 0xD00
    OFF_ICSR = 0xD04
    OFF_VTOR = 0xD08
    OFF_AIRCR = 0xD0C
    OFF_SCR = 0xD10
    OFF_CCR = 0xD14
    OFF_SHPR1 = 0xD18
    OFF_SHPR2 = 0xD1C
    OFF_SHPR3 = 0xD20
    OFF_SHCSR = 0xD24
    OFF_CFSR = 0xD28
    OFF_HFSR = 0xD2C
    OFF_MMFAR = 0xD34
    OFF_BFAR = 0xD38
    OFF_CPACR = 0xD88
    OFF_STIR = 0xF00

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        nvic, systick, scb = self.nvic, self.systick, self.scb

        if offset == self.OFF_SYST_CSR:
            return systick.read_ctrl()
        if offset == self.OFF_SYST_RVR:
            return systick.reload
        if offset == self.OFF_SYST_CVR:
            return systick.current
        if offset == self.OFF_SYST_CALIB:
            return 0x4000_2710  # NOREF=0, SKEW=1, TENMS=10000

        if self.OFF_NVIC_ISER <= offset < self.OFF_NVIC_ISER + 0x20:
            return self._irq_word(nvic.enabled, offset - self.OFF_NVIC_ISER)
        if self.OFF_NVIC_ICER <= offset < self.OFF_NVIC_ICER + 0x20:
            return self._irq_word(nvic.enabled, offset - self.OFF_NVIC_ICER)
        if self.OFF_NVIC_ISPR <= offset < self.OFF_NVIC_ISPR + 0x20:
            return self._irq_word(nvic.pending, offset - self.OFF_NVIC_ISPR)
        if self.OFF_NVIC_ICPR <= offset < self.OFF_NVIC_ICPR + 0x20:
            return self._irq_word(nvic.pending, offset - self.OFF_NVIC_ICPR)
        if self.OFF_NVIC_IABR <= offset < self.OFF_NVIC_IABR + 0x20:
            return self._irq_word(nvic.active, offset - self.OFF_NVIC_IABR)
        if self.OFF_NVIC_IPR <= offset < self.OFF_NVIC_IPR + 0xF0:
            irq = offset - self.OFF_NVIC_IPR
            return int.from_bytes(
                bytes(nvic.priorities[EXC_IRQ0 + irq : EXC_IRQ0 + irq + 4]), "little"
            )

        if offset == self.OFF_CPUID:
            return scb.cpuid
        if offset == self.OFF_ICSR:
            return self._read_icsr()
        if offset == self.OFF_VTOR:
            return nvic.vtor
        if offset == self.OFF_AIRCR:
            return 0xFA05_0000 | (nvic.prigroup << 8)
        if offset == self.OFF_SCR:
            return scb.scr
        if offset == self.OFF_CCR:
            return scb.ccr
        if offset == self.OFF_SHPR1:
            return int.from_bytes(bytes(nvic.priorities[4:8]), "little")
        if offset == self.OFF_SHPR2:
            return int.from_bytes(bytes(nvic.priorities[8:12]), "little")
        if offset == self.OFF_SHPR3:
            return int.from_bytes(bytes(nvic.priorities[12:16]), "little")
        if offset == self.OFF_SHCSR:
            return self._read_shcsr()
        if offset == self.OFF_CFSR:
            return scb.cfsr
        if offset == self.OFF_HFSR:
            return scb.hfsr
        if offset == self.OFF_MMFAR:
            return scb.mmfar
        if offset == self.OFF_BFAR:
            return scb.bfar
        if offset == self.OFF_CPACR:
            return scb.cpacr
        return 0

    def poll_safe(self, offset: int) -> bool:
        if offset == self.OFF_SYST_CSR:
            return not self.systick.countflag       # read-to-clear
        return offset in (self.OFF_SYST_RVR, self.OFF_SYST_CVR)

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_SYST_CSR:
            # COUNTFLAG is clear-on-read; looking must not clear it.
            st = self.systick
            return st.ctrl | (st.CTRL_COUNTFLAG if st.countflag else 0)
        return self.read(sys, offset)

    #: Set/clear-by-writing-one registers, where a byte store must leave the
    #: other lanes as zeros ("no change") rather than the current bits -- a
    #: `strb` to ICER used to disable every other interrupt in the word.
    _LANE_RANGES = (
        (OFF_NVIC_ISER, OFF_NVIC_ISER + 0x20),
        (OFF_NVIC_ICER, OFF_NVIC_ICER + 0x20),
        (OFF_NVIC_ISPR, OFF_NVIC_ISPR + 0x20),
        (OFF_NVIC_ICPR, OFF_NVIC_ICPR + 0x20),
    )
    W1C_OFFSETS = frozenset({OFF_CFSR, OFF_HFSR, OFF_ICSR, OFF_STIR, OFF_SYST_CVR})

    def merge_narrow(self, sys: "System", offset: int, value: int, mask: int) -> int:
        for lo, hi in self._LANE_RANGES:
            if lo <= offset < hi:
                return value & mask
        return super().merge_narrow(sys, offset, value, mask)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        nvic, systick, scb = self.nvic, self.systick, self.scb

        if offset == self.OFF_SYST_CSR:
            was = systick.enabled
            systick.ctrl = value & 0x7
            if systick.enabled and not was:
                log.debug(
                    "SysTick enabled: reload=%d tickint=%s -> ~%d cycles/tick",
                    systick.reload,
                    bool(value & SysTick.CTRL_TICKINT),
                    systick.period(),
                )
            return
        if offset == self.OFF_SYST_RVR:
            systick.reload = value & 0x00FF_FFFF
            return
        if offset == self.OFF_SYST_CVR:
            systick.current = 0  # any write clears CVR and COUNTFLAG
            systick.countflag = False
            systick._accum = 0
            return
        if offset == self.OFF_SYST_CALIB:
            return

        if self.OFF_NVIC_ISER <= offset < self.OFF_NVIC_ISER + 0x20:
            nvic.enabled |= self._exc_mask(value, offset - self.OFF_NVIC_ISER)
            return
        if self.OFF_NVIC_ICER <= offset < self.OFF_NVIC_ICER + 0x20:
            nvic.enabled &= ~self._exc_mask(value, offset - self.OFF_NVIC_ICER)
            return
        if self.OFF_NVIC_ISPR <= offset < self.OFF_NVIC_ISPR + 0x20:
            nvic.pending |= self._exc_mask(value, offset - self.OFF_NVIC_ISPR)
            self._maybe_deliver_now(sys)
            return
        if self.OFF_NVIC_ICPR <= offset < self.OFF_NVIC_ICPR + 0x20:
            nvic.pending &= ~self._exc_mask(value, offset - self.OFF_NVIC_ICPR)
            return
        if self.OFF_NVIC_IPR <= offset < self.OFF_NVIC_IPR + 0xF0:
            irq = offset - self.OFF_NVIC_IPR
            for i in range(4):
                exc = EXC_IRQ0 + irq + i
                if exc < MAX_EXCEPTIONS:
                    nvic.priorities[exc] = (value >> (8 * i)) & nvic.prio_mask
            return

        if offset == self.OFF_ICSR:
            self._write_icsr(value)
            if value & ((1 << 31) | (1 << 28) | (1 << 26)):    # a SET bit
                self._maybe_deliver_now(sys)
            return
        if offset == self.OFF_VTOR:
            nvic.vtor = value & 0xFFFF_FF80
            log.debug("VTOR relocated to 0x%08x", nvic.vtor)
            return
        if offset == self.OFF_AIRCR:
            if (value >> 16) != 0x05FA:
                log.warning("AIRCR write without VECTKEY: 0x%08x", value)
                return
            # PRIGROUP used to be dropped here and read back as 0, and ST's
            # StdPeriph NVIC_Init derives its shifts from the readback: with
            # 0 it computed a negative shift and gave EVERY IRQ priority 0.
            nvic.prigroup = (value >> 8) & 0x7
            if value & (1 << 2):  # SYSRESETREQ
                log.info("firmware requested a system reset (AIRCR.SYSRESETREQ)")
                sys.request_reset()
            return
        if offset == self.OFF_SCR:
            scb.scr = value
            return
        if offset == self.OFF_CCR:
            scb.ccr = value
            nvic.stkalign = bool(value & (1 << 9))
            return
        if offset in (self.OFF_SHPR1, self.OFF_SHPR2, self.OFF_SHPR3):
            first = 4 + (offset - self.OFF_SHPR1)
            for i in range(4):
                nvic.priorities[first + i] = (value >> (8 * i)) & nvic.prio_mask
            return
        if offset == self.OFF_SHCSR:
            # Only the three fault enables are stored; the ACT/PENDED bits
            # are derived from the NVIC on every read.
            scb.shcsr = value & self.SHCSR_ENABLES
            for bit, exc in self.SHCSR_ENABLE_BITS:
                if value & bit:
                    nvic.enabled |= 1 << exc
                else:
                    nvic.enabled &= ~(1 << exc)
            return
        if offset == self.OFF_CFSR:
            scb.cfsr &= ~value  # write-1-to-clear
            return
        if offset == self.OFF_HFSR:
            scb.hfsr &= ~value
            return
        if offset == self.OFF_CPACR:
            scb.cpacr = value
            if value & 0x00F0_0000:
                log.debug("FPU enabled via CPACR (0x%08x)", value)
            return
        if offset == self.OFF_STIR:
            nvic.pend_irq(value & 0x1FF)
            self._maybe_deliver_now(sys)
            return

    # -- helpers ------------------------------------------------------------

    def _maybe_deliver_now(self, sys: "System") -> None:
        """A CPU write pended something that can preempt: take it now.

        This is what `portYIELD` is -- set PENDSVSET, `dsb`, `isb` -- and it
        expects the context switch before the next instruction. Delivered at
        the chunk boundary instead, a FreeRTOS task that called vTaskDelay ran
        on for up to --interrupt-period instructions after the scheduler had
        already taken it off the ready list.
        """
        if self.nvic.next_exception(sys) is not None:
            sys.exception_ready()

    @staticmethod
    def _exc_mask(value: int, byte_offset: int) -> int:
        """Turn an IRQ-register word into a mask over exception numbers."""
        irq_base = byte_offset * 8
        return (value & 0xFFFF_FFFF) << (EXC_IRQ0 + irq_base)

    @staticmethod
    def _irq_word(bits: int, byte_offset: int) -> int:
        irq_base = byte_offset * 8
        return (bits >> (EXC_IRQ0 + irq_base)) & 0xFFFF_FFFF

    SHCSR_ENABLE_BITS = ((1 << 16, EXC_MEMMANAGE), (1 << 17, EXC_BUSFAULT), (1 << 18, EXC_USAGEFAULT))
    SHCSR_ENABLES = (1 << 16) | (1 << 17) | (1 << 18)
    #: SHCSR bit -> exception whose ACTIVE state it reports.
    SHCSR_ACTIVE_BITS = ((0, EXC_MEMMANAGE), (1, EXC_BUSFAULT), (3, EXC_USAGEFAULT),
                         (7, EXC_SVCALL), (8, EXC_DEBUGMON), (10, EXC_PENDSV),
                         (11, EXC_SYSTICK))
    #: SHCSR bit -> exception whose PENDING state it reports.
    SHCSR_PENDED_BITS = ((12, EXC_USAGEFAULT), (13, EXC_MEMMANAGE), (14, EXC_BUSFAULT),
                         (15, EXC_SVCALL))

    def _read_shcsr(self) -> int:
        nvic = self.nvic
        value = self.scb.shcsr & self.SHCSR_ENABLES
        for bit, exc in self.SHCSR_ACTIVE_BITS:
            if nvic.active & (1 << exc):
                value |= 1 << bit
        for bit, exc in self.SHCSR_PENDED_BITS:
            if nvic.pending & (1 << exc):
                value |= 1 << bit
        return value

    def _read_icsr(self) -> int:
        nvic = self.nvic
        value = nvic.stack[-1] if nvic.stack else 0  # VECTACTIVE
        # VECTPENDING is the pending exception that would go FIRST -- by
        # priority, not by number.
        highest = nvic._highest_pending(nvic.pending & nvic.enabled)
        if highest is not None:
            value |= (highest & 0x1FF) << 12
        # ISRPENDING covers external interrupts only, not SysTick or PendSV.
        if nvic.pending >> EXC_IRQ0:
            value |= 1 << 22
        # RETTOBASE: in a handler, and it is the only active exception.
        if len(nvic.stack) == 1:
            value |= 1 << 11
        if nvic.pending & (1 << EXC_NMI):
            value |= 1 << 31
        if nvic.pending & (1 << EXC_PENDSV):
            value |= 1 << 28
        if nvic.pending & (1 << EXC_SYSTICK):
            value |= 1 << 26
        return value

    def _write_icsr(self, value: int) -> None:
        nvic = self.nvic
        if value & (1 << 31):  # NMIPENDSET
            nvic.pend(EXC_NMI)
        if value & (1 << 28):  # PENDSVSET
            nvic.pend(EXC_PENDSV)
        if value & (1 << 27):  # PENDSVCLR
            nvic.unpend(EXC_PENDSV)
        if value & (1 << 26):  # PENDSTSET
            nvic.pend(EXC_SYSTICK)
        if value & (1 << 25):  # PENDSTCLR
            nvic.unpend(EXC_SYSTICK)

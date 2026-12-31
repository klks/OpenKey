# SPDX-License-Identifier: GPL-3.0-or-later
"""The emulation loop.

Design note -- how time advances without a per-instruction callback:

The Rust reference hooks every instruction and pays under 50% for it. A Python
callback costs on the order of a microsecond, so any per-instruction (or even
per-basic-block) hook caps throughput: a tight ``b .`` loop is a one-instruction
block, which makes a block hook exactly as expensive as an instruction hook.

Instead the run loop chunks execution -- ``emu_start(..., count=N)`` -- and
runs the interrupt/timer pump between chunks. Unicorn enforces the instruction
count in C, so the cost is one Python call per N instructions rather than per
block, and N doubles as the interrupt-latency knob (``--interrupt-period``).

Hooks are installed only when something genuinely needs them: ``UC_HOOK_BLOCK``
for busy-loop detection, ``UC_HOOK_CODE`` for instruction tracing, breakpoints
and single-stepping. When the block hook is active, each new block is
disassembled once with Capstone and its instruction count cached, so counting
stays a dict lookup.
"""

from __future__ import annotations

import logging
import time
from collections.abc import Callable
from dataclasses import dataclass

from capstone import CS_ARCH_ARM, CS_MODE_MCLASS, CS_MODE_THUMB, Cs
from unicorn import (
    UC_ERR_EXCEPTION,
    UC_ERR_FETCH_PROT,
    UC_ERR_FETCH_UNMAPPED,
    UC_ERR_INSN_INVALID,
    UC_ERR_READ_UNMAPPED,
    UC_ERR_WRITE_UNMAPPED,
    UC_HOOK_BLOCK,
    UC_HOOK_CODE,
    UC_HOOK_INTR,
    UC_HOOK_MEM_FETCH_UNMAPPED,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_READ_UNMAPPED,
    UC_HOOK_MEM_WRITE,
    UC_HOOK_MEM_WRITE_UNMAPPED,
    UC_MEM_FETCH,
    UC_MEM_FETCH_PROT,
    UC_MEM_FETCH_UNMAPPED,
    UC_MEM_WRITE,
    UC_MEM_WRITE_PROT,
    UC_PROT_ALL,
    UcError,
)
from unicorn import arm_const as ac

from . import speed
from .config import Config
from .system import PAGE_SIZE, System
from .util import parse_pin
from .waitskip import HookTracker, WaitSkipper

log = logging.getLogger(__name__)

# QEMU M-profile exception numbers surfaced through the interrupt hook.
EXCP_UDEF = 1
EXCP_SWI = 2
EXCP_PREFETCH_ABORT = 3
EXCP_DATA_ABORT = 4
EXCP_BKPT = 7
EXCP_EXCEPTION_EXIT = 8
EXCP_NOCP = 17
EXCP_INVSTATE = 18

EXCP_NAMES = {
    EXCP_UDEF: "undefined instruction",
    EXCP_SWI: "supervisor call",
    EXCP_PREFETCH_ABORT: "prefetch abort",
    EXCP_DATA_ABORT: "data abort",
    EXCP_BKPT: "breakpoint",
    EXCP_EXCEPTION_EXIT: "exception return",
    EXCP_NOCP: "coprocessor access fault",
    EXCP_INVSTATE: "invalid state (bad Thumb bit?)",
}

#: Passed as emu_start's `until` when no stop address is configured. Must be an
#: address execution can never reach, since `until` halts the chunk.
NEVER_REACHED = 0xFFFF_FFFE

#: SCB SCR bit 2. With PWR_CR.PDDS also set, a WFI is Standby -- the board is
#: off until the WKUP pin brings it back, which on hardware is a reset.
SCR_SLEEPDEEP = 1 << 2

#: Thumb encodings of the hint instructions Unicorn halts a chunk on.
WFI_T1 = 0xBF30
WFE_T1 = 0xBF20

#: Register names as Capstone prints them, for resolving `blx rN` targets.
REG_BY_NAME = {
    "r0": ac.UC_ARM_REG_R0, "r1": ac.UC_ARM_REG_R1, "r2": ac.UC_ARM_REG_R2,
    "r3": ac.UC_ARM_REG_R3, "r4": ac.UC_ARM_REG_R4, "r5": ac.UC_ARM_REG_R5,
    "r6": ac.UC_ARM_REG_R6, "r7": ac.UC_ARM_REG_R7, "r8": ac.UC_ARM_REG_R8,
    "r9": ac.UC_ARM_REG_R9, "r10": ac.UC_ARM_REG_R10, "r11": ac.UC_ARM_REG_R11,
    "r12": ac.UC_ARM_REG_R12, "ip": ac.UC_ARM_REG_R12, "lr": ac.UC_ARM_REG_LR,
}


class StopReason:
    MAX_INSTRUCTIONS = "instruction limit reached"
    STOP_ADDRESS = "stop address reached"
    BUSY_LOOP = "busy loop detected"
    TIMEOUT = "time limit reached"
    INTERRUPTED = "interrupted"
    RESET = "firmware requested reset"
    ERROR = "emulation error"
    GDB = "stopped by debugger"
    POWERED_OFF = "device powered off"
    SEMIHOSTING_EXIT = "firmware called exit()"
    WATCHPOINT = "watchpoint hit"


@dataclass
class RunOptions:
    max_instructions: int | None = None
    stop_addr: int | None = None
    timeout: float | None = None
    busy_loop_stop: bool = False
    busy_loop_threshold: int = 20000
    #: Instructions executed per chunk, i.e. how often interrupts are checked.
    #: Lower is more faithful, higher is faster.
    interrupt_period: int = 2000
    trace_instructions: bool = False
    #: Map a zero page on access to unmapped memory instead of faulting.
    auto_map: bool = True
    dump_stack: int = 0
    #: Fault at a call into unmapped memory instead of mapping a zero page.
    #: A jump through a bad function pointer otherwise runs on into unrelated
    #: code and dies millions of instructions later, far from the cause.
    trap_bad_dispatch: bool = False
    #: (addr, length) ranges to report reads and writes of.
    watch: tuple = ()
    gdb_port: int | None = None
    gdb_wait: bool = True
    #: Record executed basic blocks to this path. Installs the block hook, so
    #: it costs roughly what --busy-loop-stop costs.
    coverage: str | None = None
    #: Answer `BKPT 0xAB` instead of halting. Costs nothing until firmware
    #: makes a call, since it rides the interrupt hook that already exists.
    semihosting: bool = True
    #: Carry out a firmware-requested reset (AIRCR.SYSRESETREQ) and keep
    #: running from the reset vector, as the chip does. Off by default: the
    #: run then stops with StopReason.RESET, which is what scripts expect.
    follow_reset: bool = False
    #: Deliver undefined instructions, coprocessor/invalid-state faults and
    #: (with auto_map off) bus errors to the firmware's own UsageFault /
    #: BusFault / MemManage / HardFault handlers instead of stopping the run.
    fault_exceptions: bool = False
    #: Jump over loops that only wait (see waitskip.py).  Also off with
    #: STM32EMU_SKIP_WAITS=0 or STM32EMU_FAST=0.
    skip_waits: bool = True


@dataclass
class Stats:
    instructions: int = 0
    blocks: int = 0
    exceptions_taken: int = 0
    started_at: float = 0.0
    elapsed: float = 0.0
    stop_reason: str = ""
    stop_pc: int = 0

    @property
    def rate(self) -> float:
        return self.instructions / self.elapsed if self.elapsed > 0 else 0.0


class Emulator:
    """Drives a :class:`System` and owns the run loop."""

    def __init__(self, system: System, options: RunOptions | None = None):
        self.system = system
        self.uc = system.uc
        self.config: Config = system.config
        self.options = options or RunOptions()
        self.stats = Stats()

        self.machine = system.machine
        self.nvic = system.machine.nvic
        self.systick = system.machine.systick
        self.scb = system.machine.scb
        #: Sees every code and memory hook, this class's and the caller's.
        self.tracker = HookTracker(self.uc)
        self.waits: WaitSkipper | None = None

        #: Virtual cycle counter driving SysTick and the timers.
        self.cycles = 0
        self._counting_blocks = False
        #: Set by a hook that ended the chunk before its instruction count was
        #: used up: how many instructions to charge the clock instead of the
        #: whole chunk, or None for a chunk that ran out normally. An
        #: exception return or semihosting call charges 0 (see run()); a
        #: debugger stop charges 1 -- at least the instruction that got there
        #: ran, and charging 0 would let a budget never run out under a
        #: breakpoint in a loop. Charging the full chunk, as before, advanced
        #: SysTick and DWT.CYCCNT by --interrupt-period on every GDB `stepi`.
        self._chunk_cut: int | None = None
        #: Address the code hook must ignore exactly once, so a resume can
        #: leave the instruction it halted on. See arm_resume_skip().
        self._skip_hook_at: int | None = None
        self._block_insns: dict[int, int] = {}
        self._mapped_on_demand: set[int] = set()
        self._stop_requested: str | None = None
        #: True while step() is executing, so a paused panel's poll() does not
        #: ask to halt a machine that is already halted (which would also
        #: block interrupt delivery for the step).
        self.stepping = False
        #: How many times reset() has run. The first one leaves peripherals
        #: alone -- they are already in their power-on state, and callers set
        #: things up (an `input:` string, a queued byte) before the first run.
        self._resets = 0
        #: Firmware-requested resets carried out under `follow_reset`.
        self.resets_followed = 0
        #: True while _retire_pending_store re-runs a store; see deliver_now.
        self._retiring = False
        #: The `until` Unicorn's translated blocks were compiled against;
        #: see _emu_start.
        self._tb_until: int | None = None
        #: True once the firmware has switched the board off -- either by
        #: releasing the power-hold pin or by entering Standby. Cleared by
        #: reset(), which is what "press power again" does.
        self.powered_off = False
        self.power_off_reason = ""

        self._disassembler = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
        self._disassembler.skipdata = True

        # Busy-loop detection state.
        self._last_block = -1
        self._same_block_count = 0

        #: Extra callbacks run from the pump (framebuffer redraw, GDB polling).
        self.pump_callbacks: list[Callable[[], None]] = []
        #: Breakpoint addresses.  Each carries its OWN address-ranged code
        #: hook - see _sync_breakpoint_hooks.  The GLOBAL per-instruction hook
        #: is for tracing and single-stepping only, and costs 43x.
        self.breakpoints: set[int] = set()
        #: Address of the breakpoint that stopped the run, so a debugger can
        #: say *why* it halted rather than just that it did.
        self.last_breakpoint: int | None = None
        self._single_step = False
        self._code_hook = None
        #: breakpoint address -> its ranged UC_HOOK_CODE handle.
        self._bp_hooks: dict[int, int] = {}
        self._watchpoints_installed = False
        #: (addr, length, kind) -> Unicorn hook handles, for GDB watchpoints.
        self._watchpoint_hooks: dict[tuple[int, int, str], list] = {}
        #: (addr, kind, value) of the watchpoint that stopped the run.
        self.last_watchpoint: tuple | None = None
        #: Watchpoint hooks only stop the run while armed; see
        #: _step_over_watchpoint for why they are ever disarmed.
        self._watch_armed = True
        self._watch_resume = False
        #: Basic-block recorder, or None. Set up by install_hooks().
        self.coverage = None

        from .semihosting import Semihosting

        #: Answers `BKPT 0xAB`. Always constructed -- it holds the captured
        #: output, which a test wants to read whether or not anything was
        #: written -- but it does nothing unless firmware makes a call.
        self.semihosting = Semihosting(self, self.options.semihosting)
        #: Attached debuggers. Either may halt the run loop; see run().
        self.gdb = None
        self.gui = None

        system.clock = self
        self._install_power_hold()
        self._load_symbols()
        self._power_on_state = self._capture_power_on_state()
        if self.options.skip_waits and speed.enabled("waits"):
            self.waits = WaitSkipper(self)

    @property
    def tracked_hooks(self) -> int:
        """Code and memory hooks installed by somebody other than this class."""
        own = len(self._bp_hooks) + (self._code_hook is not None) + self._counting_blocks
        own += sum(len(h) for h in self._watchpoint_hooks.values())
        own += 2 * len(self.options.watch) if self._watchpoints_installed else 0
        return max(0, len(self.tracker.hooks) - own)

    def speed_report(self) -> str:
        """Which speed-ups are on, and what is slowing this run."""
        return speed.report(self)

    def _capture_power_on_state(self) -> dict:
        """Every peripheral and the core blocks as built, for reset() to put
        back. The snapshot walk already knows how to capture a peripheral's
        state generically; a reset is a restore to the moment of power-on."""
        from .snapshot import capture_object

        machine = self.machine
        return {
            "peripherals": {p.name: capture_object(p) for p in machine.bus},
            "nvic": capture_object(machine.nvic),
            "systick": capture_object(machine.systick),
            "scb": capture_object(machine.scb),
        }

    # -- setup --------------------------------------------------------------

    def _load_symbols(self) -> None:
        """Optional symbol table, for naming addresses in reports."""
        from .symbols import Symbols

        self.symbols = Symbols()
        spec = self.config.cpu.symbols
        if not spec:
            return
        from .symbols import load as load_symbols

        path = self.config.resolve_path(spec)
        if not path.is_file():
            log.warning("symbols: %s not found (resolved from %r)", path, spec)
            return
        try:
            self.symbols = load_symbols(path)
        except Exception as exc:
            log.warning("could not load symbols from %s: %s", path, exc)

    def where(self, addr: int) -> str:
        """``0x08000f0e (uart_write+0x1a)`` when symbols are loaded."""
        return self.symbols.annotate(addr)

    def _install_power_hold(self) -> None:
        """Watch the self-latching power circuit, if the board declares one."""
        power = self.config.peripherals.power
        self.power = power
        self._hold_armed = False
        if not power.hold_pin:
            return

        port, pin = parse_pin(power.hold_pin)
        name = power.hold_pin

        def on_hold_write(sys, level: bool) -> None:
            if level == power.hold_level:
                # Firmware has taken hold of its own supply; only now does
                # letting go mean anything.
                self._hold_armed = True
            elif self._hold_armed:
                self.power_off(f"firmware released the power-hold pin {name}")

        self.machine.gpio.add_write_callback(port, pin, on_hold_write)
        log.debug("power hold on %s (active %s)", name, "high" if power.hold_level else "low")

    def install_hooks(self) -> None:
        uc = self.uc
        uc.hook_add(UC_HOOK_INTR, self._on_interrupt)
        uc.hook_add(
            UC_HOOK_MEM_READ_UNMAPPED | UC_HOOK_MEM_WRITE_UNMAPPED | UC_HOOK_MEM_FETCH_UNMAPPED,
            self._on_unmapped,
        )
        if self.options.coverage:
            from .coverage import Coverage

            self.coverage = Coverage(self.config, self.options.coverage)

        # Only pay for a block hook if something actually needs one. Without
        # it, instruction counts come from the chunk size in run(). Busy-loop
        # detection and coverage share the one hook rather than adding two.
        if self.options.busy_loop_stop or self.coverage is not None:
            self.enable_block_hook()
        if self.options.trace_instructions:
            self.enable_code_hook()
        self._install_watchpoints()

    def _install_watchpoints(self) -> None:
        """Report every read and write of the addresses asked for.

        Hooked over the range rather than globally, so an unwatched board pays
        nothing and a watched one pays only for the range it named.
        """
        if self._watchpoints_installed:
            return
        self._watchpoints_installed = True
        for start, length in self.options.watch:
            end = start + max(length, 1) - 1
            uc = self.uc

            def on_access(uc_, access, address, size, value, ud,
                          _s=start, _e=end):
                pc = uc_.reg_read(ac.UC_ARM_REG_PC)
                if access in (UC_MEM_WRITE, UC_MEM_WRITE_PROT):
                    log.warning(
                        "watch: write %s size %d = 0x%08x from pc=%s",
                        self.where(address), size, value, self.where(pc),
                    )
                else:
                    try:
                        # A peek, not mem_read: over MMIO the latter runs the
                        # peripheral's read handler a second time, so watching
                        # USART DR used to hand the firmware the byte after
                        # the one it was reading.
                        current = int.from_bytes(
                            self.system.peek_memory(address, size), "little")
                    except UcError:
                        current = 0
                    log.warning(
                        "watch: read  %s size %d -> 0x%08x from pc=%s",
                        self.where(address), size, current, self.where(pc),
                    )

            uc.hook_add(UC_HOOK_MEM_READ, on_access, begin=start, end=end)
            uc.hook_add(UC_HOOK_MEM_WRITE, on_access, begin=start, end=end)
            log.info("watching 0x%08x..0x%08x", start, end)

    def _flush_translation_cache(self) -> None:
        """Throw away Unicorn's translated blocks.

        *** A HOOK ADDED AFTER A BLOCK HAS BEEN TRANSLATED DOES NOT FIRE
        FOR THAT BLOCK. ***  Unicorn bakes the hook calls into the
        translation, so `uc_hook_add` only affects code translated after
        it; anything already in the TB cache keeps running the old, un-
        hooked version.  A one-block, hook-after-run reproduction is in
        `tests/test_breakpoint_after_execution.py`.

        The failure is silent and it is exactly backwards from what a
        debugger user expects: a breakpoint on code that has NEVER run
        works, and one on the function you have been watching go past for
        the last ten minutes does nothing at all.

        Flushing is cheap and rare - only when a hook is installed or
        removed, not per breakpoint (the per-instruction hook is global and
        tests the breakpoint SET, so adding one to a live hook needs no
        flush).

        WATCHPOINTS DO NOT NEED IT and deliberately do not call it: Unicorn
        checks MEMORY hooks at run time rather than baking them into the
        block, so `set_watchpoint` after the store has already executed
        works.  Measured, not assumed - the same reproduction file has the
        case, and a flush was added there and taken back out when it turned
        out to gate nothing.
        """
        try:
            self.uc.ctl_flush_tb()
        except Exception:               # pragma: no cover - old unicorn
            log.warning("cannot flush the TB cache: a hook installed now "
                        "will not fire for code that has already run")

    @property
    def single_step(self) -> bool:
        return self._single_step

    @single_step.setter
    def single_step(self, value: bool) -> None:
        """*** SETTING THIS ARMS THE GLOBAL HOOK ITSELF. ***

        Stepping needs to stop at the NEXT instruction, wherever it is, so it
        is the one consumer that genuinely needs per-instruction reach.  It
        used to get that for free because a breakpoint installed the global
        hook too; now that breakpoints are ranged it has to ask, and a caller
        that only sets the flag would step forever without moving - which is
        exactly the "stepi never advances" failure arm_resume_skip was written
        for, arriving by a different route.  gdbserver._resume already calls
        enable_code_hook(); this makes that belt-and-braces rather than load-
        bearing.

        Clearing it does NOT remove the hook: _on_instruction clears the flag
        from inside the callback, and deleting a hook while it is running is
        not worth the risk.  disable_code_hook() reclaims it later.
        """
        self._single_step = bool(value)
        if self._single_step:
            self.enable_code_hook()

    def _sync_breakpoint_hooks(self) -> None:
        """One ADDRESS-RANGED code hook per breakpoint.

        *** A GLOBAL `UC_HOOK_CODE` COSTS 43x, A RANGED ONE 1.84x. ***
        Measured over 40 M instructions: 82.3 Minstr/s with
        no hooks, 1.9 with one global hook, 44.9 with one hook scoped to the
        breakpoint's own address.  Unicorn bakes the call into the translated
        block, so a hook with `begin`/`end` set costs the blocks that contain
        that address and nothing else.

        A long `run_to` would otherwise call into Python on every one of its
        instructions.

        THE GLOBAL HOOK WINS WHEN IT IS INSTALLED, and the ranged ones come
        out.  Both firing for one address would call `_on_instruction` twice,
        and the second call would consume the `_skip_hook_at` exemption the
        first one just cleared - which is precisely the "continue never leaves
        the line" bug `arm_resume_skip` exists to prevent.
        """
        want = set() if self._code_hook is not None else set(self.breakpoints)
        for addr in [a for a in self._bp_hooks if a not in want]:
            try:
                self.uc.hook_del(self._bp_hooks.pop(addr))
            except Exception:
                self._bp_hooks.pop(addr, None)
            # NO FLUSH ON THE WAY OUT - same reasoning as disable_code_hook:
            # a stale block calling a deleted hook is harmless, and flushing
            # here would re-translate the world on every run_to.
        added = False
        for addr in want - set(self._bp_hooks):
            self._bp_hooks[addr] = self.uc.hook_add(
                UC_HOOK_CODE, self._on_instruction, begin=addr, end=addr)
            added = True
        if added:
            self._flush_translation_cache()

    def enable_code_hook(self) -> None:
        """Install the GLOBAL per-instruction hook (tracing, stepping).

        Breakpoints do NOT need this and must not ask for it - they get a
        ranged hook each from _sync_breakpoint_hooks, at 1/24th the cost.
        """
        if self._code_hook is None:
            self._code_hook = self.uc.hook_add(UC_HOOK_CODE, self._on_instruction)
            self._sync_breakpoint_hooks()   # drop the ranged ones: see above
            self._flush_translation_cache()
            log.debug("per-instruction hook enabled")

    def disable_code_hook(self) -> None:
        """Remove it again once nothing needs it.

        Worth doing: MEASURED at 43x - so a GDB detach or the end of a step should hand that
        back rather than leaving the board slow for the rest of the session.

        Any breakpoints still set get their ranged hooks back on the way out,
        because the global hook was covering them while it was installed.
        """
        if self._code_hook is None:
            return
        # `self.breakpoints` is deliberately NOT consulted: breakpoints have
        # their own ranged hooks now, so they must not keep the 43x global
        # hook alive.  Only tracing and stepping need per-instruction reach.
        if self.single_step or self.options.trace_instructions:
            return
        try:
            self.uc.hook_del(self._code_hook)
        except Exception:
            return          # keep the hook rather than risk an inconsistent state
        self._code_hook = None
        # NO FLUSH ON THE WAY OUT, deliberately.  A stale block that still
        # calls a deleted hook is harmless - `_on_instruction` tests
        # `self.breakpoints` - whereas a flush here would re-translate the
        # world on every `run_to`, which sets a breakpoint and clears it.
        log.debug("per-instruction hook removed")
        self._sync_breakpoint_hooks()

    # -- breakpoints --------------------------------------------------------

    def set_breakpoint(self, addr: int, quiet: bool = False) -> int:
        """Break when execution reaches `addr`. Returns the address used.

        `quiet` logs at debug rather than info: GDB re-inserts every
        breakpoint on each resume and removes it on each stop, so at info
        level a stepping session is a wall of set/cleared lines.
        """
        addr &= ~1          # Thumb bit is not part of the address
        self.breakpoints.add(addr)
        self._sync_breakpoint_hooks()
        log.log(logging.DEBUG if quiet else logging.INFO,
                "breakpoint set at %s", self.where(addr))
        return addr

    def clear_breakpoint(self, addr: int, quiet: bool = False) -> bool:
        """Remove one. True if it was set."""
        addr &= ~1
        if addr not in self.breakpoints:
            return False
        self.breakpoints.discard(addr)
        log.log(logging.DEBUG if quiet else logging.INFO,
                "breakpoint cleared at %s", self.where(addr))
        self._sync_breakpoint_hooks()
        return True

    def toggle_breakpoint(self, addr: int) -> bool:
        """Flip one. Returns True if it is now set."""
        if self.clear_breakpoint(addr):
            return False
        self.set_breakpoint(addr)
        return True

    def clear_breakpoints(self) -> None:
        self.breakpoints.clear()
        self.last_breakpoint = None
        self._sync_breakpoint_hooks()
        log.info("all breakpoints cleared")

    # -- watchpoints --------------------------------------------------------

    def set_watchpoint(self, addr: int, length: int = 4, kind: str = "write") -> bool:
        """Stop when `addr` is written, read, or either.

        `kind` is ``"write"``, ``"read"`` or ``"access"``, matching GDB's
        ``watch`` / ``rwatch`` / ``awatch``.

        Unlike ``--watch``, which logs and carries on, this halts the run, so
        a debugger can look at who did it. Both are Unicorn memory hooks
        installed *over the named range only* -- a board with no watchpoints
        pays nothing, and one with a watchpoint pays only on that range.
        """
        key = (addr, max(length, 1), kind)
        if key in self._watchpoint_hooks:
            return False
        end = addr + max(length, 1) - 1

        # GDB matches a stop reply against the watchpoint it asked for, so the
        # tag has to name the *registered* kind, not the access that happened:
        # an `awatch` reporting `watch:` would not be recognised.
        tag = {"write": "watch", "read": "rwatch", "access": "awatch"}[kind]

        def on_hit(uc_, access, address, size, value, ud, _tag=tag):
            if not self._watch_armed:
                return
            written = access in (UC_MEM_WRITE, UC_MEM_WRITE_PROT)
            self.last_watchpoint = (address, _tag, value)
            self._watch_resume = True
            self._chunk_cut = 1
            log.info(
                "watchpoint: %s %s size %d from pc=%s",
                "write" if written else "read", self.where(address), size,
                self.where(uc_.reg_read(ac.UC_ARM_REG_PC)),
            )
            self._stop(StopReason.WATCHPOINT)

        handles: list = []
        if kind in ("write", "access"):
            handles.append(self.uc.hook_add(UC_HOOK_MEM_WRITE, on_hit, begin=addr, end=end))
        if kind in ("read", "access"):
            handles.append(self.uc.hook_add(UC_HOOK_MEM_READ, on_hit, begin=addr, end=end))
        if not handles:
            raise ValueError(f"unknown watchpoint kind {kind!r}")
        self._watchpoint_hooks[key] = handles
        log.info("%s watchpoint set on %s+%d", kind, self.where(addr), max(length, 1))
        return True

    def clear_watchpoint(self, addr: int, length: int = 4, kind: str = "write") -> bool:
        key = (addr, max(length, 1), kind)
        handles = self._watchpoint_hooks.pop(key, None)
        if handles is None:
            return False
        for handle in handles:
            try:
                self.uc.hook_del(handle)
            except Exception:
                pass
        log.info("%s watchpoint cleared on 0x%08x", kind, addr)
        return True

    @property
    def watchpoints(self) -> list[tuple[int, int, str]]:
        return list(self._watchpoint_hooks)

    def resolve_location(self, where: int | str) -> int:
        """An address, or a symbol name when a symbol table is loaded.

        Raising with the near misses listed beats returning None: a mistyped
        symbol otherwise silently becomes "no breakpoint" and the run sails
        past the thing you wanted to look at.
        """
        if isinstance(where, int):
            return where & ~1
        text = where.strip()
        try:
            return int(text, 0) & ~1
        except ValueError:
            pass
        addr = self.symbols.resolve(text)
        if addr is not None:
            return addr
        near = [n for n, _ in self.symbols.matching(text)][:8]
        hint = f"; did you mean {', '.join(near)}?" if near else ""
        raise KeyError(f"no symbol named {text!r}{hint}")

    # -- initial state ------------------------------------------------------

    def _rcc(self):
        from .peripherals.rcc import RccBase

        return next((p for p in self.machine.bus if isinstance(p, RccBase)), None)

    def _reset_core_state(self, keep_backup: bool) -> None:
        """Put the core, NVIC, SysTick, SCB and every peripheral back to their
        power-on state.

        reset() used to write SP and PC and nothing else, so a reset taken
        inside a handler left `nvic.stack` and IPSR saying "in SysTick" --
        blocking every equal-or-lower-priority exception for good -- and the
        common shutdown sequence `cpsid i; ... wfi` followed by Power left
        the rebooted firmware with PRIMASK set, which CMSIS startup never
        clears. External devices (SPI flash contents, a card in the field)
        are deliberately not touched: an MCU reset does not reach them.
        """
        from .snapshot import apply_object

        saved = self._power_on_state
        for periph in self.machine.bus:
            if keep_backup and getattr(periph, "backup_domain", False):
                continue
            state = saved["peripherals"].get(periph.name)
            if state is not None:
                apply_object(periph, state)
        apply_object(self.nvic, saved["nvic"])
        apply_object(self.systick, saved["systick"])
        apply_object(self.scb, saved["scb"])
        self.nvic.redirect_pc = None

        uc = self.uc
        # CONTROL first: it selects which stack SP aliases.
        uc.reg_write(ac.UC_ARM_REG_CONTROL, 0)
        uc.reg_write_batch((
            (ac.UC_ARM_REG_PRIMASK, 0),
            (ac.UC_ARM_REG_FAULTMASK, 0),
            (ac.UC_ARM_REG_BASEPRI, 0),
            (ac.UC_ARM_REG_XPSR, 0x0100_0000),     # Thumb, IPSR 0
            (ac.UC_ARM_REG_LR, 0xFFFF_FFFF),
            (ac.UC_ARM_REG_PSP, 0),
        ))
        self._watch_resume = False
        self._skip_hook_at = None
        self.last_watchpoint = None

    def reset(self, cause: str = "pin") -> int:
        """Load SP and PC from the vector table. Returns the reset PC.

        Every reset after the first also returns the core and peripherals to
        their power-on state (see _reset_core_state). The first leaves them
        alone because they already are, and callers stage things -- a board's
        `input:`, a byte pushed from a test -- before the first run.

        `cause` is what firmware finds in RCC_CSR afterwards: "power" (a cold
        start: POR flags), "pin" (NRST: the panel's Reset, `monitor reset`),
        or "software" (SYSRESETREQ). Firmware that branches on why it reset
        -- a bootloader deciding whether to stay -- reads exactly this.
        """
        if self._resets:
            rcc = self._rcc()
            flags = rcc.reset_flags() if rcc is not None else 0
            self._reset_core_state(keep_backup=cause != "power")
            if rcc is not None and cause != "power":
                # The flags survive a system reset (only RMVF or a power cycle
                # clears them), and NRST is asserted for any non-power reset.
                rcc.set_reset_flags(flags | rcc.PINRSTF
                                    | (rcc.SFTRSTF if cause == "software" else 0))
        self._resets += 1
        # A requested reset is being carried out; without clearing it every
        # later run() returned "firmware requested reset" having run nothing.
        self.system.reset_requested = False
        cfg = self.config
        vt = cfg.vector_table
        initial_sp = cfg.cpu.initial_sp
        reset_pc = cfg.cpu.reset_pc

        if initial_sp is None:
            initial_sp = int.from_bytes(self.uc.mem_read(vt, 4), "little")
        if reset_pc is None:
            reset_pc = int.from_bytes(self.uc.mem_read(vt + 4, 4), "little")

        if initial_sp == 0 or initial_sp == 0xFFFF_FFFF:
            log.warning(
                "vector table at 0x%08x has an implausible initial SP (0x%08x); "
                "is cpu.vector_table right?", vt, initial_sp,
            )

        self.uc.reg_write(ac.UC_ARM_REG_SP, initial_sp)
        self.uc.reg_write(ac.UC_ARM_REG_MSP, initial_sp)
        self.uc.reg_write(ac.UC_ARM_REG_PC, reset_pc)

        for periph in self.machine.bus:
            periph.reset(self.system)

        # Attached devices get reset() too (see devices/base.py), after the
        # peripherals, so a device may read peripheral state from inside its own reset.
        for device in self.machine.devices:
            device.reset(self.system)

        log.info(
            "reset: vector table 0x%08x, SP=0x%08x, PC=0x%08x", vt, initial_sp, reset_pc
        )
        return reset_pc

    # -- hooks --------------------------------------------------------------

    def _instructions_in_block(self, addr: int, size: int) -> int:
        n = self._block_insns.get(addr)
        if n is not None:
            return n
        try:
            code = self.uc.mem_read(addr, size)
            n = sum(1 for _ in self._disassembler.disasm(bytes(code), addr))
        except Exception:
            n = max(1, size // 2)
        if n == 0:
            n = max(1, size // 2)
        self._block_insns[addr] = n
        return n

    def _on_block(self, uc, address, size, user_data):
        """Only installed for busy-loop detection; keep it cheap.

        The question being answered is "is *thread mode* stuck?", so blocks
        executed inside an exception handler are ignored rather than resetting
        the counter. Otherwise a firmware with a running SysTick -- which is
        most firmware -- could never be detected as idle, because the periodic
        interrupt keeps interrupting the run of identical blocks.
        """
        self.stats.blocks += 1
        if self.coverage is not None:
            self.coverage.add(address, size)
        if self.nvic.stack:
            return
        if address == self._last_block:
            # Only busy-loop detection cares how long we have been here, but
            # the address itself is worth keeping either way: report_call_site
            # prints it when a fault follows a plain `bx`, which leaves no LR.
            self._same_block_count += 1
            if (self.options.busy_loop_stop
                    and self._same_block_count >= self.options.busy_loop_threshold):
                self._chunk_cut = 1
                self._stop(StopReason.BUSY_LOOP)
        else:
            self._last_block = address
            self._same_block_count = 0

    def pump(self, elapsed: int) -> None:
        """Advance time-driven peripherals and deliver pending interrupts."""
        self.cycles += elapsed
        self.stats.instructions += elapsed

        self.systick.tick(elapsed)
        if self.machine.bus.tickers:
            self.machine.bus.tick(self.system, elapsed)

        for cb in self.pump_callbacks:
            cb()

        if self.gdb is not None:
            self.gdb.poll()
        if self.gui is not None:
            self.gui.poll()

        # A pending stop of ANY kind outranks interrupt delivery, the way a
        # real debug halt does. Taking an exception here would push a frame
        # and move PC to the handler, so a breakpoint that happened to
        # coincide with a SysTick would report the handler's address rather
        # than the breakpoint's -- and an `exit()` would report its stop_pc
        # (and leave a snapshot) inside the SysTick handler. For a debugger
        # stop the interrupt stays pending and is delivered on resume.
        if self._stop_requested:
            return

        # Note for anyone tempted to land `nvic.redirect_pc` in the register
        # file here, on the grounds that `take_exception` stacks the PC it
        # reads there: it is already correct on both paths that set it.
        # `exception_return` writes the popped PC through `_pop_frame`, and a
        # semihosting call leaves the register on the halfword *after* the
        # `bkpt`, which is the resume address. Tried it, could not construct a
        # case it changed, took it back out.
        # A skipped wait has to be real before its frame is stacked.
        if self.waits is not None and self.nvic.pending & self.nvic.enabled:
            self.waits.sync()
        if self.nvic.pump(self.system):
            self.stats.exceptions_taken += 1

    def _on_instruction(self, uc, address, size, user_data):
        if self.options.trace_instructions:
            log.debug("%s", self.disassemble(address))
        if address == self._skip_hook_at:
            # The instruction we are resuming *from*. It has to run before
            # anything can stop us again -- see `arm_resume_skip`.
            self._skip_hook_at = None
            return
        if address in self.breakpoints:
            self.last_breakpoint = address
            self._chunk_cut = 1
            self._stop(StopReason.GDB)
            return
        if self.single_step:
            self.single_step = False
            self._chunk_cut = 1
            self._stop(StopReason.GDB)

    def arm_resume_skip(self) -> None:
        """Exempt the instruction at PC from the code hook, once.

        Every resume out of a debugger halt needs this, and for one reason:
        `UC_HOOK_CODE` fires *before* an instruction executes. So on resuming
        from a halt at address X the hook fires at X again, and

        * if X holds a breakpoint it reports the same breakpoint, so
          `continue` never leaves the line;
        * if we are single-stepping it stops before X runs, so `stepi` never
          advances at all -- the PC and every register are exactly as they
          were, which reads as the target being frozen.

        The second one had been true since single-stepping was written. The
        suite missed it because its own RSP client asserted that a stop reply
        *arrived*, not that anything moved; real GDB shows five `stepi`s in a
        row reporting the same source line and the same PC, which is what
        finally made it obvious.

        This is the mirror image of `_step_over_watchpoint`, which exists
        because Unicorn's *memory* hooks fire during the access rather than
        before it -- there the instruction has already run and must not be
        repeated, here it has not run and must not be skipped.
        """
        self._skip_hook_at = self.uc.reg_read(ac.UC_ARM_REG_PC) & ~1

    def _on_interrupt(self, uc, intno, user_data):
        # Whatever this turns out to be, the chunk is ending early -- see the
        # accounting in run().
        self._chunk_cut = 0
        if intno == EXCP_EXCEPTION_EXIT:
            self.nvic.exception_return(self.system)
            uc.emu_stop()
            return

        pc = uc.reg_read(ac.UC_ARM_REG_PC)
        name = EXCP_NAMES.get(intno, f"exception {intno}")
        if intno == EXCP_SWI:
            self._take_svc()
            uc.emu_stop()
            return
        if intno == EXCP_BKPT:
            # `BKPT 0xAB` is a semihosting call, not a debugger trap. Any
            # other immediate is firmware asking to be stopped, so it still
            # halts -- telling them apart means reading the immediate back
            # out of memory, since Unicorn reports both the same way.
            if self.semihosting.enabled and self.semihosting.is_semihosting_call(pc):
                resume = self.semihosting.handle(pc)
                if resume is not None:
                    # Same path exception entry uses: the run loop restarts
                    # the chunk at `resume | 1`, which is what keeps us in
                    # Thumb state.
                    self.nvic.redirect_pc = resume
                uc.emu_stop()
                return
            log.info("BKPT at 0x%08x", pc)
            self._stop(StopReason.GDB)
            uc.emu_stop()
            return

        usage = {EXCP_UDEF: self.UFSR_UNDEFINSTR, EXCP_NOCP: self.UFSR_NOCP,
                 EXCP_INVSTATE: self.UFSR_INVSTATE}
        if self.options.fault_exceptions and intno in usage:
            from .peripherals.core import EXC_USAGEFAULT

            self._deliver_fault(EXC_USAGEFAULT, usage[intno], f"UsageFault ({name})")
            uc.emu_stop()
            return

        log.error("%s at pc=%s", name, self.where(pc))
        self.report_call_site()
        self.dump_context()
        self._stop(StopReason.ERROR)
        uc.emu_stop()

    def _take_svc(self) -> None:
        """SVC is *synchronous*: its handler runs before the next instruction.

        It used to be merely pended, so the handler ran at the next chunk
        boundary -- up to `--interrupt-period` instructions later, with the
        frame stacked at wherever thread code had got to. `svc; mov r1, r0`
        read the old r0, and dispatchers that decode the SVC number with
        `ldrb [stacked_pc, #-2]` (RTX, most syscall layers) decoded the wrong
        instruction. QEMU leaves PC on the instruction after the `svc`, which
        is exactly the return address the frame needs.

        An SVC that cannot be taken -- PRIMASK set, or issued from a handler
        of equal or higher priority -- escalates to HardFault with
        HFSR.FORCED, as on hardware. If even that cannot be taken the core
        would lock up, which here is an error stop.
        """
        from .peripherals.core import EXC_SVCALL

        self._raise_synchronous(EXC_SVCALL, "SVC")

    def _raise_synchronous(self, exc: int, what: str) -> bool:
        """Take a synchronous exception now, escalating as the core does.

        A configurable exception (SVCall, or a fault whose SHCSR enable is
        set) is taken if it can preempt; otherwise -- masked, disabled, or at
        or below the current priority -- it escalates to HardFault with
        HFSR.FORCED. If even HardFault cannot preempt the core would lock up,
        which here is an error stop. False when the run has to stop.
        """
        from .peripherals.core import EXC_HARDFAULT

        nvic = self.nvic
        takeable = (exc == EXC_HARDFAULT or nvic.enabled & (1 << exc))
        if takeable and nvic.can_preempt(self.system, exc):
            nvic.pend(exc)
        elif nvic.can_preempt(self.system, EXC_HARDFAULT):
            if exc != EXC_HARDFAULT:
                log.warning("%s cannot be taken (disabled, masked or at equal "
                            "priority): escalating to HardFault", what)
                self.scb.hfsr |= 1 << 30            # FORCED
            nvic.pend(EXC_HARDFAULT)
        else:
            log.error("%s at a priority that cannot escalate: lockup at pc=%s",
                      what, self.where(self.uc.reg_read(ac.UC_ARM_REG_PC)))
            self._stop(StopReason.ERROR)
            return False
        if nvic.pump(self.system):
            self.stats.exceptions_taken += 1
        return True

    #: CFSR bits (UFSR lives in the top half) for the faults Unicorn reports.
    UFSR_UNDEFINSTR = 1 << 16
    UFSR_INVSTATE = 1 << 17
    UFSR_NOCP = 1 << 19
    BFSR_IBUSERR = 1 << 8
    BFSR_PRECISERR = 1 << 9
    BFSR_BFARVALID = 1 << 15
    MMFSR_IACCVIOL = 1 << 0

    def _deliver_fault(self, exc: int, cfsr_bits: int, what: str,
                       bfar: int | None = None) -> bool:
        """Record a fault in CFSR (and BFAR) and hand it to the firmware.

        Only with `fault_exceptions`: by default a fault stops the run with a
        report, which is what reverse-engineering wants. Firmware with its
        own crash logger or recovery path wants the handler to run instead.
        The stacked PC is the faulting instruction, as the architecture
        specifies for these faults.
        """
        self.scb.cfsr |= cfsr_bits
        if bfar is not None:
            self.scb.bfar = bfar & 0xFFFF_FFFF
        log.warning("delivering %s to the firmware at pc=%s", what,
                    self.where(self.uc.reg_read(ac.UC_ARM_REG_PC)))
        return self._raise_synchronous(exc, what)

    def _on_unmapped(self, uc, access, address, size, value, user_data):
        page = address & ~(PAGE_SIZE - 1)
        fetch = access in (UC_MEM_FETCH, UC_MEM_FETCH_UNMAPPED, UC_MEM_FETCH_PROT)
        #: For fault delivery: what the access that is about to fail touched.
        self._fault_address = address

        if fetch and self.options.trap_bad_dispatch:
            # A fetch from unmapped memory means the core branched somewhere
            # that does not exist -- a bad function pointer or vtable entry.
            # Report it where it happened rather than letting it run on.
            log.error("bad dispatch: branched to unmapped %s", self.where(address))
            self.report_call_site()
            self.dump_context()
            self._stop(StopReason.ERROR)
            uc.emu_stop()
            return False

        if page not in self._mapped_on_demand:
            self._mapped_on_demand.add(page)
            pc = uc.reg_read(ac.UC_ARM_REG_PC)
            log.warning(
                "%s of unmapped memory %s (size %d) from pc=%s%s",
                "fetch" if fetch else "access",
                self.where(address), size, self.where(pc),
                " -- mapping a zero page and continuing" if self.options.auto_map else "",
            )
            if fetch:
                self.report_call_site()
        if not self.options.auto_map:
            return False
        try:
            uc.mem_map(page, PAGE_SIZE, UC_PROT_ALL)
        except UcError:
            return False
        return True  # retry the access

    # -- control ------------------------------------------------------------

    def _stop(self, reason: str) -> None:
        self._stop_requested = reason
        self.uc.emu_stop()

    def request_stop(self, reason: str = StopReason.INTERRUPTED) -> None:
        self._stop(reason)

    #: `_chunk_cut` value for a chunk ended so a pended exception is taken:
    #: charge half the chunk (see _charge).
    CUT_FOR_DELIVERY = -1

    def deliver_now(self) -> None:
        """End the chunk so the pump takes a just-pended exception at once.

        How many instructions the chunk had run is unknowable -- Unicorn does
        not say -- so it is charged HALF, the unbiased estimate. Charging 0
        (the exception-return rule) would freeze the clock under a task that
        yields in a loop: every pass cuts a chunk, nothing is ever charged,
        and the SysTick that would end the loop never comes.
        """
        if self._retiring:
            return          # re-running the store that already asked
        if self._chunk_cut is None:
            self._chunk_cut = self.CUT_FOR_DELIVERY
        self.uc.emu_stop()

    def _retire_pending_store(self) -> None:
        """Finish the instruction a delivery cut stopped inside.

        Stopping from an MMIO callback leaves PC ON the store that pended the
        exception -- its write has landed but the instruction has not retired
        -- so an exception taken there returns into the store, which pends
        again, for ever. Same shape as `_step_over_watchpoint`, same answer:
        run that one instruction again with delivery disarmed. The registers
        it writes (ISPR, STIR, ICSR's SET bits) are idempotent, and
        re-executing rather than skipping keeps the rest of an `stm` or a
        writeback addressing mode.
        """
        pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
        self._retiring = True
        try:
            self._emu_start(pc, NEVER_REACHED, 1)
        except UcError as exc:
            self._handle_uc_error(exc)
        finally:
            self._retiring = False

    def _charge(self, cut: int | None, ran_at_most: int) -> int:
        """Instructions to charge the clock for a chunk of `ran_at_most`."""
        if cut is None:
            return ran_at_most
        if cut == self.CUT_FOR_DELIVERY:
            return max(1, ran_at_most // 2)
        return min(cut, ran_at_most)

    def _emu_start(self, pc: int, until: int, count: int) -> None:
        """`uc.emu_start` in Thumb state, keeping `until` honest.

        *** UNICORN BAKES THE `until` CHECK INTO TRANSLATED BLOCKS. ***  A
        block translated while `until` was one address keeps that address's
        check (or lack of one) when the next emu_start asks for another, so a
        stop address set after the code had already run never fired inside a
        chunk, and one cleared kept firing. Found by stepping off a stop
        address: the one-instruction step retranslated that block with no
        check, and the following chunks sailed straight past it. Flushing on
        change is cheap because the value almost never changes.
        """
        if until != self._tb_until:
            if self._tb_until is not None:
                self._flush_translation_cache()
            self._tb_until = until
        self.uc.emu_start(pc | 1, until, 0, count)

    def _step_over_watchpoint(self, pc: int, until: int) -> int:
        """Execute one instruction with the watchpoints disarmed.

        Unicorn's memory hooks fire *during* the access, and stopping there
        leaves PC on the instruction that did it -- the store has committed,
        but it has not retired. Resuming would therefore re-execute it, hit
        the same watchpoint again, and never move: `continue` in GDB would
        appear to hang on the same line forever.

        So the first instruction after a watchpoint stop runs with the hooks
        inert. It is the same instruction that already ran, which is why the
        step must not be counted as new work by anything watching the clock --
        pump() is still called, because a chunk boundary is a chunk boundary.
        """
        self._watch_resume = False
        self._watch_armed = False
        self._chunk_cut = None
        try:
            self._emu_start(pc, until, 1)
        except UcError as exc:
            self._handle_uc_error(exc)
        finally:
            self._watch_armed = True
        self._skip_hook_at = None
        cut, self._chunk_cut = self._chunk_cut, None
        if cut == self.CUT_FOR_DELIVERY:
            self._retire_pending_store()
        self.pump(self._charge(cut, 1))
        if self.nvic.redirect_pc is not None:
            redirect, self.nvic.redirect_pc = self.nvic.redirect_pc, None
            # Into the register file as well, for the same reason the main
            # loop does it: the budget check that follows can end the run,
            # and the next run() resumes from reg_read(PC). Returning the
            # handler address only in a local left the frame stacked and the
            # exception active with PC back in thread code -- after which the
            # board never took an equal-or-lower-priority interrupt again.
            self.uc.reg_write(ac.UC_ARM_REG_PC, redirect)
            return redirect
        return self.uc.reg_read(ac.UC_ARM_REG_PC)

    def step(self, count: int = 1) -> int:
        """Execute exactly `count` instructions and return the new PC.

        Only valid while the emulator is halted (from a debugger's halt loop).
        Uses Unicorn's own instruction count rather than a code hook, so
        stepping costs nothing when it is not being used.
        """
        # A step is not a stop. Anything asking to halt while it runs -- the
        # panel's poll() requests one on every pump while paused, a
        # breakpoint landed on -- is consumed here, because the caller is
        # already halted. Left in place it was read by the run loop's first
        # check after Resume, which ended the whole session: in `--gui`,
        # Step followed by Run exited the process. Terminal reasons
        # (exit(), a fault, power-off) survive so the run still ends.
        saved = self._stop_requested
        self._stop_requested = None
        self.stepping = True
        try:
            pc = self._step(count)
        finally:
            self.stepping = False
            if self._stop_requested in (None, StopReason.GDB, StopReason.WATCHPOINT,
                                        StopReason.BUSY_LOOP):
                self._stop_requested = saved
        return pc

    def _step(self, count: int) -> int:
        pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
        if self._watch_resume:
            # Stepping out of a watchpoint stop has the same problem a resume
            # does, and the same answer.
            pc = self._step_over_watchpoint(pc, NEVER_REACHED)
            count -= 1
            if count <= 0:
                return pc
        # A step must leave the instruction it is standing on, whether that
        # is a breakpoint or just where the last step finished.
        self.arm_resume_skip()
        self._chunk_cut = None
        try:
            self._emu_start(pc, NEVER_REACHED, count)
        except UcError as exc:
            log.error("error while stepping at pc=0x%08x: %s", pc, exc)
        self._skip_hook_at = None
        # Charge the clock only for a step that ran to completion -- a
        # breakpoint part-way through a `step(n)` ran fewer.
        cut, self._chunk_cut = self._chunk_cut, None
        if cut == self.CUT_FOR_DELIVERY:
            self._retire_pending_store()
        self.pump(self._charge(cut, count))
        if self.nvic.redirect_pc is not None:
            self.uc.reg_write(ac.UC_ARM_REG_PC, self.nvic.redirect_pc)
            self.nvic.redirect_pc = None
        return self.uc.reg_read(ac.UC_ARM_REG_PC)

    # -- power --------------------------------------------------------------

    def _is_deep_sleep(self, pc: int) -> bool:
        """Did the chunk end because the core executed WFI or WFE?

        Unicorn halts on both and leaves PC on the following halfword, so the
        instruction to look at is the one just behind it.
        """
        try:
            insn = int.from_bytes(self.uc.mem_read((pc - 2) & ~1, 2), "little")
        except UcError:
            return False
        return insn in (WFI_T1, WFE_T1)

    def power_off(self, reason: str) -> None:
        """The board has switched itself off.

        Emulation stops here rather than running on: on hardware the regulator
        is now disabled, so anything we executed past this point would be
        fiction. :meth:`power_on` is the way back.
        """
        if self.powered_off:
            return
        self.powered_off = True
        self.power_off_reason = reason
        log.info("device powered off: %s", reason)
        self._stop(StopReason.POWERED_OFF)
        self.uc.emu_stop()

    def power_on(self) -> None:
        """Power the board back up. This is a cold start, as on hardware --
        Standby wakes through the reset vector, not where it went to sleep."""
        self.powered_off = False
        self.power_off_reason = ""
        self._hold_armed = False
        self.scb.scr = 0
        self._stop_requested = None
        log.info("device powered on")
        self.reset(cause="power")

    # -- main loop ----------------------------------------------------------

    def run(self, start_pc: int | None = None) -> Stats:
        pc = start_pc if start_pc is not None else self.uc.reg_read(ac.UC_ARM_REG_PC)
        opts = self.options
        stats = self.stats

        # Clear the previous stop so run() can be called again. Harness users
        # routinely run, poke at the machine, and run some more; without this
        # every call after the first returns immediately having executed
        # nothing, which looks exactly like the firmware ignoring the input.
        self._stop_requested = None
        self._last_block = -1
        self._same_block_count = 0

        # A powered-off board executes nothing. Say so rather than looking like
        # a run that silently did no work.
        if self.powered_off:
            log.info("not running: %s", self.power_off_reason or "powered off")
            stats.stop_reason = StopReason.POWERED_OFF
            stats.stop_pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
            return stats

        stats.started_at = time.perf_counter()
        deadline = stats.started_at + opts.timeout if opts.timeout else None

        log.info("starting emulation at 0x%08x", pc)

        # A previous run may have stopped on a breakpoint; this one has to get
        # off it. Harness callers hit this as much as debuggers do -- run_to()
        # and then run() again is the obvious way to drive a board. It is
        # conditional on the last stop having been *this* breakpoint, so that
        # starting a fresh run at an address someone has just set a
        # breakpoint on still stops there.
        if self.last_breakpoint is not None and self.last_breakpoint == pc & ~1:
            self.arm_resume_skip()

        chunk = max(1, opts.interrupt_period)
        # `until` must be an address the firmware can never reach, otherwise a
        # chunk would stop as soon as PC hits it. The Thumb bit is not part of
        # the address; an odd stop address used to never match.
        stop_addr = opts.stop_addr & ~1 if opts.stop_addr is not None else None
        until = stop_addr if stop_addr is not None else NEVER_REACHED
        # Starting ON the stop address the last run ended at: leave it first,
        # the way a breakpoint resume does, or emu_start(begin == until) runs
        # nothing and every later run() stops in the same place having done
        # no work.
        leaving_stop = (stop_addr is not None and (pc & ~1) == stop_addr
                        and stats.stop_reason == StopReason.STOP_ADDRESS)

        while True:
            if self._stop_requested:
                break
            if deadline and time.perf_counter() > deadline:
                self._stop_requested = StopReason.TIMEOUT
                break
            if self.system.reset_requested:
                if not opts.follow_reset:
                    self._stop_requested = StopReason.RESET
                    break
                # A bootloader jumping to its application, or firmware that
                # saves its settings and resets: the chip comes back through
                # the reset vector with everything but the reset-cause flags
                # and the RAM as they were at power-on.
                if self.waits is not None:
                    self.waits.flush()
                self.resets_followed += 1
                log.info("firmware requested a reset; restarting from the reset vector")
                pc = self.reset(cause="software") & ~1
                continue

            # Resuming from a watchpoint: retire the instruction that tripped
            # it before running normally, or it trips again immediately.
            if self._watch_resume:
                pc = self._step_over_watchpoint(pc, until)
                if self._stop_requested:
                    break
                continue

            this_chunk = chunk
            if opts.max_instructions:
                remaining = opts.max_instructions - stats.instructions
                if remaining <= 0:
                    self._stop_requested = StopReason.MAX_INSTRUCTIONS
                    break
                this_chunk = min(chunk, remaining)
            chunk_until = until
            if leaving_stop:
                leaving_stop = False
                this_chunk, chunk_until = 1, NEVER_REACHED

            self._chunk_cut = None
            waits = self.waits
            planned = waits is not None and waits.plan is not None
            if not (waits is not None and chunk_until == until
                    and waits.chunk(pc, stop_addr, this_chunk)):
                if planned:
                    pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
                try:
                    self._emu_start(pc, chunk_until, this_chunk)
                except UcError as exc:
                    if not self._handle_uc_error(exc):
                        break
            # The resume exemption is for the first instruction of this chunk
            # only. If no code hook fired there it would otherwise linger and
            # swallow the first hit of a breakpoint set on that address later.
            self._skip_hook_at = None

            # Unicorn enforced the count in C, so this many instructions ran
            # -- unless the chunk was cut short, which an exception return or
            # a semihosting call does after only a handful. Charging the full
            # chunk for those was not merely imprecise, it starved thread
            # mode: a handler that returns immediately made the clock jump a
            # whole period, which pended the next SysTick, which was taken
            # before a single thread instruction could run. With SysTick at a
            # period near the chunk size the core ping-ponged between the
            # handler and its own return address forever, `taken` climbing
            # the whole time. Charging nothing for a cut chunk runs the clock
            # slightly slow instead, which costs nothing that matters.
            cut, self._chunk_cut = self._chunk_cut, None
            if cut == self.CUT_FOR_DELIVERY and not self._stop_requested:
                self._retire_pending_store()
            self.pump(self._charge(cut, this_chunk))

            pc = self.uc.reg_read(ac.UC_ARM_REG_PC)

            # Unicorn ends the chunk on WFI/WFE, leaving PC just past it. Only
            # look when SCR.SLEEPDEEP is set, so the common case costs one
            # attribute read rather than a memory access per chunk.
            if (self.power.standby_is_off and self.scb.scr & SCR_SLEEPDEEP
                    and self._is_deep_sleep(pc)):
                self.power_off("entered Standby (SLEEPDEEP + WFI)")

            # A board that switched itself off is not an error and, with the
            # panel open, not the end of the session either: hold there showing
            # a dark screen until the user presses power again.
            if self._stop_requested == StopReason.POWERED_OFF and self.gui is not None:
                self.gui.paused = True
                if not self.gui.serve_while_halted() or self.powered_off:
                    break
                self._stop_requested = None
                pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
                continue

            # An exception entry or return rewrote the PC out of band.
            if self.nvic.redirect_pc is not None:
                pc = self.nvic.redirect_pc
                self.nvic.redirect_pc = None
                # Write it back unconditionally, so the register file and this
                # loop's `pc` never disagree. Everything that can end the run
                # between here and the next `emu_start` reads the register
                # file, not `pc`:
                #
                #  * a debugger halt, which is where this write started life --
                #    a breakpoint coinciding with a SysTick used to kill the
                #    GDB session instead of halting it;
                #  * the *next* run(), which resumes from `reg_read(PC)`. That
                #    one is worse and was silent: the instruction budget is
                #    checked at the top of the loop, so a chunk that ended
                #    exactly on the limit *and* took an exception left the
                #    handler's address only in `pc`. The next run() resumed in
                #    the interrupted code with the frame stacked and the
                #    exception still active -- which blocks every exception of
                #    equal or lower priority from then on. The board simply
                #    stops taking interrupts, with nothing logged. It needs
                #    max_instructions to land on a chunk boundary, which is
                #    to say it needs a round number.
                #
                # `pc` is written without the Thumb bit; every resume path ORs
                # it back in (see `emu_start(pc | 1, ...)` above), which is the
                # same rule semihosting's resume follows.
                self.uc.reg_write(ac.UC_ARM_REG_PC, pc)
                if not self._stop_requested:
                    continue

            if stop_addr is not None and pc == stop_addr:
                self._stop_requested = StopReason.STOP_ADDRESS
                break

            # A debugger stop is not the end of the run: hand control to
            # whoever is attached and carry on wherever it leaves the PC. A
            # watchpoint is the same kind of stop -- the difference is only
            # what the debugger is told about why.
            gdb_attached = self.gdb is not None and getattr(self.gdb, "attached", True)
            handler = self.gdb if gdb_attached else self.gui
            if handler is None:
                handler = self.gdb
            if (self._stop_requested in (StopReason.GDB, StopReason.WATCHPOINT)
                    and handler is not None):
                self._stop_requested = None
                if not handler.serve_while_halted():
                    self._stop_requested = StopReason.GDB
                    break
                if handler is self.gdb and getattr(self.gdb, "detached", False):
                    # Keep the server: it is what accepts the NEXT debugger.
                    # Clearing `self.gdb` here meant nothing polled the
                    # listening socket again, so a second `target remote`
                    # connected at TCP level and then hung. The per-session
                    # cost -- the per-instruction hook -- is handed back
                    # instead.
                    log.info("debugger detached, continuing free-running")
                    self.single_step = False
                    self.disable_code_hook()
                pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
                # Resuming from wherever the debugger left the PC.
                self.arm_resume_skip()
                continue

            if self._stop_requested:
                break

        if self.waits is not None:
            self.waits.flush()
        stats.elapsed = time.perf_counter() - stats.started_at
        stats.stop_reason = self._stop_requested or "finished"
        stats.stop_pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
        log.info(
            "stopped: %s at pc=0x%08x after %s instructions in %.2fs (%.2f MIPS)",
            stats.stop_reason, stats.stop_pc, f"{stats.instructions:,}",
            stats.elapsed, stats.rate / 1e6,
        )
        return stats

    def _fault_for(self, code: int) -> bool:
        """With `fault_exceptions`: turn a Unicorn error that would stop the
        run into the fault the core would have taken. True if one was taken
        (or attempted: a lockup stops the run through _stop)."""
        from .peripherals.core import EXC_BUSFAULT, EXC_MEMMANAGE, EXC_USAGEFAULT

        auto_map = self.options.auto_map
        if code == UC_ERR_INSN_INVALID:
            fault = (EXC_USAGEFAULT, self.UFSR_UNDEFINSTR,
                     "UsageFault (undefined instruction)", None)
        elif code == UC_ERR_FETCH_UNMAPPED and (not auto_map or self.options.trap_bad_dispatch):
            fault = (EXC_BUSFAULT, self.BFSR_IBUSERR, "BusFault (instruction fetch)", None)
        elif code in (UC_ERR_READ_UNMAPPED, UC_ERR_WRITE_UNMAPPED) and not auto_map:
            fault = (EXC_BUSFAULT, self.BFSR_PRECISERR | self.BFSR_BFARVALID,
                     "BusFault (precise data access)", getattr(self, "_fault_address", None))
        elif code == UC_ERR_FETCH_PROT:
            # Executing from an execute-never region (peripheral space).
            fault = (EXC_MEMMANAGE, self.MMFSR_IACCVIOL, "MemManage (execute from XN)", None)
        else:
            return False
        self._chunk_cut = 0             # the chunk ended at the fault
        exc, bits, what, bfar = fault
        self._deliver_fault(exc, bits, what, bfar=bfar)
        return True

    def _handle_uc_error(self, exc: UcError) -> bool:
        """Returns True to keep running, False to stop."""
        if self._stop_requested:
            return False
        code = exc.errno
        pc = self.uc.reg_read(ac.UC_ARM_REG_PC)
        if self.options.fault_exceptions and self._fault_for(code):
            return not self._stop_requested
        if code in (UC_ERR_READ_UNMAPPED, UC_ERR_WRITE_UNMAPPED, UC_ERR_FETCH_UNMAPPED):
            # The unmapped hook already logged it; auto_map lets us continue.
            if self.options.auto_map and not (
                code == UC_ERR_FETCH_UNMAPPED and self.options.trap_bad_dispatch
            ):
                return True
            log.error("unmapped memory access at pc=%s: %s", self.where(pc), exc)
        elif code == UC_ERR_INSN_INVALID:
            log.error("invalid instruction at pc=%s", self.where(pc))
        elif code == UC_ERR_EXCEPTION:
            return True  # our interrupt hook handled it
        elif code == UC_ERR_FETCH_PROT:
            # Branched somewhere mapped but not executable -- MMIO space, most
            # often, since a garbage function pointer usually lands there
            # rather than in a hole. Same bug as a fetch from unmapped memory,
            # different Unicorn error, so it needs the same report.
            log.error("bad dispatch: branched into non-executable memory at %s",
                      self.where(pc))
        else:
            log.error("unicorn error at pc=%s: %s", self.where(pc), exc)

        # Every fault path gets the same treatment: who branched here, and what
        # the registers held. Reconstructing that by hand was the single
        # biggest time sink reported against this emulator.
        self.report_call_site()
        self.dump_context()
        self._stop_requested = StopReason.ERROR
        return False

    # -- diagnostics --------------------------------------------------------

    def disassemble(self, pc: int) -> str:
        try:
            code = bytes(self.uc.mem_read(pc, 4))
        except UcError:
            return f"0x{pc:08x}  <unreadable>"
        for insn in self._disassembler.disasm(code, pc, 1):
            return f"0x{pc:08x}  {insn.mnemonic:<7} {insn.op_str}"
        return f"0x{pc:08x}  <undecodable>"

    def enable_block_hook(self) -> None:
        """Install the one UC_HOOK_BLOCK (coverage and busy-loop detection
        share it), once, and make it reach code that has already run.

        Both halves were missing on the mid-run paths. A second install made
        every block count twice -- halving the busy-loop threshold -- and a
        hook added after code has been translated never fires for it (see
        _flush_translation_cache), so `record_coverage()` after a first run
        recorded nothing and `run(stop_at_busy_loop=True)` on a second run
        never saw the loop.
        """
        if self._counting_blocks:
            return
        self.uc.hook_add(UC_HOOK_BLOCK, self._on_block)
        self._counting_blocks = True
        self._flush_translation_cache()
        log.debug("block hook enabled")

    def enable_coverage(self, path: str | None = None):
        """Start recording executed basic blocks, and return the recorder.

        Idempotent, and callable long after `install_hooks()` -- the panel and
        the harness both switch it on mid-run. Installing the block hook is
        the whole cost, so it is only added if nothing else already needs one.
        """
        from .coverage import Coverage

        if self.coverage is None:
            self.coverage = Coverage(self.config, path)
            self.enable_block_hook()
        elif path is not None:
            from pathlib import Path

            self.coverage.path = Path(path)
        return self.coverage

    def mmio_profile_report(self, limit: int = 20) -> list[str]:
        """The busiest MMIO registers, as lines ready to print.

        Answers "what is this board actually doing?" when it has gone quiet.
        A stuck board hammers one status register and touches almost nothing
        else; a healthy one shows its delay timer next to whatever peripheral
        it is driving. ``CLAUDE.md`` describes doing this by hand -- this is
        the same procedure with the arithmetic already done.
        """
        bus = self.machine.bus
        if not bus.profiling and not bus.profile_total:
            return ["MMIO profiling is not enabled (--mmio-profile, or "
                    "`monitor profile on` from GDB)"]

        total = bus.profile_total
        out = [f"--- MMIO profile: {total:,} accesses in "
               f"{self.stats.instructions:,} instructions ---"]
        if total == 0:
            out.append("  (no MMIO traffic recorded)")
            return out

        if self.stats.instructions:
            out.append(f"  one access every {self.stats.instructions / total:.1f} instructions")

        out.append("  by peripheral:")
        for name, count in bus.profile_by_peripheral()[:limit]:
            out.append(f"    {name:<14} {count:>12,}  {100.0 * count / total:5.1f}%")

        out.append(f"  busiest registers (top {limit}):")
        for addr, reads, writes, desc in bus.profile_top(limit):
            share = 100.0 * (reads + writes) / total
            out.append(
                f"    {desc:<52} r={reads:>10,} w={writes:>10,} {share:5.1f}%"
            )
            # Naming the *code* is the other half of the question. Without it
            # the profile says a board is hammering one register and leaves
            # you bisecting with breakpoints to find where -- and on a board
            # whose SysTick handler runs constantly, the PC at any stop is
            # almost always the handler rather than the loop you want.
            sites = bus.profile_sites(addr)
            sampled = sum(count for _, count in sites) or 1
            for pc, count in sites:
                out.append(
                    f"        from {self.where(pc):<50} {100.0 * count / sampled:5.1f}%"
                )
        return out

    def report_call_site(self) -> None:
        """Name the branch that got us here, not just where we landed.

        Two independent clues, because either can be absent:

        * After ``bl``/``blx`` the core sets LR to the return address, so the
          branch is the instruction immediately before it. That survives even
          when no hooks are installed, and it is the common case -- a jump
          through a bad function pointer is nearly always a ``blx``.
        * The block hook, when one is installed, remembers the block executing
          before this one, which covers plain ``bx`` where LR is untouched.

        The branch is disassembled and the register it used is resolved, so the
        report reads "blx r3, r3=0x6845809a" rather than an address to go and
        look up by hand.
        """
        uc = self.uc
        lr = uc.reg_read(ac.UC_ARM_REG_LR)
        if (lr & 0xFFFF_FF00) != 0xFFFF_FF00 and lr > 4:
            # The instruction width depends on which branch it was: `blx rN` is
            # 16-bit, `bl label` is 32-bit. Guessing one offset lands mid
            # instruction and prints nonsense, so try both and take whichever
            # actually decodes to a call.
            for back in (2, 4):
                site = (lr & ~1) - back
                text = self._describe_instruction(site)
                if text.split(" ")[0] in ("bl", "blx", "bx"):
                    log.error("  called from %s: %s", self.where(site), text)
                    break
            else:
                site = (lr & ~1) - 4
                log.error("  returns to %s (call site not decodable)",
                          self.where(lr & ~1))

        if self._last_block >= 0 and self._counting_blocks:
            log.error("  previous block at %s", self.where(self._last_block))

    def _describe_instruction(self, addr: int) -> str:
        """Disassemble one instruction and resolve any register it branches on."""
        try:
            code = bytes(self.uc.mem_read(addr, 4))
        except UcError:
            return ""
        for insn in self._disassembler.disasm(code, addr, count=1):
            text = f"{insn.mnemonic} {insn.op_str}".strip()
            reg = insn.op_str.strip()
            number = REG_BY_NAME.get(reg)
            if number is not None:
                text += f", {reg}={self.where(self.uc.reg_read(number))}"
            return text
        return ""

    def dump_context(self) -> None:
        uc = self.uc
        regs = [
            ("r0", ac.UC_ARM_REG_R0), ("r1", ac.UC_ARM_REG_R1),
            ("r2", ac.UC_ARM_REG_R2), ("r3", ac.UC_ARM_REG_R3),
            ("r4", ac.UC_ARM_REG_R4), ("r5", ac.UC_ARM_REG_R5),
            ("r6", ac.UC_ARM_REG_R6), ("r7", ac.UC_ARM_REG_R7),
            ("r8", ac.UC_ARM_REG_R8), ("r9", ac.UC_ARM_REG_R9),
            ("r10", ac.UC_ARM_REG_R10), ("r11", ac.UC_ARM_REG_R11),
            ("r12", ac.UC_ARM_REG_R12), ("sp", ac.UC_ARM_REG_SP),
            ("lr", ac.UC_ARM_REG_LR), ("pc", ac.UC_ARM_REG_PC),
        ]
        line = []
        for name, reg in regs:
            line.append(f"{name:>3}=0x{uc.reg_read(reg):08x}")
            if len(line) == 4:
                log.error("  %s", "  ".join(line))
                line = []
        if line:
            log.error("  %s", "  ".join(line))
        log.error(
            "  xpsr=0x%08x ipsr=%d control=0x%x primask=%d  depth=%d",
            uc.reg_read(ac.UC_ARM_REG_XPSR), uc.reg_read(ac.UC_ARM_REG_IPSR),
            uc.reg_read(ac.UC_ARM_REG_CONTROL), uc.reg_read(ac.UC_ARM_REG_PRIMASK),
            len(self.nvic.stack),
        )
        log.error("  at %s", self.disassemble(uc.reg_read(ac.UC_ARM_REG_PC)))

    def dump_stack(self, words: int) -> None:
        sp = self.uc.reg_read(ac.UC_ARM_REG_SP)
        log.info("stack dump from sp=0x%08x:", sp)
        flash_start = self.config.flash_region.start if self.config.flash_region else 0x0800_0000
        flash_end = flash_start + (self.config.flash_region.size or 0x100000)
        for i in range(words):
            try:
                value = int.from_bytes(self.uc.mem_read(sp + 4 * i, 4), "little")
            except UcError:
                log.info("  (unreadable at 0x%08x)", sp + 4 * i)
                break
            if flash_start <= value < flash_end:
                # A stack slot holding a code address is a return address; the
                # symbol is the whole point of dumping the stack.
                name = self.symbols.format(value & ~1)
                marker = f" <- code {name}" if name else " <- code"
            else:
                marker = ""
            log.info("  0x%08x: 0x%08x%s", sp + 4 * i, value, marker)

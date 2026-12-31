# SPDX-License-Identifier: GPL-3.0-or-later
"""Programmatic API for driving the emulator from Python.

This is the half of the emulator aimed at testing your own firmware rather
than reverse-engineering someone else's. It wraps config loading, machine
construction and the run loop behind one object::

    from stm32emu.harness import Target

    target = Target.from_mcu("stm32f103c8", firmware="build/app.bin")
    target.run(max_instructions=1_000_000, stop_at_busy_loop=True)

    assert target.pin("PC13") is True
    assert b"boot ok" in target.usart_output("USART1")

It is also what the test suite uses, so the emulator is exercised through the
same surface users get.
"""

from __future__ import annotations

import logging
import struct
from pathlib import Path
from typing import Any

from .config import Config, apply_mcu_defaults, load_config
from .devices import build_devices
from .devices.usart_probe import UsartProbe
from .emulator import Emulator, RunOptions, Stats
from .framebuffer import FramebufferSet
from .peripherals.gpio import GpioBase
from .svd import parse_svd
from .system import build_system, finish_system
from .util import parse_pin

log = logging.getLogger(__name__)

#: "Argument not given", where None is itself a meaningful value.
_UNSET: Any = object()


class Target:
    """An emulated MCU you can poke at from Python."""

    def __init__(self, config: Config, options: RunOptions | None = None):
        self.config = config
        svd_path = config.find_svd(config.cpu.svd or "")
        self.svd = parse_svd(svd_path)

        self.framebuffers = FramebufferSet(config.framebuffers, config.base_dir)
        self.system = build_system(config, self.svd)
        self.system.machine.devices = build_devices(
            config, self.framebuffers, self.system.machine.gpio
        )
        self.system.machine.framebuffers = self.framebuffers
        finish_system(self.system)

        self.emulator = Emulator(self.system, options or RunOptions())
        self.emulator.install_hooks()
        self.machine = self.system.machine
        self.uc = self.system.uc
        self._reset_done = False
        #: Directly-wired buttons currently held down by press().
        self._held_pins: set = set()

    # -- construction -------------------------------------------------------

    @classmethod
    def from_config(cls, path: str | Path, **options: Any) -> "Target":
        return cls(load_config(path), RunOptions(**options) if options else None)

    @classmethod
    def from_mcu(
        cls,
        mcu: str,
        *,
        firmware: str | Path | bytes | None = None,
        vector_table: int | None = None,
        initial_sp: int | None = None,
        reset_pc: int | None = None,
        base_dir: str | Path | None = None,
        devices: dict[str, Any] | None = None,
        peripherals: dict[str, Any] | None = None,
        framebuffers: list[dict[str, Any]] | None = None,
        **options: Any,
    ) -> "Target":
        """Build a target from a part number, with no YAML file involved."""
        raw: dict[str, Any] = {"mcu": mcu, "regions": []}
        if devices:
            raw["devices"] = devices
        if peripherals:
            raw["peripherals"] = peripherals
        if framebuffers:
            raw["framebuffers"] = framebuffers

        image: bytes | None = None
        if isinstance(firmware, (bytes, bytearray)):
            image = bytes(firmware)
        elif firmware is not None:
            raw["regions"].append({"name": "FLASH", "load": str(firmware)})

        config = Config.model_validate(raw)
        config.base_dir = Path(base_dir) if base_dir else Path.cwd()
        if vector_table is not None:
            config.cpu.vector_table = vector_table
        config.cpu.initial_sp = initial_sp
        config.cpu.reset_pc = reset_pc
        apply_mcu_defaults(config)

        target = cls(config, RunOptions(**options) if options else None)
        if image is not None:
            flash = config.flash_region
            assert flash is not None and flash.start is not None
            target.uc.mem_write(flash.start, image)
        return target

    # -- firmware helpers ---------------------------------------------------

    def load(self, data: bytes, addr: int | None = None) -> None:
        """Write a blob into memory (defaults to the start of flash)."""
        if addr is None:
            flash = self.config.flash_region
            assert flash is not None and flash.start is not None
            addr = flash.start
        self.uc.mem_write(addr, data)

    def write_vector_table(
        self, reset_pc: int, initial_sp: int | None = None, handlers: dict[int, int] | None = None
    ) -> None:
        """Write a minimal vector table: SP, reset vector, plus any handlers
        keyed by exception number."""
        base = self.config.vector_table
        if initial_sp is None:
            sram = next((r for r in self.config.regions if r.name == "SRAM"), None)
            initial_sp = (sram.start + sram.size) if sram else 0x2000_1000
        table = {0: initial_sp, 1: reset_pc | 1}
        table.update({exc: (addr | 1) for exc, addr in (handlers or {}).items()})
        size = max(table) + 1
        words = [table.get(i, 0) for i in range(size)]
        self.uc.mem_write(base, struct.pack(f"<{size}I", *words))

    # -- execution ----------------------------------------------------------

    def reset(self) -> int:
        pc = self.emulator.reset()
        self._reset_done = True
        return pc

    def run(
        self,
        max_instructions: int | None = None,
        *,
        stop_at: Any = _UNSET,
        stop_at_busy_loop: bool = False,
        timeout: float | None = None,
        interrupt_period: int | None = None,
    ) -> Stats:
        opts = self.emulator.options
        if max_instructions is not None:
            opts.max_instructions = max_instructions
        if stop_at is not _UNSET:
            # Explicit None clears it; leaving the argument out keeps it.
            # (None used to mean "keep", so a stop address, once set, could
            # never be removed.)
            opts.stop_addr = None if stop_at is None else stop_at & ~1
        if timeout is not None:
            opts.timeout = timeout
        if interrupt_period is not None:
            opts.interrupt_period = interrupt_period
        if stop_at_busy_loop and not opts.busy_loop_stop:
            opts.busy_loop_stop = True
            self.emulator.enable_block_hook()
        if not self._reset_done:
            self.reset()
        return self.emulator.run()

    def finish(self) -> None:
        self.machine.devices.finish(self.system)
        self.framebuffers.finish()

    # -- snapshots ----------------------------------------------------------

    def snapshot(self, path: str | Path) -> Path:
        """Write the whole machine to a file.

        The point is not to persist anything, it is to stop paying for the
        boot: capture the board once it is somewhere interesting and start
        every later experiment from there.

            target.run_to("menu_main", max_instructions=200_000_000)
            target.snapshot("booted.snap")
        """
        from .snapshot import save_snapshot

        return save_snapshot(self.emulator, path)

    def restore(self, path: str | Path, strict: bool = True) -> None:
        """Load a snapshot into this target.

        The target must be the same board the snapshot came from; `strict`
        checks that and raises on a mismatch. Turning it off is for the case
        where you have deliberately changed the board -- a patch, a different
        firmware image -- and want the old RAM contents anyway.
        """
        from .snapshot import restore_snapshot

        if not self._reset_done:
            self.reset()
        restore_snapshot(self.emulator, path, strict=strict)

    # -- coverage -----------------------------------------------------------

    @property
    def coverage(self):
        """The basic-block recorder, or None until :meth:`record_coverage`."""
        return self.emulator.coverage

    def record_coverage(self, path: str | Path | None = None):
        """Start recording executed basic blocks, and return the recorder.

        Costs a block hook -- single-digit MIPS -- so it is never on by
        default. The pattern this exists for is differential: run to a known
        state, call ``target.coverage.reset()``, do one thing, and read back
        exactly what that one thing executed.

            target.run_to("main_loop")
            target.record_coverage()
            target.coverage.reset()
            target.tap("OK")
            print(target.coverage.report())
        """
        return self.emulator.enable_coverage(str(path) if path is not None else None)

    # -- MMIO profiling -----------------------------------------------------

    @property
    def profiling(self) -> bool:
        """Whether MMIO accesses are being counted. Costs throughput when on."""
        return self.machine.bus.profiling

    @profiling.setter
    def profiling(self, value: bool) -> None:
        self.machine.bus.profiling = value

    def mmio_profile(self, limit: int = 20) -> list[tuple[int, int, int, str]]:
        """Busiest MMIO addresses as ``(addr, reads, writes, description)``.

        Firmware that has gone quiet is nearly always spinning on one status
        register; this says which, and :meth:`peripheral` says what is
        answering it.
        """
        return self.machine.bus.profile_top(limit)

    def mmio_profile_report(self, limit: int = 20) -> list[str]:
        """The same thing formatted for printing."""
        return self.emulator.mmio_profile_report(limit)

    # -- breakpoints --------------------------------------------------------

    def break_at(self, where: int | str) -> int:
        """Break at an address or, with a symbol table loaded, a name.

            target.break_at("uart_write")
            target.break_at(0x08000f0e)

        A name that does not exist raises, listing near misses -- a typo would
        otherwise become "no breakpoint" and the run would sail past silently.
        """
        return self.emulator.set_breakpoint(self.emulator.resolve_location(where))

    def clear_break(self, where: int | str) -> bool:
        return self.emulator.clear_breakpoint(self.emulator.resolve_location(where))

    def clear_breaks(self) -> None:
        self.emulator.clear_breakpoints()

    @property
    def breakpoints(self) -> set[int]:
        return self.emulator.breakpoints

    @property
    def stopped_at_breakpoint(self) -> int | None:
        """The breakpoint the last run halted on, or None if it stopped for
        some other reason."""
        return self.emulator.last_breakpoint

    # -- watchpoints --------------------------------------------------------

    def watch_at(
        self, where: int | str, length: int = 4, kind: str = "write"
    ) -> bool:
        """Halt the run when an address is written, read, or either.

        `kind` is ``"write"``, ``"read"`` or ``"access"``. Where
        :meth:`break_at` answers "when does execution reach here", this
        answers "who touches this variable" -- usually the faster question
        when a value is being corrupted and the culprit is unknown.

            target.watch_at("g_state")
            target.run(max_instructions=5_000_000)
            print(target.where(target.reg("pc")))
        """
        return self.emulator.set_watchpoint(
            self.emulator.resolve_location(where), length, kind
        )

    def clear_watch(
        self, where: int | str, length: int = 4, kind: str = "write"
    ) -> bool:
        return self.emulator.clear_watchpoint(
            self.emulator.resolve_location(where), length, kind
        )

    @property
    def watchpoints(self) -> list[tuple[int, int, str]]:
        return self.emulator.watchpoints

    @property
    def stopped_at_watchpoint(self) -> tuple | None:
        """``(address, tag, value)`` if the last run halted on a watchpoint."""
        return self.emulator.last_watchpoint

    def run_to(
        self, where: int | str, max_instructions: int | None = None, **options
    ) -> bool:
        """Run until `where` is reached. True if it was, False if the budget
        ran out first.

        The breakpoint is removed afterwards either way, so a sequence of
        `run_to` calls does not leave the board carrying -- and paying for --
        every breakpoint it has ever used.
        """
        addr = self.emulator.resolve_location(where)
        existing = addr in self.emulator.breakpoints
        self.emulator.set_breakpoint(addr)
        self.emulator.last_breakpoint = None
        try:
            if max_instructions is not None:
                options["max_instructions"] = self.emulator.stats.instructions + max_instructions
            else:
                # No budget means no budget -- not "whatever absolute limit an
                # earlier run() left behind", which is already spent and made
                # this return False without executing anything. 0 is unlimited.
                options.setdefault("max_instructions", 0)
            self.run(**options)
            return self.emulator.last_breakpoint == addr
        finally:
            if not existing:
                self.emulator.clear_breakpoint(addr)

    # -- inspection ---------------------------------------------------------

    def symbol(self, addr: int) -> str:
        """``name+0x1a`` for an address, or "" when no symbols are loaded."""
        return self.emulator.symbols.format(addr)

    def where(self, addr: int) -> str:
        """``0x08000f0e (uart_write+0x1a)``."""
        return self.emulator.where(addr)

    def reg(self, name: str) -> int:
        return self.system.reg(name)

    def set_reg(self, name: str, value: int) -> None:
        from unicorn import arm_const as ac

        self.uc.reg_write(getattr(ac, f"UC_ARM_REG_{name.upper()}"), value)

    def read(self, addr: int, size: int) -> bytes:
        return bytes(self.uc.mem_read(addr, size))

    def write(self, addr: int, data: bytes) -> None:
        self.uc.mem_write(addr, data)

    def read_u32(self, addr: int) -> int:
        return self.system.read_u32(addr)

    def write_u32(self, addr: int, value: int) -> None:
        self.system.write_u32(addr, value)

    def peripheral(self, name: str):
        return self.machine.bus.get(name)

    def pin(self, name: str) -> bool:
        """Current level of a pin, as the chip's own IDR would report it."""
        port, pin = parse_pin(name)
        gpio = self.machine.bus.get(f"GPIO{chr(ord('A') + port)}")
        if not isinstance(gpio, GpioBase):
            raise KeyError(f"no GPIO peripheral for {name}")
        return bool(gpio.read_idr(self.system) & (1 << pin))

    def set_pin(self, name: str, level: bool) -> None:
        """Drive an input pin from outside the chip."""
        port, pin = parse_pin(name)
        self.machine.gpio.set_input(self.system, port, pin, level)

    def keypad(self, name: str | None = None):
        """The configured matrix keypad, for `press`/`release`."""
        from .devices.keypad import MatrixKeypad

        pads = [d for d in self.machine.devices if isinstance(d, MatrixKeypad)]
        if name is not None:
            pads = [d for d in pads if d.name == name]
        if not pads:
            raise KeyError(f"no keypad configured{f' named {name!r}' if name else ''}")
        return pads[0]

    def press_key(self, key: int | str, name: str | None = None) -> None:
        pad = self.keypad(name)
        pad.press(pad.key_id(key) if isinstance(key, str) else key)

    def release_keys(self, name: str | None = None) -> None:
        self.keypad(name).release()

    # -- buttons, as the panel presents them --------------------------------

    @property
    def buttons(self) -> dict[str, str]:
        """Every button on the board: ``name -> "key"`` or ``name -> "pin"``.

        The two kinds behave identically to a user but not to the emulator:
        matrix keys go through the keypad scan, while a power button is wired
        straight to a GPIO. :meth:`press` hides the difference so a script can
        work from the labels on the case.
        """
        from .devices.keypad import MatrixKeypad

        out: dict[str, str] = {}
        for pad in (d for d in self.machine.devices if isinstance(d, MatrixKeypad)):
            for label in pad.key_names.values():
                out[label] = "key"
            for row in pad.layout:
                for entry in row:
                    if isinstance(entry, str):
                        out[self._pin_label(entry)] = "pin"
        return out

    def _pin_label(self, spec: str) -> str:
        """The friendly name a board gave a pin, falling back to "PA0"."""
        from .util import parse_pin

        try:
            port, pin = parse_pin(spec)
        except ValueError:
            return spec
        return self.machine.gpio.names.get((port, pin), spec)

    def _find_button(self, label: str):
        """(kind, target) for a button name, matching the panel's labels."""
        from .devices.keypad import MatrixKeypad
        from .util import parse_pin

        for pad in (d for d in self.machine.devices if isinstance(d, MatrixKeypad)):
            for key, name in pad.key_names.items():
                if name == label:
                    return "key", (pad, key)
            for row in pad.layout:
                for entry in row:
                    if isinstance(entry, str) and (
                        entry == label or self._pin_label(entry) == label
                    ):
                        return "pin", parse_pin(entry)
        raise KeyError(
            f"no button named {label!r}; this board has: "
            + (", ".join(sorted(self.buttons)) or "(none)")
        )

    def press(self, label: str) -> None:
        """Hold a button down by its name, matrix key or wired pin alike."""
        kind, target = self._find_button(label)
        if kind == "key":
            pad, key = target
            pad.press(key, self.emulator.cycles)
        else:
            port, pin = target
            self.machine.gpio.set_input(self.system, port, pin, True)
            self._held_pins.add((port, pin))

    def release(self) -> None:
        """Let go of everything currently held."""
        from .devices.keypad import MatrixKeypad

        for pad in (d for d in self.machine.devices if isinstance(d, MatrixKeypad)):
            pad.release()
        for port, pin in self._held_pins:
            self.machine.gpio.set_input(self.system, port, pin, False)
        self._held_pins.clear()

    def tap(self, label: str, hold: int = 1_000_000, settle: int = 1_000_000) -> None:
        """Press, run, release, run -- the sequence a real press produces.

        Firmware scans a matrix only every few hundred thousand instructions,
        so a press that is not held across a scan is simply never seen. The
        defaults are generous enough for that; raise `hold` for a long-press
        (powering off, say), which firmware times in milliseconds.
        """
        budget = self.emulator.stats.instructions
        self.press(label)
        self.run(max_instructions=budget + hold)
        self.release()
        self.run(max_instructions=budget + hold + settle)

    def pcd(self, name: str | None = None):
        """An attached MFRC522 reader, for card presence control."""
        from .devices.mfrc522 import Mfrc522

        readers = [d for d in self.machine.devices if isinstance(d, Mfrc522)]
        if name is not None:
            readers = [d for d in readers if d.name == name]
        if not readers:
            raise KeyError(f"no MFRC522 configured{f' named {name!r}' if name else ''}")
        return readers[0]

    @property
    def semihosting(self):
        """The semihosting channel: ``.output``, ``.exit_code``, ``.feed()``.

        Firmware linked with ``--specs=rdimon.specs`` prints through this, so
        ``assert b"ok" in target.semihosting.output`` works with no UART
        configured at all.
        """
        return self.emulator.semihosting

    def itm_output(self, port: int = 0) -> bytes:
        """Everything firmware has written to an ITM stimulus port (SWO)."""
        from .peripherals.coredebug import Itm

        for p in self.machine.bus:
            if isinstance(p, Itm):
                return p.output(port)
        raise KeyError("no ITM block on this machine")

    def spy(self, peripheral: str):
        """The bus listener attached to `peripheral`, if the board declares one.

        Closes any frame still open first, so what you read is complete --
        see `BusSpy.flush`.
        """
        spies = self.machine.devices.find_spies(peripheral)
        if not spies:
            known = sorted(
                {d.peripheral for d in self.machine.devices
                 if type(d).__name__ == "BusSpy"}
            )
            raise KeyError(
                f"no bus_spy on {peripheral!r}; declared on: "
                + (", ".join(known) or "nothing")
            )
        spies[0].flush()
        return spies[0]

    def usart_output(self, peripheral: str = "USART1") -> bytes:
        """Everything the firmware has transmitted on a USART probe."""
        for device in self.machine.devices:
            if isinstance(device, UsartProbe) and device.peripheral == peripheral:
                return bytes(device.received)
        raise KeyError(f"no usart_probe attached to {peripheral}")

    def framebuffer(self, name: str):
        return self.framebuffers.require(name)

    @property
    def stats(self) -> Stats:
        return self.emulator.stats

    def __enter__(self) -> "Target":
        return self

    def __exit__(self, *exc: object) -> None:
        self.finish()

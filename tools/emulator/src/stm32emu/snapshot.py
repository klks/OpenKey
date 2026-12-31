# SPDX-License-Identifier: GPL-3.0-or-later
"""Save and restore a running machine.

Some firmware takes a long time to become interesting: over 100 million
instructions to reach its UI is most of a minute of wall clock before any
experiment can start, and every experiment pays that again. A snapshot pays it once::

    stm32emu run board.yaml --run-to main_menu \\
        --snapshot-at-stop booted.snap
    stm32emu run board.yaml --restore booted.snap --gui

What is captured
----------------

* the CPU register file, including the banked stacks and the FP registers
* every mapped memory region that is not MMIO -- flash, SRAM, CCM, pages
  mapped on demand, and the flash mirror at zero
* peripheral, device and NVIC state, as plain data (see below)
* the emulator's virtual clock and instruction counters

**Restore is into a live machine, not a reconstructed one.** The board is
built from its YAML exactly as normal and the snapshot is then poured into it,
which is why object references -- a peripheral's link to the NVIC, a GPIO
write callback, an open file handle on a flash image -- survive untouched. It
also means a snapshot is only meaningful against the board that produced it,
and :func:`restore_snapshot` refuses a mismatch rather than producing a
machine that is subtly half one board and half another.

How peripheral state is captured
--------------------------------

Generically: every attribute of every peripheral and device that is *plain
data* -- numbers, strings, bytes, and containers of those. Anything else (a
reference to the NVIC, a compiled regex, a socket) is skipped, because it is
either shared structure that the live machine already has or something that
cannot be meaningfully restored anyway.

Enums are captured as their value and rebuilt using the *live* attribute's
class, so a state machine comes back in the right state without the file
naming a class to import. Bounded deques keep their `maxlen` the same way.

The consequence to know about: **state kept inside a helper object is not
captured by the plain walk.** There are two ways out, and a class needs one of
them or its state is silently lost on restore:

* Declare the helper in ``SNAPSHOT_CHILDREN`` and the walk recurses into it.
  This is the common shape -- a front-end holding a protocol interpreter, like
  :class:`~stm32emu.devices.display.SpiDisplay` and its ``DisplayCore``.
* Implement the full hatch, which :func:`capture_object` and
  :func:`apply_object` use in preference to the generic walk::

      def snapshot_state(self) -> dict: ...
      def restore_state(self, data: dict) -> None: ...

  :class:`~stm32emu.devices.spi_flash.SpiFlash` uses it because its backing
  image is megabytes and belongs on disk rather than in every snapshot, and
  :class:`~stm32emu.devices.mfrc522.Mfrc522` because the card in its field may
  not have existed when the board was built.

``tests/test_tooling.py::TestSnapshotCompleteness`` enforces this: every
peripheral and device must be fully capturable, declare its children, or
implement the hatch. A new class that hides state fails that test rather than
being discovered later through a confusing restore.

File format
-----------

A magic header, then one zlib-compressed pickle of plain data. The pickle is
read back through :class:`_SafeUnpickler`, which refuses to instantiate any
class at all -- a snapshot can therefore only ever deserialise into builtin
containers, never into code. Snapshots are still your own files and not a
distribution format: the layout tracks whatever the emulator happens to store.
"""

from __future__ import annotations

import io
import logging
import pickle
import zlib
from collections import deque
from enum import Enum
from pathlib import Path
from typing import TYPE_CHECKING, Any

from unicorn import UcError
from unicorn import arm_const as ac

if TYPE_CHECKING:
    from .emulator import Emulator

log = logging.getLogger(__name__)

MAGIC = b"STM32EMUSNAP\x00"
FORMAT_VERSION = 1

#: The integer core registers. SP is saved for readability but restored last
#: and harmlessly: it aliases whichever of MSP/PSP CONTROL selects, both of
#: which are restored explicitly.
CORE_REGISTERS = [
    ("r0", ac.UC_ARM_REG_R0), ("r1", ac.UC_ARM_REG_R1),
    ("r2", ac.UC_ARM_REG_R2), ("r3", ac.UC_ARM_REG_R3),
    ("r4", ac.UC_ARM_REG_R4), ("r5", ac.UC_ARM_REG_R5),
    ("r6", ac.UC_ARM_REG_R6), ("r7", ac.UC_ARM_REG_R7),
    ("r8", ac.UC_ARM_REG_R8), ("r9", ac.UC_ARM_REG_R9),
    ("r10", ac.UC_ARM_REG_R10), ("r11", ac.UC_ARM_REG_R11),
    ("r12", ac.UC_ARM_REG_R12), ("lr", ac.UC_ARM_REG_LR),
    ("pc", ac.UC_ARM_REG_PC), ("xpsr", ac.UC_ARM_REG_XPSR),
    ("sp", ac.UC_ARM_REG_SP),
]

#: Restored before anything else: CONTROL decides which stack SP aliases, so
#: setting it afterwards would silently move the stack pointer.
BANKED_REGISTERS = [
    ("control", ac.UC_ARM_REG_CONTROL),
    ("msp", ac.UC_ARM_REG_MSP),
    ("psp", ac.UC_ARM_REG_PSP),
    ("primask", ac.UC_ARM_REG_PRIMASK),
    ("basepri", ac.UC_ARM_REG_BASEPRI),
    ("faultmask", ac.UC_ARM_REG_FAULTMASK),
]

FP_REGISTERS = [(f"s{i}", getattr(ac, f"UC_ARM_REG_S{i}")) for i in range(32)]
FP_REGISTERS.append(("fpscr", ac.UC_ARM_REG_FPSCR))

#: Types considered plain data and copied into a snapshot verbatim.
_SCALARS = (int, float, bool, str, bytes, bytearray, type(None))


# ---------------------------------------------------------------------------
# Plain-data capture
# ---------------------------------------------------------------------------


def _plain(value: Any, depth: int = 0) -> tuple[bool, Any]:
    """``(ok, copy)`` -- whether `value` is plain data, and a copy of it.

    Depth-limited because a peripheral can hold a self-referential structure
    and this walks eagerly.
    """
    if isinstance(value, _SCALARS):
        return True, bytes(value) if isinstance(value, bytearray) else value
    if depth >= 6:
        return False, None
    if isinstance(value, (list, tuple)):
        out = []
        for item in value:
            ok, copied = _plain(item, depth + 1)
            if not ok:
                return False, None
            out.append(copied)
        # Tuples are tagged, or they come back as lists: a peripheral
        # comparing against a tuple then silently disagrees, and a set of
        # tuples cannot be rebuilt at all (lists are unhashable).
        return True, {"__tuple__": out} if isinstance(value, tuple) else out
    if isinstance(value, set):
        out_set = []
        for item in value:
            ok, copied = _plain(item, depth + 1)
            if not ok:
                return False, None
            out_set.append(copied)
        return True, {"__set__": out_set}
    if isinstance(value, deque):
        # Every byte-oriented peripheral buffers its received data in one of
        # these, so dropping them loses whatever was in flight at the moment
        # the snapshot was taken.
        out_deque = []
        for item in value:
            ok, copied = _plain(item, depth + 1)
            if not ok:
                return False, None
            out_deque.append(copied)
        return True, {"__deque__": out_deque}
    if isinstance(value, dict):
        pairs = []
        for key, item in value.items():
            # Pin state is keyed by (port, pin) all over the GPIO layer, so
            # tuple keys have to survive the round trip, not just scalars.
            if isinstance(key, tuple):
                if not all(isinstance(k, _SCALARS) for k in key):
                    return False, None
                saved_key: Any = {"__key__": list(key)}
            elif isinstance(key, (int, str, bytes, float, bool)):
                saved_key = key
            else:
                return False, None
            ok, copied = _plain(item, depth + 1)
            if not ok:
                return False, None
            pairs.append((saved_key, copied))
        return True, {"__dict__": pairs}
    return False, None


def _unplain_key(key: Any) -> Any:
    if isinstance(key, dict) and "__key__" in key:
        return tuple(key["__key__"])
    return key


def _unplain(value: Any) -> Any:
    """Inverse of :func:`_plain` for the tagged container forms."""
    if isinstance(value, dict):
        if "__tuple__" in value:
            return tuple(_unplain(v) for v in value["__tuple__"])
        if "__set__" in value:
            return {_unplain(v) for v in value["__set__"]}
        if "__deque__" in value:
            return deque(_unplain(v) for v in value["__deque__"])
        if "__dict__" in value:
            return {_unplain_key(k): _unplain(v) for k, v in value["__dict__"]}
        return value
    if isinstance(value, list):
        return [_unplain(v) for v in value]
    return value


def capture_object(obj: Any) -> dict:
    """Every plain-data attribute of `obj`, or its own ``snapshot_state()``.

    Objects whose real state lives in a helper declare it in
    ``SNAPSHOT_CHILDREN`` and the walk recurses into it. That covers the
    common shape -- a front-end holding a protocol interpreter -- without
    every such class needing the full custom hatch.
    """
    custom = getattr(obj, "snapshot_state", None)
    if callable(custom):
        return {"__custom__": custom()}

    out: dict[str, Any] = {}
    children = getattr(obj, "SNAPSHOT_CHILDREN", ())
    for name, value in vars(obj).items():
        if name.startswith("__"):
            continue
        if name in children:
            if value is not None:
                out[name] = {"__child__": capture_object(value)}
            continue
        if isinstance(value, Enum):
            # Stored as the bare value; apply_object rebuilds the member using
            # the live attribute's own class, so nothing is imported from the
            # file. Enums nested inside containers are deliberately not
            # handled -- there is no live attribute to rebuild them from, and
            # silently restoring them as ints would be worse than refusing.
            ok, copied = _plain(value.value)
            if ok:
                out[name] = copied
            continue
        ok, copied = _plain(value)
        if ok:
            out[name] = copied
    return out


def apply_object(obj: Any, data: dict) -> None:
    """Write a :func:`capture_object` result back onto a live object."""
    if "__custom__" in data:
        custom = getattr(obj, "restore_state", None)
        if callable(custom):
            custom(data["__custom__"])
        return

    for name, value in data.items():
        current = getattr(obj, name, None)

        if isinstance(value, dict) and "__child__" in value:
            if current is not None:
                apply_object(current, value["__child__"])
            continue

        restored = _unplain(value)
        # The live attribute decides the type, which is what lets an enum or a
        # bounded deque come back as itself without the file naming any class.
        if isinstance(current, Enum):
            restored = type(current)(restored)
        elif isinstance(current, bytearray) and isinstance(restored, bytes):
            # Peripherals mutate these in place and would break on immutable
            # bytes.
            restored = bytearray(restored)
        elif isinstance(current, deque) and current.maxlen is not None:
            restored = deque(restored, maxlen=current.maxlen)
        setattr(obj, name, restored)


# ---------------------------------------------------------------------------
# Memory
# ---------------------------------------------------------------------------


def _mmio_ranges(emulator: "Emulator") -> list[tuple[int, int]]:
    return list(emulator.machine.mmio_ranges)


def _is_mmio(start: int, end: int, mmio: list[tuple[int, int]]) -> bool:
    return any(start < m_end and end > m_start for m_start, m_end in mmio)


def capture_memory(emulator: "Emulator") -> list[tuple[int, bytes]]:
    """Every mapped, non-MMIO region.

    MMIO has to be excluded rather than merely skipped for speed: reading it
    would run every peripheral's read handler, and handlers have side effects
    (a FIFO pops, a status flag clears). Snapshotting a board must not change
    it.
    """
    mmio = _mmio_ranges(emulator)
    blocks: list[tuple[int, bytes]] = []
    for start, end, _perms in emulator.uc.mem_regions():
        size = end - start + 1
        if _is_mmio(start, end + 1, mmio):
            continue
        try:
            blocks.append((start, bytes(emulator.uc.mem_read(start, size))))
        except UcError as exc:
            log.warning("snapshot: could not read 0x%08x+0x%x: %s", start, size, exc)
    return blocks


def restore_memory(emulator: "Emulator", blocks: list) -> None:
    for start, data in blocks:
        try:
            emulator.uc.mem_write(start, data)
        except UcError:
            # The region may not exist in this machine -- a page that was
            # mapped on demand last time round, most likely. Map and retry.
            from unicorn import UC_PROT_ALL

            from .system import PAGE_SIZE

            try:
                emulator.uc.mem_map(start, max(len(data), PAGE_SIZE), UC_PROT_ALL)
                emulator.uc.mem_write(start, data)
            except UcError as exc:
                log.warning("restore: could not write 0x%08x: %s", start, exc)


# ---------------------------------------------------------------------------
# Whole-machine capture
# ---------------------------------------------------------------------------


def _identity(emulator: "Emulator") -> dict:
    """What a snapshot must agree with the live board about."""
    config = emulator.config
    return {
        "mcu": config.mcu or "",
        "core": config.cpu.core or "",
        "family": config.family,
        "svd": emulator.machine.svd.name or "",
        "peripherals": sorted(p.name for p in emulator.machine.bus),
        "devices": [
            f"{d.peripheral}:{d.name or type(d).__name__}"
            for d in emulator.machine.devices
        ],
    }


def capture_framebuffers(machine) -> dict:
    """Pixel data for every framebuffer something has drawn to.

    Not part of the peripheral or device walk, because a framebuffer is
    neither: it is host-side pixels that a display device pokes as SPI or FSMC
    traffic arrives. Nothing in emulated memory holds them, so without this a
    restored board comes back with a **blank screen** and stays blank until
    the firmware happens to repaint -- which for a UI sitting idle on a menu
    is never. That is the exact use `PLAYBOOKS.md` recommends snapshots for,
    so it mattered more than its size suggests.

    Only framebuffers that have been written are carried, on the same
    reasoning as `SpiFlash`: an untouched one restores to the blank it would
    have been anyway. The file is zlib-compressed as a whole, and a display
    holding a UI compresses hard -- measured, a painted 240x320 panel takes a
    snapshot from 297 KiB to 358 KiB.
    """
    return {
        name: {"data": bytes(fb.data), "pixels_written": fb.pixels_written}
        for name, fb in _framebuffers(machine).items()
        if fb.pixels_written
    }


def _framebuffers(machine) -> dict:
    """`machine.framebuffers` is a bare dict until a front end replaces it
    with a `FramebufferSet`, and both `cli.py` and `harness.py` do. Accept
    either rather than depending on which one built the board."""
    holder = getattr(machine, "framebuffers", None)
    if holder is None:
        return {}
    return getattr(holder, "by_name", holder)


def restore_framebuffers(machine, state: dict) -> None:
    live = _framebuffers(machine)
    for name, saved in (state or {}).items():
        fb = live.get(name)
        if fb is None:
            log.debug("restore: no framebuffer named %s", name)
            continue
        data = saved.get("data", b"")
        if len(data) != len(fb.data):
            log.warning(
                "restore: framebuffer %s is %d bytes here but %d in the "
                "snapshot; leaving it blank", name, len(fb.data), len(data)
            )
            continue
        fb.data[:] = data
        fb.pixels_written = saved.get("pixels_written", 0)
        fb.dirty = True


def capture(emulator: "Emulator") -> dict:
    """The whole machine as plain data."""
    uc = emulator.uc
    machine = emulator.machine

    registers = {name: uc.reg_read(reg) for name, reg in BANKED_REGISTERS}
    registers.update({name: uc.reg_read(reg) for name, reg in CORE_REGISTERS})
    if emulator.config.cpu.fpu:
        for name, reg in FP_REGISTERS:
            try:
                registers[name] = uc.reg_read(reg)
            except UcError:
                break

    return {
        "version": FORMAT_VERSION,
        "identity": _identity(emulator),
        "registers": registers,
        "memory": capture_memory(emulator),
        "peripherals": {p.name: capture_object(p) for p in machine.bus},
        "devices": {
            f"{i}": capture_object(d) for i, d in enumerate(machine.devices)
        },
        "core": {
            "nvic": capture_object(machine.nvic),
            "systick": capture_object(machine.systick),
            "scb": capture_object(machine.scb),
            "gpio": capture_object(machine.gpio),
        },
        "framebuffers": capture_framebuffers(machine),
        "emulator": {
            "cycles": emulator.cycles,
            "instructions": emulator.stats.instructions,
            "exceptions_taken": emulator.stats.exceptions_taken,
            "blocks": emulator.stats.blocks,
            "powered_off": emulator.powered_off,
            "power_off_reason": emulator.power_off_reason,
            "hold_armed": emulator._hold_armed,
        },
    }


def apply(emulator: "Emulator", state: dict, strict: bool = True) -> None:
    """Pour a :func:`capture` result into a live, identically-built machine."""
    version = state.get("version")
    if version != FORMAT_VERSION:
        raise ValueError(
            f"snapshot format version {version}, this build reads {FORMAT_VERSION}"
        )

    live = _identity(emulator)
    saved = state.get("identity", {})
    if strict:
        for key in ("mcu", "family", "svd", "peripherals"):
            if saved.get(key) != live.get(key):
                raise ValueError(
                    f"snapshot does not match this board: {key} is "
                    f"{live.get(key)!r} here but {saved.get(key)!r} in the "
                    f"snapshot. Restore into the board the snapshot came from."
                )

    restore_memory(emulator, state["memory"])

    machine = emulator.machine
    by_name = {p.name: p for p in machine.bus}
    for name, data in state["peripherals"].items():
        periph = by_name.get(name)
        if periph is not None:
            apply_object(periph, data)

    devices = list(machine.devices)
    for index, data in state["devices"].items():
        i = int(index)
        if i < len(devices):
            apply_object(devices[i], data)

    restore_framebuffers(machine, state.get("framebuffers"))

    core = state["core"]
    apply_object(machine.nvic, core["nvic"])
    apply_object(machine.systick, core["systick"])
    apply_object(machine.scb, core["scb"])
    impure = machine.gpio.impure_callbacks      # object ids: this process's
    apply_object(machine.gpio, core["gpio"])
    machine.gpio.impure_callbacks = impure

    # Registers last: a peripheral's restore must not be able to disturb them.
    uc = emulator.uc
    registers = state["registers"]
    lookup = dict(BANKED_REGISTERS + CORE_REGISTERS + FP_REGISTERS)
    for name, _reg in BANKED_REGISTERS + CORE_REGISTERS + FP_REGISTERS:
        if name in registers:
            try:
                uc.reg_write(lookup[name], registers[name])
            except UcError as exc:
                log.debug("restore: register %s: %s", name, exc)

    emu_state = state["emulator"]
    emulator.cycles = emu_state["cycles"]
    emulator.stats.instructions = emu_state["instructions"]
    emulator.stats.exceptions_taken = emu_state["exceptions_taken"]
    emulator.stats.blocks = emu_state["blocks"]
    emulator.powered_off = emu_state["powered_off"]
    emulator.power_off_reason = emu_state["power_off_reason"]
    emulator._hold_armed = emu_state["hold_armed"]
    # A restored machine has not requested a stop; clearing this is what lets
    # run() be called straight afterwards.
    emulator._stop_requested = None
    emulator.system.reset_requested = False
    # Peripheral state changed wholesale underneath the decode caches.
    machine.bus._cache.clear()
    machine.bus.forget()


# ---------------------------------------------------------------------------
# Files
# ---------------------------------------------------------------------------


class _SafeUnpickler(pickle.Unpickler):
    """Refuses to build any class, so a snapshot cannot execute code.

    A snapshot only ever holds builtin containers and scalars, so there is
    nothing legitimate for ``find_class`` to do. Raising unconditionally is
    both the strictest possible policy and, here, a complete one.
    """

    def find_class(self, module: str, name: str):
        raise pickle.UnpicklingError(
            f"refusing to load {module}.{name} from a snapshot: snapshots "
            f"contain plain data only, so this file is corrupt or hostile"
        )


def save_snapshot(emulator: "Emulator", path: str | Path) -> Path:
    """Write the machine to `path`. Returns the path written."""
    target = Path(path)
    payload = zlib.compress(pickle.dumps(capture(emulator), protocol=4), 6)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(MAGIC + payload)
    log.info(
        "snapshot written to %s (%.1f KiB, at %s instructions)",
        target, len(payload) / 1024, f"{emulator.stats.instructions:,}",
    )
    return target


def load_snapshot(path: str | Path) -> dict:
    """Read a snapshot file into plain data, without applying it."""
    raw = Path(path).read_bytes()
    if not raw.startswith(MAGIC):
        raise ValueError(f"{path} is not a stm32emu snapshot")
    body = zlib.decompress(raw[len(MAGIC):])
    return _SafeUnpickler(io.BytesIO(body)).load()


def restore_snapshot(
    emulator: "Emulator", path: str | Path, strict: bool = True
) -> None:
    """Load `path` and apply it to `emulator`."""
    state = load_snapshot(path)
    apply(emulator, state, strict=strict)
    log.info(
        "restored %s at %s instructions, pc=0x%08x",
        path, f"{emulator.stats.instructions:,}",
        emulator.uc.reg_read(ac.UC_ARM_REG_PC),
    )

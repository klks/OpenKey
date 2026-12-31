# SPDX-License-Identifier: GPL-3.0-or-later
"""The emulated system: Unicorn instance, memory map and machine."""

from __future__ import annotations

import logging
from pathlib import Path
from typing import TYPE_CHECKING

from unicorn import (
    UC_ARCH_ARM,
    UC_MODE_LITTLE_ENDIAN,
    UC_MODE_MCLASS,
    UC_MODE_THUMB,
    UC_PROT_ALL,
    UC_PROT_EXEC,
    UC_PROT_READ,
    UC_PROT_WRITE,
    Uc,
    UcError,
)
from unicorn import arm_const as ac

from . import speed
from .config import Config
from .machine import Machine
from .util import round_up

if TYPE_CHECKING:
    from .peripherals.bus import PeripheralBus

log = logging.getLogger(__name__)

CPU_MODELS = {
    "cortex-m3": ac.UC_CPU_ARM_CORTEX_M3,
    "cortex-m4": ac.UC_CPU_ARM_CORTEX_M4,
    "cortex-m7": ac.UC_CPU_ARM_CORTEX_M7,
    "cortex-m33": ac.UC_CPU_ARM_CORTEX_M33,
}

#: Unicorn requires mappings aligned to this.
PAGE_SIZE = 0x1000


class System:
    """Holds everything the peripherals need while servicing an access."""

    def __init__(self, uc: Uc, machine: Machine, config: Config):
        self.uc = uc
        self.machine = machine
        self.config = config
        self.reset_requested = False
        #: Set by the emulator so peripherals can report the current cycle.
        self.clock = None

    @property
    def peripherals(self) -> "PeripheralBus":
        return self.machine.bus

    @property
    def nvic(self):
        return self.machine.nvic

    @property
    def devices(self):
        return self.machine.devices

    def request_reset(self) -> None:
        self.reset_requested = True
        self.uc.emu_stop()

    def exception_ready(self) -> None:
        """Firmware just pended an exception that can preempt right now
        (PendSV, STIR, an ISPR write): end the chunk so it is taken before
        the next instruction, as on the core, rather than up to a chunk
        later. See Emulator.deliver_now."""
        deliver = getattr(self.clock, "deliver_now", None)
        if deliver is not None:
            deliver()

    def peek_memory(self, addr: int, length: int) -> bytes:
        """Read memory the way a debugger should: without side effects.

        `uc.mem_read` over an `mmio_map` region calls the peripheral read
        callbacks, so a GDB `x` over USART1 used to pop its receive queue and
        a peripheral view re-read on every halt drained it. MMIO is served
        from :meth:`PeripheralBus.peek` instead; everything else is plain
        memory. Raises `UcError` for unmapped memory, as `mem_read` does.
        """
        out = bytearray()
        end = addr + length
        ranges = self.machine.mmio_ranges
        while addr < end:
            mmio = next(((s, e) for s, e in ranges if s <= addr < e), None)
            if mmio is None:
                # Plain memory up to the next MMIO range (or the end).
                stop = min([end] + [s for s, _ in ranges if addr < s < end])
                out += self.uc.mem_read(addr, stop - addr)
                addr = stop
                continue
            stop = min(end, mmio[1])
            bus = self.peripherals
            while addr < stop:
                n = min(4 - (addr & 3), stop - addr)
                n = 2 if n == 3 else n
                value = bus.peek(self, addr, n)
                out += value.to_bytes(n, "little")
                addr += n
        return bytes(out)

    # -- convenience for tests and scripts ---------------------------------

    def read_u32(self, addr: int) -> int:
        return int.from_bytes(self.uc.mem_read(addr, 4), "little")

    def write_u32(self, addr: int, value: int) -> None:
        self.uc.mem_write(addr, (value & 0xFFFF_FFFF).to_bytes(4, "little"))

    def reg(self, name: str) -> int:
        return self.uc.reg_read(getattr(ac, f"UC_ARM_REG_{name.upper()}"))


def create_unicorn(config: Config) -> Uc:
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS | UC_MODE_LITTLE_ENDIAN)
    model = CPU_MODELS.get(config.cpu.core or "cortex-m4")
    if model is not None:
        try:
            uc.ctl_set_cpu_model(model)
        except UcError as exc:
            log.warning("could not select CPU model %s: %s", config.cpu.core, exc)
    return uc


def _permissions(spec: str) -> int:
    prot = 0
    if "r" in spec:
        prot |= UC_PROT_READ
    if "w" in spec:
        prot |= UC_PROT_WRITE
    if "x" in spec:
        prot |= UC_PROT_EXEC
    return prot or UC_PROT_ALL


def map_memory(uc: Uc, config: Config) -> None:
    """Map every configured region and load its contents."""
    for region in config.regions:
        assert region.start is not None and region.size is not None
        size = round_up(region.size, PAGE_SIZE)
        try:
            uc.mem_map(region.start, size, _permissions(region.permissions))
        except UcError as exc:
            raise RuntimeError(
                f"failed to map region {region.name} at 0x{region.start:08x} "
                f"size 0x{size:x}: {exc}"
            ) from exc
        log.debug(
            "mapped %-8s 0x%08x..0x%08x (%d KiB) %s",
            region.name, region.start, region.start + size, size // 1024, region.permissions,
        )

        if region.fill is not None and region.fill != 0:
            uc.mem_write(region.start, bytes([region.fill & 0xFF]) * size)

        if region.load:
            path = config.resolve_path(region.load)
            if not path.is_file():
                searched = [config.base_dir, *config.search_dirs, Path.cwd()]
                where = "\n  ".join(str(d) for d in dict.fromkeys(searched))
                raise FileNotFoundError(
                    f"region {region.name}: firmware image {region.load!r} not found.\n"
                    f"Searched:\n  {where}"
                )
            content = path.read_bytes()[region.load_offset :]
            if len(content) > size:
                # Never benign: the cut tail usually holds the scatter-load
                # region table, and firmware then reads a null entry and
                # branches to 0. Say what to change, since the fix is the
                # board file rather than the image.
                log.error(
                    "%s: image is 0x%x bytes but the region is only 0x%x -- "
                    "truncating 0x%x bytes off the end. Enlarge the region "
                    "(and the flash-size patch) to at least 0x%x.",
                    region.name, len(content), size, len(content) - size, len(content),
                )
                content = content[:size]
            uc.mem_write(region.start, content)
            size_text = (
                f"{len(content) / 1024:.1f} KiB" if len(content) >= 1024 else f"{len(content)} B"
            )
            log.info("loaded %s (%s) at 0x%08x", path.name, size_text, region.start)

    if config.cpu.alias_flash_at_zero:
        _alias_flash_at_zero(uc, config)

    flash = config.flash_region if config.cpu.alias_flash_at_zero else None
    for patch in config.patches:
        assert patch.data is not None
        uc.mem_write(patch.start, patch.data)
        # The mirror at 0 is a copy taken above, so a patch to flash has to
        # land in it too -- otherwise a read through address 0 (a vector
        # fetch, a null-pointer read) sees the unpatched bytes.
        if (flash is not None and flash.start is not None and flash.size
                and flash.start <= patch.start < flash.start + flash.size):
            try:
                uc.mem_write(patch.start - flash.start, patch.data)
            except UcError:
                pass
        log.info(
            "patched 0x%08x with %s%s",
            patch.start,
            patch.data.hex(" "),
            # Comments are often a paragraph explaining *why* the patch exists.
            # The log wants the gist, not the essay; the board file has the rest.
            f"  # {_first_line(patch.comment)}" if patch.comment else "",
        )


def _first_line(text: str, limit: int = 80) -> str:
    """First sentence-ish of a possibly long YAML block comment."""
    line = " ".join(text.split())
    return line if len(line) <= limit else line[: limit - 3].rstrip() + "..."


def _alias_flash_at_zero(uc: Uc, config: Config) -> None:
    """Mirror the flash at address 0, the way the part does with BOOT0 low.

    A copy rather than a true alias: firmware cannot write flash without going
    through the flash controller, so the two can never diverge in a way it can
    observe. What this buys is that a null-pointer *read* returns the same
    thing it would on silicon -- the initial stack pointer -- instead of zero.
    """
    flash = config.flash_region
    if flash is None or flash.start is None or flash.size is None:
        log.warning("alias_flash_at_zero: no flash region to mirror")
        return

    size = round_up(flash.size, PAGE_SIZE)
    try:
        uc.mem_map(0, size, UC_PROT_ALL)
    except UcError as exc:
        log.warning("alias_flash_at_zero: could not map 0x0..0x%x: %s", size, exc)
        return
    uc.mem_write(0, bytes(uc.mem_read(flash.start, size)))
    log.debug(
        "mirrored flash 0x%08x at 0x00000000 (%d KiB)", flash.start, size // 1024
    )


def bind_peripherals(uc: Uc, system: System) -> None:
    """Route MMIO address ranges through the peripheral bus."""
    bus = system.peripherals
    fast = speed.enabled("mmio")

    for start, end in system.machine.mmio_ranges:
        read_cb = bus.read_callback(system, start)

        def write_cb(uc_, offset, size, value, user_data, _start=start):
            try:
                bus.write(system, _start + offset, size, value)
            except Exception:
                log.exception("error writing peripheral at 0x%08x", _start + offset)

        if fast:
            _mmio_map_direct(uc, start, end - start, read_cb,
                             bus.write_callback(system, start))
        else:
            uc.mmio_map(start, end - start, read_cb, None, write_cb, None)
        log.debug("MMIO 0x%08x..0x%08x", start, end)


def _mmio_map_direct(uc, start: int, size: int, read_cb, write_cb) -> None:
    """`uc.mmio_map` without the binding's two extra Python frames per access.

    Uses unicorn 2.1.x internals; falls back to the public call without them.
    """
    try:
        from unicorn.unicorn_py3.unicorn import MMIO_READ_CFUNC, MMIO_WRITE_CFUNC, uclib

        handle, keep = uc._uch, uc._mmio_callbacks
    except (ImportError, AttributeError):
        uc.mmio_map(start, size, read_cb, None, write_cb, None)
        return

    def failed(exc):
        # As the binding does: keep the first, stop, re-raise from emu_start.
        if uc._hook_exception is None:
            uc._hook_exception = exc
        uc.emu_stop()

    @MMIO_READ_CFUNC
    def read(_handle, offset, width, _key):
        try:
            return read_cb(uc, offset, width, None)
        except BaseException as exc:
            failed(exc)
            return 0

    @MMIO_WRITE_CFUNC
    def write(_handle, offset, width, value, _key):
        try:
            write_cb(uc, offset, width, value, None)
        except BaseException as exc:
            failed(exc)

    status = uclib.uc_mmio_map(handle, start, size, read, 0, write, 0)
    if status:
        raise UcError(status)
    keep[(start, start + size)] = (read, write)


def build_system(config: Config, svd) -> System:
    """Create the Unicorn instance, memory map, machine and MMIO bindings.

    External devices must be attached to ``machine.devices`` before this is
    called, because peripherals bind their device at construction time.
    """
    uc = create_unicorn(config)
    map_memory(uc, config)

    machine = Machine(config, svd)
    system = System(uc, machine, config)
    return system


def finish_system(system: System) -> None:
    """Build peripherals and wire them into Unicorn. Call after devices are attached."""
    system.machine.build()
    bind_peripherals(system.uc, system)

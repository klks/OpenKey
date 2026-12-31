# SPDX-License-Identifier: GPL-3.0-or-later
"""Address decoding for memory-mapped peripherals.

Unicorn gives us one callback per MMIO access. This module turns a raw address
into (peripheral, offset), handling:

* **Bit-banding** -- the Cortex-M3/M4 alias regions where each word maps to a
  single bit of a byte in the underlying region.
* **Sub-word access** -- firmware writing a byte or halfword into a 32-bit
  register.
* **Fast dispatch** -- a memoising dict in front of a bisect over sorted
  peripheral spans, because this is the hottest Python code in the emulator.
"""

from __future__ import annotations

import logging
from bisect import bisect_right
from typing import TYPE_CHECKING

from unicorn import UcError
from unicorn.arm_const import UC_ARM_REG_PC

from .base import Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

# Bit-band alias windows (Cortex-M3/M4, identical on F1 and F4).
SRAM_BITBAND_BASE = 0x2000_0000
SRAM_BITBAND_ALIAS = 0x2200_0000
SRAM_BITBAND_ALIAS_END = 0x2400_0000
PERIPH_BITBAND_BASE = 0x4000_0000
PERIPH_BITBAND_ALIAS = 0x4200_0000
PERIPH_BITBAND_ALIAS_END = 0x4400_0000

# The external-memory banks (FSMC/FMC). Accesses here are raw bus cycles to an
# external device, not register accesses, so they are not word-aligned first.
EXT_MEM_START = 0x6000_0000
EXT_MEM_END = 0xA000_0000

#: Masks for narrow accesses, indexed by size in bytes.
SIZE_MASKS = {1: 0xFF, 2: 0xFFFF, 3: 0xFF_FFFF, 4: 0xFFFF_FFFF}


def bitband_decode(addr: int) -> tuple[int, int] | None:
    """Map a bit-band alias address to ``(target_byte_addr, bit_in_byte)``.

    Per ARMv7-M, each *byte* of the bit-band region is aliased by 32 bytes
    (8 bits x 4 bytes per bit)::

        alias = alias_base + byte_offset * 32 + bit_number * 4

    so ``byte_offset = offset // 32`` and ``bit_number = (offset % 32) // 4``,
    with ``bit_number`` in 0..7.
    """
    if PERIPH_BITBAND_ALIAS <= addr < PERIPH_BITBAND_ALIAS_END:
        offset = addr - PERIPH_BITBAND_ALIAS
        return PERIPH_BITBAND_BASE + (offset >> 5), (offset & 0x1F) >> 2
    if SRAM_BITBAND_ALIAS <= addr < SRAM_BITBAND_ALIAS_END:
        offset = addr - SRAM_BITBAND_ALIAS
        return SRAM_BITBAND_BASE + (offset >> 5), (offset & 0x1F) >> 2
    return None


class PeripheralBus:
    """Owns every peripheral and routes accesses to them."""

    def __init__(self, trace_level: int = 0):
        self._periphs: list[Peripheral] = []
        self._starts: list[int] = []
        self._sorted: list[Peripheral] = []
        self._cache: dict[int, Peripheral | None] = {}
        #: Fast path for the overwhelmingly common case: a plain aligned-or-not
        #: register access to a known peripheral, with no bit-band alias, no
        #: external-memory bank and no tracing. Maps address -> (peripheral,
        #: offset-within-peripheral, right-shift). Firmware busy-waiting on a
        #: status register hits this millions of times, so the decode is worth
        #: doing once per address rather than once per access.
        self._fast: dict[int, tuple] = {}
        #: Every SVD peripheral, used only to name addresses in trace output.
        self._debug_starts: list[int] = []
        self._debug: list = []
        self._trace_level = trace_level
        self.tickers: list[Peripheral] = []
        self._dma: list[Peripheral] = []
        #: Writes' counterpart of _fast: address -> (peripheral, offset,
        #: byte lane).  Only filled by write_callback's users.
        self._wfast: dict[int, tuple] = {}
        #: Addresses that produced a "no peripheral here" warning, so we only
        #: complain once per address instead of once per access.
        self._warned: set[int] = set()
        self._profiling = False
        self._no_ram_warned = False
        #: address -> [reads, writes], only while profiling.
        self._profile: dict[int, list[int]] = {}
        #: address -> {pc: count}, so the report can say *who* is accessing.
        self._profile_pcs: dict[int, dict[int, int]] = {}

    @property
    def trace_level(self) -> int:
        return self._trace_level

    @trace_level.setter
    def trace_level(self, value: int) -> None:
        """Turning tracing on has to invalidate the fast path, or addresses
        already cached would keep bypassing the trace."""
        self._trace_level = value
        self.forget()

    # -- profiling ----------------------------------------------------------

    @property
    def profiling(self) -> bool:
        return self._profiling

    @profiling.setter
    def profiling(self, value: bool) -> None:
        """Count accesses per address.

        Same invalidation as :attr:`trace_level`, and for the same reason: the
        fast path returns before any counting happens, so an address cached
        before profiling started would never be counted. While profiling is on
        nothing is added to ``_fast`` either, which is what makes the counts
        complete -- and what makes this cost throughput, so it is opt-in.
        """
        self._profiling = bool(value)
        self.forget()

    def forget(self) -> None:
        """Drop both decode caches (in place: callbacks hold them)."""
        self._fast.clear()
        self._wfast.clear()

    #: Distinct call sites remembered per address. A handful is enough to
    #: name the loop; the cap stops a pathological board growing this.
    MAX_SITES_PER_ADDRESS = 16
    #: Record the call site on one access in this many. The report quotes
    #: shares rather than totals, which sampling leaves correct.
    SITE_SAMPLE = 32

    def profile_reset(self) -> None:
        self._profile.clear()
        self._profile_pcs.clear()

    def profile_top(self, limit: int = 20) -> list[tuple[int, int, int, str]]:
        """Busiest addresses as ``(addr, reads, writes, description)``.

        This is the mechanical version of the hunt described in ``CLAUDE.md``:
        a board stuck on an unmodelled status bit shows one register with a
        huge count and almost nothing else, while a healthy one shows its
        delay timer alongside whatever it is actually driving.
        """
        rows = sorted(
            self._profile.items(), key=lambda kv: kv[1][0] + kv[1][1], reverse=True
        )
        return [
            (addr, counts[0], counts[1], self.describe(addr))
            for addr, counts in rows[:limit]
        ]

    def profile_by_peripheral(self) -> list[tuple[str, int]]:
        """Total accesses per peripheral, busiest first."""
        totals: dict[str, int] = {}
        for addr, (reads, writes) in self._profile.items():
            name = self._owner(addr)
            totals[name] = totals.get(name, 0) + reads + writes
        return sorted(totals.items(), key=lambda kv: kv[1], reverse=True)

    def _owner(self, addr: int) -> str:
        """Which peripheral an address belongs to, following bit-band aliases.

        Attributing an alias to `????` splits one peripheral's traffic in two
        and hides whichever half is aliased, which is the opposite of what the
        profile is for.
        """
        name = self._owner_direct(addr)
        if name is not None:
            return name
        banded = bitband_decode(addr)
        if banded is not None:
            inner = self._owner_direct(banded[0] & ~3)
            if inner is not None:
                return inner
        return "????"

    def _owner_direct(self, addr: int) -> str | None:
        i = bisect_right(self._debug_starts, addr) - 1
        if i >= 0:
            p = self._debug[i]
            if addr < p.base + p.size:
                return p.name
        owner = self.find(addr)
        return owner.name if owner is not None else None

    @property
    def profile_total(self) -> int:
        return sum(r + w for r, w in self._profile.values())

    def _count(self, addr: int, write: bool, sys: "System" | None = None) -> None:
        entry = self._profile.get(addr)
        if entry is None:
            entry = self._profile[addr] = [0, 0]
        entry[1 if write else 0] += 1
        # Sample the call site rather than reading PC on every access. A
        # `uc.reg_read` per access cost 2.3x on top of profiling -- 3.34 MIPS
        # down to 1.48 -- and buys nothing, because what the
        # report needs is which sites dominate, not an exact tally. One in
        # SITE_SAMPLE keeps the ranking and gives the cost back.
        if sys is not None and (entry[0] + entry[1]) % self.SITE_SAMPLE == 0:
            self._count_pc(addr, sys)

    def _count_pc(self, addr: int, sys: "System") -> None:
        """Remember which instruction made the access.

        The profile answers "what is this board hammering"; without this it
        cannot answer "and from where", which is the half you need to go and
        read the code. Finding the poller otherwise means bisecting with
        breakpoints, which fails when a frequent SysTick handler means the PC
        at any stop is almost always the handler rather than the loop doing
        the polling.

        Reading PC per access is why this is only done while profiling, which
        is opt-in and already documented as costing throughput. The per-address
        table is capped so a board that touches one register from thousands of
        sites cannot grow it without bound.
        """
        try:
            pc = sys.uc.reg_read(UC_ARM_REG_PC)
        except Exception:          # pragma: no cover - defensive
            return
        sites = self._profile_pcs.get(addr)
        if sites is None:
            sites = self._profile_pcs[addr] = {}
        if pc in sites:
            sites[pc] += 1
        elif len(sites) < self.MAX_SITES_PER_ADDRESS:
            sites[pc] = 1

    def profile_sites(self, addr: int, limit: int = 3) -> list[tuple[int, int]]:
        """Busiest program counters for one address, most frequent first.

        Counts are *samples* (one access in `SITE_SAMPLE`), so compare them
        with each other rather than with the access totals.
        """
        sites = self._profile_pcs.get(addr, {})
        return sorted(sites.items(), key=lambda kv: kv[1], reverse=True)[:limit]

    # -- registration -------------------------------------------------------

    def add(self, periph: Peripheral) -> None:
        # Any change to the map invalidates the decoded caches.
        self._cache.clear()
        self._fast.clear()
        self._periphs.append(periph)
        self._wfast.clear()
        if hasattr(periph, "armed"):
            self._dma.append(periph)
        if periph.needs_tick:
            self.tickers.append(periph)

    def add_debug_info(self, svd_peripherals) -> None:
        """Register SVD peripherals for address naming in traces."""
        entries = sorted(svd_peripherals, key=lambda p: p.base)
        self._debug = entries
        self._debug_starts = [p.base for p in entries]

    def finish(self) -> None:
        """Sort and validate spans. Call once after all peripherals are added."""
        self._sorted = sorted(self._periphs, key=lambda p: p.base)
        self._starts = [p.base for p in self._sorted]
        self._cache.clear()

        for a, b in zip(self._sorted, self._sorted[1:]):
            if a.base + a.size > b.base:
                log.warning(
                    "peripheral spans overlap: %s [0x%08x+0x%x] and %s [0x%08x+0x%x]",
                    a.name, a.base, a.size, b.name, b.base, b.size,
                )

    def __iter__(self):
        return iter(self._sorted or self._periphs)

    def get(self, name: str) -> Peripheral | None:
        for p in self._periphs:
            if p.name == name:
                return p
        return None

    # -- lookup -------------------------------------------------------------

    def find(self, addr: int) -> Peripheral | None:
        """Resolve an address to a peripheral, memoised per address."""
        try:
            return self._cache[addr]
        except KeyError:
            pass
        result = self._lookup(addr)
        # Bound the cache; firmware touching a huge address span (FSMC framebuffer
        # writes) would otherwise grow it without limit.
        if len(self._cache) < 65536:
            self._cache[addr] = result
        return result

    def _lookup(self, addr: int) -> Peripheral | None:
        i = bisect_right(self._starts, addr) - 1
        if i < 0:
            return None
        p = self._sorted[i]
        if addr < p.base + p.size:
            return p
        return None

    def describe(self, addr: int) -> str:
        """Human-readable ``addr=... peri=... reg=...`` for trace output.

        Bit-band aliases resolve to the register and bit they act on. They are
        not a curiosity: firmware that sets one GPIO pin at a time goes
        through them, and they can be a large share of all MMIO.
        """
        target = self._named(addr)
        if target is not None:
            return target

        banded = bitband_decode(addr)
        if banded is not None:
            byte_addr, bit = banded
            # The bit within the containing 32-bit register, not within the
            # aliased byte -- the same arithmetic the read/write path uses.
            position = (byte_addr & 3) * 8 + bit
            inner = self._named(byte_addr & ~3)
            if inner is not None:
                return f"{inner} bit={position} (bit-band 0x{addr:08x})"
            return (f"addr=0x{addr:08x} peri=???? "
                    f"(bit-band of 0x{byte_addr:08x} bit {position})")
        return f"addr=0x{addr:08x} peri=????"

    def _named(self, addr: int) -> str | None:
        i = bisect_right(self._debug_starts, addr) - 1
        if i >= 0:
            p = self._debug[i]
            if addr < p.base + p.size:
                return f"addr=0x{addr:08x} peri={p.name} reg={p.reg_name(addr - p.base)}"
        # Not every peripheral is an SVD one: the FSMC's external banks appear in no
        # SVD, so fall back to the peripheral handling the address.
        owner = self.find(addr)
        if owner is not None:
            return f"addr=0x{addr:08x} peri={owner.name} +0x{addr - owner.base:x}"
        return None

    def svd_register(self, addr: int):
        """The SVD Register at an absolute address, if known."""
        i = bisect_right(self._debug_starts, addr) - 1
        if i >= 0:
            p = self._debug[i]
            if addr < p.base + p.size:
                return p.register_at(addr - p.base)
        return None

    # -- access -------------------------------------------------------------

    def read(self, sys: "System", addr: int, size: int) -> int:
        hit = self._fast.get(addr)
        if hit is not None:
            read, offset, shift = hit
            value = read(sys, offset, 4)
            if shift:
                value >>= shift
            return value & SIZE_MASKS[size]
        return self._read_slow(sys, addr, size)

    def read_callback(self, sys: "System", start: int):
        """A Unicorn MMIO read callback with :meth:`read`'s fast path INLINED.

        Unicorn already spends two Python frames per access (its `uccallback`
        wrapper and `__mmio_map_read_cb`); at ~100M accesses a run, dropping
        the third is a measured 2.6%. It lives beside the body it duplicates
        so the pair cannot drift apart unseen.
        """
        fast = self._fast       # only ever cleared in place, never rebound
        slow = self._read_slow

        def read_cb(uc_, offset, size, user_data,
                    _start=start, _fast=fast, _slow=slow,
                    _masks=SIZE_MASKS, _sys=sys):
            try:
                addr = _start + offset
                hit = _fast.get(addr)
                if hit is not None:
                    read, off, shift = hit
                    value = read(_sys, off, 4)
                    if shift:
                        value >>= shift
                    return value & _masks[size]
                return _slow(_sys, addr, size)
            except Exception:
                log.exception("error reading peripheral at 0x%08x", _start + offset)
                return 0

        return read_cb

    def write_callback(self, sys: "System", start: int):
        """A Unicorn MMIO write callback that decodes each register once."""
        fast = self._wfast

        def write_cb(uc_, offset, size, value, user_data):
            try:
                addr = start + offset
                hit = fast.get(addr)
                if hit is None:
                    self.write(sys, addr, size, value)
                    self._remember_write(addr)
                    return
                p, off, lane = hit
                if size < 4:
                    mask = ((1 << (8 * size)) - 1) << (8 * lane)
                    value = p.merge_narrow(sys, off, (value << (8 * lane)) & mask, mask)
                p.write(sys, off, value & 0xFFFF_FFFF, 4)
            except Exception:
                log.exception("error writing peripheral at 0x%08x", start + offset)

        return write_cb

    def _remember_write(self, addr: int) -> None:
        """Cache a plain register; anything special stays on write()."""
        if (self._trace_level >= 3 or self._profiling or len(self._wfast) >= 65536
                or bitband_decode(addr) is not None or EXT_MEM_START <= addr < EXT_MEM_END):
            return
        p = self.find(addr & ~3)
        if p is not None and not p.wants_raw_access:
            self._wfast[addr] = (p, (addr & ~3) - p.base, addr & 3)

    def _read_slow(self, sys: "System", addr: int, size: int) -> int:
        if self._profiling:
            self._count(addr, write=False, sys=sys)
        bb = bitband_decode(addr)
        if bb is not None:
            target, bit = bb
            if target < PERIPH_BITBAND_BASE:
                # SRAM alias: the target is ordinary mapped memory.
                try:
                    return (sys.uc.mem_read(target, 1)[0] >> bit) & 1
                except UcError:
                    self._warn_no_ram(addr, "read")
                    return 0
            # Peripheral registers are word-oriented, so read the containing
            # word and pick the bit out of it.
            bit_in_word = ((target & 3) * 8) + bit
            return (self.read(sys, target & ~3, 4) >> bit_in_word) & 1

        raw = EXT_MEM_START <= addr < EXT_MEM_END
        if raw:
            p = self.find(addr)
            if p is None:
                return 0
            return p.read(sys, addr - p.base, size)

        # Registers are 32-bit; narrow reads take a slice of the containing word.
        aligned = addr & ~3
        byte_offset = addr & 3
        p = self.find(aligned)
        if p is None:
            self._warn_unmapped(addr, "read")
            return 0

        if p.wants_raw_access:
            # The access width is part of the meaning, not an implementation
            # detail to be normalised away: an ITM stimulus port emits one,
            # two or four bytes depending on how firmware stored to it. Such
            # peripherals never enter the fast path, since what is cached
            # there is precisely the alignment maths being skipped here.
            return p.read(sys, addr - p.base, size) & SIZE_MASKS[size]

        offset = aligned - p.base
        shift = 8 * byte_offset
        value = p.read(sys, offset, 4)
        if shift:
            value >>= shift
        if size < 4:
            value &= (1 << (8 * size)) - 1

        if self.trace_level >= 3:
            # Tracing has to see every access, so this address stays on the
            # slow path for as long as tracing is on.
            log.debug("read:  %s -> 0x%0*x", self.describe(addr), size * 2, value)
        elif self._profiling:
            pass                # counting needs every access to come through here
        elif len(self._fast) < 65536:
            # Bounded like _cache: firmware writing across a large external
            # window would otherwise grow this without limit.
            # The BOUND method, not the peripheral: binding `p.read` costs a
            # fresh method object on every one of ~100M accesses per run.
            self._fast[addr] = (p.read, offset, shift)
        return value & 0xFFFF_FFFF

    def write(self, sys: "System", addr: int, size: int, value: int) -> None:
        if self._profiling:
            self._count(addr, write=True, sys=sys)
        bb = bitband_decode(addr)
        if bb is not None:
            target, bit = bb
            if target < PERIPH_BITBAND_BASE:
                try:
                    byte = sys.uc.mem_read(target, 1)[0]
                    byte = (byte | (1 << bit)) if (value & 1) else (byte & ~(1 << bit) & 0xFF)
                    sys.uc.mem_write(target, bytes([byte]))
                except UcError:
                    self._warn_no_ram(addr, "write")
                return
            word = target & ~3
            bit_in_word = ((target & 3) * 8) + bit
            current = self.read(sys, word, 4)
            if value & 1:
                current |= 1 << bit_in_word
            else:
                current &= ~(1 << bit_in_word) & 0xFFFF_FFFF
            self.write(sys, word, 4, current)
            return

        raw = EXT_MEM_START <= addr < EXT_MEM_END
        if raw:
            p = self.find(addr)
            if p is not None:
                p.write(sys, addr - p.base, value, size)
            return

        aligned = addr & ~3
        byte_offset = addr & 3
        p = self.find(aligned)
        if p is None:
            self._warn_unmapped(addr, "write")
            return

        if p.wants_raw_access:
            if self.trace_level >= 3:
                log.debug("write: %s <- 0x%0*x", self.describe(addr), size * 2, value)
            p.write(sys, addr - p.base, value, size)
            return

        if size < 4:
            # Merge the narrow write into the register -- against a
            # side-effect-free peek, never a read: see merge_narrow.
            mask = ((1 << (8 * size)) - 1) << (8 * byte_offset)
            value = p.merge_narrow(
                sys, aligned - p.base, (value << (8 * byte_offset)) & mask, mask
            )

        if self.trace_level >= 3:
            log.debug("write: %s <- 0x%08x", self.describe(addr), value)

        p.write(sys, aligned - p.base, value & 0xFFFF_FFFF, 4)

    def peek(self, sys: "System", addr: int, size: int = 4) -> int:
        """What firmware would read at ``addr``, without any read side effect.

        For the emulator's own looks at peripheral space -- a debugger's
        memory view, a `--watch` trace -- which must not pop a FIFO, clear a
        flag or latch a clock the way a firmware read does. Neither counted
        by the profiler nor cached on the fast path.
        """
        bb = bitband_decode(addr)
        if bb is not None:
            target, bit = bb
            if target < PERIPH_BITBAND_BASE:
                return (sys.uc.mem_read(target, 1)[0] >> bit) & 1
            bit_in_word = ((target & 3) * 8) + bit
            return (self.peek(sys, target & ~3, 4) >> bit_in_word) & 1

        if EXT_MEM_START <= addr < EXT_MEM_END:
            p = self.find(addr)
            return 0 if p is None else p.peek(sys, addr - p.base) & SIZE_MASKS[size]

        aligned = addr & ~3
        p = self.find(aligned)
        if p is None:
            return 0
        if p.wants_raw_access:
            return p.peek(sys, addr - p.base) & SIZE_MASKS[size]
        return (p.peek(sys, aligned - p.base) >> (8 * (addr & 3))) & SIZE_MASKS[size]

    def _warn_no_ram(self, addr: int, kind: str) -> None:
        """A bit-band alias past the end of RAM.  Once: firmware sweeps them."""
        if not self._no_ram_warned:
            self._no_ram_warned = True
            log.warning("bit-band %s past the end of RAM at 0x%08x (reads as 0; "
                        "further ones are not logged)", kind, addr)

    def _warn_unmapped(self, addr: int, kind: str) -> None:
        if addr in self._warned:
            return
        self._warned.add(addr)
        log.warning("%s to unimplemented peripheral space: %s", kind, self.describe(addr))

    # -- periodic -----------------------------------------------------------

    def dma_armed(self) -> bool:
        """True while a DMA channel may move memory during a pump."""
        for p in self._dma:
            if p.armed:
                return True
        return False

    def tick(self, sys: "System", cycles: int) -> None:
        for p in self.tickers:
            p.tick(sys, cycles)

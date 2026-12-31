# SPDX-License-Identifier: GPL-3.0-or-later
"""Symbol names for addresses.

Reverse-engineering a stripped image gives you addresses; building your own
firmware gives you an ELF full of names. Feeding that ELF back in is the
difference between ``pc=0x08000f0e`` and ``pc=0x08000f0e (uart_write+0x1a)``
in every fault report, stack dump and disassembly line.

Only the ELF symbol table is read, and by hand: `pyelftools` would be another
dependency for perhaps eighty lines of struct unpacking, and this has to cope
with whatever the arm-none-eabi toolchain emits rather than the
general case. Both ELF32 endiannesses are handled; ARM firmware is
little-endian in practice.

A plain ``name -> address`` map (``nm`` output, or one produced by an IDA
script) is also accepted, so images with no ELF are not left out.
"""

from __future__ import annotations

import logging
import re
import struct
from bisect import bisect_right
from pathlib import Path

log = logging.getLogger(__name__)

ELF_MAGIC = b"\x7fELF"

#: st_info & 0xf. We want functions and data objects, not files or sections.
STT_OBJECT = 1
STT_FUNC = 2
KEEP_TYPES = (STT_OBJECT, STT_FUNC)

#: How far past a symbol an address may sit and still be attributed to it.
#: Beyond this the answer is almost certainly "unknown", not "the last symbol
#: plus a huge offset", and a wrong name is worse than none.
MAX_OFFSET = 0x4000


class Symbols:
    """Sorted address -> name table with nearest-below lookup.

    Addresses are taken as given: the *parsers* clear bit 0 of function
    symbols (the Thumb marker is not part of the address) and leave data
    objects alone. Clearing it for everything made every byte-sized object at
    an odd address resolve one byte low -- `watch_at("main_icon_sel")`
    watched its neighbour -- or vanish under a symbol already at the even
    address.

    Names are kept separately from the address table, because several names
    can share an address: weak `*_IRQHandler` aliases of `Default_Handler`,
    `__aeabi_ldiv0` beside `__aeabi_idiv0`. One name per address is shown;
    every name resolves.
    """

    def __init__(self, entries=None):
        self._by_addr: dict[int, str] = {}
        self._by_name: dict[str, int] = {}
        pairs = entries.items() if isinstance(entries, dict) else (entries or ())
        for addr, name in pairs:
            self._insert(addr, name)
        self._addrs: list[int] = sorted(self._by_addr)
        self.source: str = ""

    def _insert(self, addr: int, name: str) -> None:
        self._by_addr.setdefault(addr, name)        # first name is the one shown
        self._by_name.setdefault(name, addr)

    def __len__(self) -> int:
        return len(self._by_name)

    def __bool__(self) -> bool:
        return bool(self._by_addr)

    def add(self, addr: int, name: str) -> None:
        self._by_addr[addr] = name
        self._by_name[name] = addr
        self._addrs = sorted(self._by_addr)

    def lookup(self, addr: int) -> tuple[str, int] | None:
        """Nearest symbol at or below `addr`, as ``(name, offset)``."""
        if not self._addrs:
            return None
        exact = self._by_addr.get(addr)
        if exact is not None:
            return exact, 0             # an odd-address data object, say
        # Otherwise ignore bit 0: function pointers carry it, a PC does not.
        probe = addr & ~1
        i = bisect_right(self._addrs, probe) - 1
        if i < 0:
            return None
        base = self._addrs[i]
        offset = probe - base
        if offset > MAX_OFFSET:
            # Beyond this the answer is almost certainly "unknown" rather than
            # "the last symbol plus a huge offset"; a wrong name is worse.
            return None
        return self._by_addr[base], offset

    def format(self, addr: int) -> str:
        """``name+0x1a`` for `addr`, or an empty string if nothing is near."""
        hit = self.lookup(addr)
        if hit is None:
            return ""
        name, offset = hit
        return name if offset == 0 else f"{name}+0x{offset:x}"

    def resolve(self, name: str) -> int | None:
        """Address of a named symbol, for setting breakpoints by name."""
        return self._by_name.get(name)

    def matching(self, fragment: str) -> list[tuple[str, int]]:
        """Symbols containing `fragment`, sorted by name -- for a caller that
        guessed the name and needs to be told the near misses."""
        found = [(n, a) for n, a in self._by_name.items() if fragment in n]
        return sorted(found)

    def annotate(self, addr: int) -> str:
        """``0x08000f0e (uart_write+0x1a)``, or just the address."""
        text = self.format(addr)
        return f"0x{addr:08x} ({text})" if text else f"0x{addr:08x}"


def _parse_elf(data: bytes) -> list[tuple[int, str]]:
    """Pull STT_FUNC/STT_OBJECT symbols out of an ELF32 image, in table
    order, aliases included."""
    if data[:4] != ELF_MAGIC:
        raise ValueError("not an ELF file")
    if data[4] != 1:
        raise ValueError("only ELF32 is supported (ARM firmware is 32-bit)")
    endian = "<" if data[5] == 1 else ">"

    e_shoff, = struct.unpack_from(endian + "I", data, 0x20)
    e_shentsize, e_shnum = struct.unpack_from(endian + "HH", data, 0x2E)
    if not e_shoff or not e_shnum:
        raise ValueError("no section headers; is this a stripped binary?")

    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        name, sh_type, _flags, _addr, sh_offset, sh_size, sh_link, _info, \
            _align, sh_entsize = struct.unpack_from(endian + "10I", data, off)
        sections.append((name, sh_type, sh_offset, sh_size, sh_link, sh_entsize))

    SHT_SYMTAB = 2
    out: list[tuple[int, str]] = []
    for _name, sh_type, sh_offset, sh_size, sh_link, sh_entsize in sections:
        if sh_type != SHT_SYMTAB or not sh_entsize:
            continue
        strtab = sections[sh_link]
        str_off, str_size = strtab[2], strtab[3]
        blob = data[str_off : str_off + str_size]
        for j in range(sh_size // sh_entsize):
            base = sh_offset + j * sh_entsize
            st_name, st_value, _st_size, st_info, _other, _shndx = \
                struct.unpack_from(endian + "IIIBBH", data, base)
            kind = st_info & 0xF
            if kind not in KEEP_TYPES or not st_value:
                continue
            end = blob.find(b"\0", st_name)
            name = blob[st_name:end].decode("utf-8", "replace")
            if name:
                # Thumb functions have bit 0 set in the symbol value; a data
                # object's bit 0 is part of its address.
                out.append((st_value & ~1 if kind == STT_FUNC else st_value, name))
    if not out:
        raise ValueError("ELF has no symbol table (stripped?)")
    return out


_NM_LINE = re.compile(r"^\s*([0-9a-fA-F]{4,16})\s+(\S)\s+(\S+)\s*$")
_MAP_LINE = re.compile(r"^\s*(\S+)\s*[=:]\s*(?:0x)?([0-9a-fA-F]{4,16})\s*$")


def _parse_text(text: str) -> list[tuple[int, str]]:
    """`nm` output, or plain ``name = 0xADDR`` lines.

    `nm` says which symbols are code (`t`/`T`), and only those have bit 0
    cleared. A bare ``name = addr`` listing does not, and is taken as given.
    """
    out: list[tuple[int, str]] = []
    for line in text.splitlines():
        m = _NM_LINE.match(line)
        if m:
            addr = int(m.group(1), 16)
            out.append((addr & ~1 if m.group(2) in "tT" else addr, m.group(3)))
            continue
        m = _MAP_LINE.match(line)
        if m:
            out.append((int(m.group(2), 16), m.group(1)))
    if not out:
        raise ValueError("no symbols recognised; expected `nm` output or name=0xADDR")
    return out


def load(path: str | Path) -> Symbols:
    """Read an ELF, or an `nm`/``name = 0xADDR`` listing, into a table."""
    path = Path(path)
    data = path.read_bytes()
    if data[:4] == ELF_MAGIC:
        entries = _parse_elf(data)
        kind = "ELF"
    else:
        entries = _parse_text(data.decode("utf-8", "replace"))
        kind = "listing"
    table = Symbols(entries)
    table.source = f"{path.name} ({kind}, {len(table)} symbols)"
    log.info("symbols: loaded %s", table.source)
    return table

# SPDX-License-Identifier: GPL-3.0-or-later
"""Which code actually ran.

The question a reverse-engineering session keeps asking is not "what does this
firmware contain" -- the disassembler already answered that -- but "which of it
runs when I press OK". Recording the basic blocks the CPU enters answers it,
and diffing two recordings answers it precisely::

    stm32emu run board.yaml --restore booted.snap \\
        --coverage idle.drcov -n 5000000

    # ...then again, pressing the key, and compare the two in Lighthouse.

The interactive version is better still, because it needs no second run: from
GDB, ``monitor coverage reset`` at the moment of interest, continue, then
``monitor coverage`` reports only what has run since.

Cost
----

Collecting needs Unicorn's block hook, which is the same order of expense as
the per-instruction hook -- a tight ``b .`` loop is a one-instruction basic
block, so "per block" is not the saving it sounds like. Expect single-digit
MIPS while this is on, and leave it off otherwise. Nothing here is installed
unless coverage is asked for.

Output
------

``.drcov`` writes DynamoRIO's format, which Lighthouse (IDA, Binary Ninja) and
Ghidra's Cartographer both import directly -- checked against both parsers'
own source rather than assumed, and pinned by ``tests/test_coverage_format.py``. Any other extension writes one
``0x...`` address per line, which is what to use for grep, ``comm`` and
Lighthouse's plain-text log parser.
"""

from __future__ import annotations

import logging
import struct
from pathlib import Path
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .config import Config

log = logging.getLogger(__name__)


class Coverage:
    """Basic blocks entered, deduplicated by start address."""

    def __init__(self, config: "Config", path: str | Path | None = None):
        self.config = config
        self.path = Path(path) if path else None
        #: block start address -> block size in bytes.
        self.blocks: dict[int, int] = {}
        #: Every block entry, including repeats. The ratio against
        #: ``len(blocks)`` is how loop-heavy the run was.
        self.entries = 0

    # -- collection ---------------------------------------------------------

    def add(self, address: int, size: int) -> None:
        self.entries += 1
        # Keep the largest size seen: Unicorn can report a partial block when a
        # chunk boundary or a hook cuts one short, and the bigger extent is the
        # real one.
        if size > self.blocks.get(address, 0):
            self.blocks[address] = size

    def reset(self) -> None:
        """Forget everything so far.

        The whole point of the interactive workflow: clear, do one thing, and
        whatever is recorded afterwards is what that one thing ran.
        """
        self.blocks.clear()
        self.entries = 0

    # -- reporting ----------------------------------------------------------

    @property
    def bytes_covered(self) -> int:
        return sum(self.blocks.values())

    def modules(self) -> list[tuple[str, int, int]]:
        """Executable regions as ``(name, start, end)``, in address order."""
        out = []
        for region in self.config.regions:
            if region.start is None or region.size is None:
                continue
            if "x" not in region.permissions:
                continue
            out.append((region.name, region.start, region.start + region.size))
        return sorted(out, key=lambda m: m[1])

    def by_module(self) -> dict[str, list[int]]:
        """Block addresses grouped by the region containing them."""
        modules = self.modules()
        grouped: dict[str, list[int]] = {name: [] for name, _, _ in modules}
        grouped["(outside any region)"] = []
        for addr in sorted(self.blocks):
            for name, start, end in modules:
                if start <= addr < end:
                    grouped[name].append(addr)
                    break
            else:
                grouped["(outside any region)"].append(addr)
        return {k: v for k, v in grouped.items() if v}

    def report(self) -> list[str]:
        out = [
            f"{len(self.blocks):,} unique basic blocks, "
            f"{self.entries:,} entries, {self.bytes_covered:,} bytes of code"
        ]
        for name, addrs in self.by_module().items():
            lo, hi = min(addrs), max(addrs)
            out.append(f"  {name:<12} {len(addrs):>8,} blocks  0x{lo:08x}..0x{hi:08x}")
        return out

    # -- output -------------------------------------------------------------

    def save(self, path: str | Path | None = None) -> Path:
        target = Path(path) if path else self.path
        if target is None:
            raise ValueError("no coverage output path was configured")
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.suffix.lower() == ".drcov":
            self._save_drcov(target)
        else:
            self._save_text(target)
        log.info(
            "coverage written to %s (%d blocks, %d bytes of code)",
            target, len(self.blocks), self.bytes_covered,
        )
        return target

    def _save_text(self, target: Path) -> None:
        lines = [f"0x{addr:08x}\n" for addr in sorted(self.blocks)]
        target.write_text("".join(lines), encoding="ascii")

    def _save_drcov(self, target: Path) -> None:
        """DynamoRIO coverage, version 2.

        The header is text and the block table is binary: one record per block
        of ``(uint32 offset_from_module_base, uint16 size, uint16 module_id)``.
        Blocks outside every executable region are dropped -- there is no
        module to attribute them to -- and counted in the log, because a large
        number of them usually means a region is missing from the board file
        rather than that the firmware jumped into space.
        """
        modules = self.modules()
        if not modules:
            raise ValueError("no executable regions to attribute coverage to")

        header = [
            "DRCOV VERSION: 2",
            "DRCOV FLAVOR: drcov",
            f"Module Table: version 2, count {len(modules)}",
            "Columns: id, base, end, entry, checksum, timestamp, path",
        ]
        for index, (name, start, end) in enumerate(modules):
            header.append(
                f"{index:>3}, 0x{start:016x}, 0x{end:016x}, 0x0000000000000000, "
                f"0x00000000, 0x00000000, {name}"
            )

        records = bytearray()
        kept = dropped = 0
        for addr in sorted(self.blocks):
            for index, (_name, start, end) in enumerate(modules):
                if start <= addr < end:
                    records += struct.pack(
                        "<IHH", addr - start, min(self.blocks[addr], 0xFFFF), index
                    )
                    kept += 1
                    break
            else:
                dropped += 1

        header.append(f"BB Table: {kept} bbs")
        with target.open("wb") as fh:
            fh.write(("\n".join(header) + "\n").encode("ascii"))
            fh.write(records)

        if dropped:
            log.warning(
                "coverage: %d blocks fell outside every executable region and "
                "were dropped; is a region missing from the board file?", dropped
            )

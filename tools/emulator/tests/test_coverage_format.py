# SPDX-License-Identifier: GPL-3.0-or-later
"""The drcov file, checked against the parsers that actually consume it.

`README.md` claims Lighthouse and Ghidra's Cartographer both import our
coverage output directly. Until this file existed, the only thing standing
behind that claim was `test_drcov_output_parses`, which re-read our bytes
using our own idea of the format -- the same shape of non-test as the RSP
suite asserting that a stop reply *arrived*, which hid a broken single-step
for the life of the project.

So the rules below are transcribed from the two real parsers, read at their
sources:

* Lighthouse, `plugins/lighthouse/reader/parsers/drcov.py`
  (github.com/gaasedelen/lighthouse)
* Cartographer, `src/main/java/cartographer/CoverageFile.java`
  (github.com/nccgroup/Cartographer)

They disagree in ways that matter, which is exactly why guessing at "the
format" is not good enough:

| | Lighthouse | Cartographer |
|---|---|---|
| module row split | `", "` | `","`, then `.trim()` each field |
| module id | `int(data[0])` base 10 | `Integer.parseInt(trim)` |
| base address | `int(data[1], 16)` | `parseUnsignedLong(trim minus "0x", 16)` |
| checksum/timestamp | only when there are exactly 7 fields | ignored |
| binary detection | peek 9 bytes for `b"module id"` | peek 6 bytes for `"module"` |
| version | asserts 2 or 3 | any line starting `drcov` |

Writing rows with `", "` and hex fields carrying an explicit `0x` satisfies
both. Seven fields per row is what puts Lighthouse on its checksum/timestamp
branch, and Cartographer ignores the extra two.

The last test here is the one that would catch a real regression rather than a
formatting one: both parsers accept absolute addresses in the block table
quite happily and then highlight the wrong instructions, so the file is only
correct if every record is an offset *from its module's base*.
"""

from __future__ import annotations

import re
import struct

import pytest
from conftest import CODE_BASE, run_until_halt

SNIPPET = """
    movs r0, #0
loop:
    adds r0, r0, #1
    cmp  r0, #4
    blt  loop
    b .
"""


@pytest.fixture
def written(make_target, tmp_path):
    """A real coverage run, saved to a real file."""
    target = make_target(source=SNIPPET)
    target.record_coverage()
    run_until_halt(target, max_instructions=10_000)
    path = target.coverage.save(tmp_path / "run.drcov")
    return target, path, path.read_bytes()


def _split_header(raw: bytes) -> tuple[list[str], bytes]:
    """Header lines and the bytes that follow them, as both parsers see it."""
    text, _, _ = raw.partition(b" bbs\n")
    lines = (text + b" bbs").decode("ascii").split("\n")
    body = raw[len(text) + len(b" bbs\n"):]
    return lines, body


def _module_rows(lines: list[str]) -> list[str]:
    """The rows between the Columns line and the BB table header.

    Sliced by position rather than by guessing at what a row looks like: a
    filter that quietly matched nothing would make every assertion below
    vacuous, which is the failure this suite keeps running into.
    """
    first = lines.index(next(ln for ln in lines if ln.startswith("Columns:"))) + 1
    last = lines.index(next(ln for ln in lines if ln.startswith("BB Table:")))
    rows = lines[first:last]
    assert rows, "no module rows between the Columns and BB Table lines"
    return rows


class TestLighthouseWouldParseIt:
    """Transcribed from Lighthouse's `DrcovData` reader."""

    def test_version_is_one_it_asserts_on(self, written):
        _, _, raw = written
        line = raw.split(b"\n", 1)[0].decode("ascii")
        version = int(line.split(":")[1])
        assert version in (2, 3), "Lighthouse asserts version == 2 or 3"

    def test_the_module_table_header_splits_the_way_it_expects(self, written):
        _, _, raw = written
        lines, _ = _split_header(raw)
        header = next(ln for ln in lines if ln.startswith("Module Table:"))
        _, field_data = header.split(": ", 1)
        version_data, count_data = field_data.split(", ")   # must give exactly 2
        assert version_data.split()[0] == "version"
        assert int(count_data.split()[-1]) >= 1

    def test_module_rows_take_the_seven_field_branch(self, written):
        """`if len(data) == 7` is what makes it read checksum and timestamp;
        with six it silently treats field 4 as the path."""
        _, _, raw = written
        lines, _ = _split_header(raw)
        for row in _module_rows(lines):
            data = row.split(", ")
            assert len(data) == 7, f"{len(data)} fields: not the Windows branch"
            int(data[0])            # base 10, as Lighthouse does
            int(data[1], 16)        # base
            int(data[2], 16)        # end
            int(data[3], 16)        # entry
            int(data[4], 16)        # checksum
            int(data[5], 16)        # timestamp
            assert data[6].strip(), "path must not be empty"

    def test_the_binary_peek_cannot_be_mistaken_for_text(self, written):
        """It reads 9 bytes and compares against `b"module id"`. Our first
        record starts with a small little-endian offset, so the first four
        bytes can never spell `modu`."""
        _, _, raw = written
        _, body = _split_header(raw)
        assert body[:9] != b"module id"

    def test_the_block_table_is_exactly_the_declared_size(self, written):
        """`(DrcovBasicBlock * count)()` then `readinto` -- short files are
        silently half-filled, so the writer has to get this right."""
        _, _, raw = written
        lines, body = _split_header(raw)
        header = next(ln for ln in lines if ln.startswith("BB Table:"))
        count = int(header.split(": ")[1].split()[0])
        assert len(body) == count * 8


class TestCartographerWouldParseIt:
    """Transcribed from Cartographer's `CoverageFile.parseDrCovModule`."""

    MODULE_HEADER = re.compile(r"^Module Table: (?:version (\d+), count )?(\d+)$")
    BB_HEADER = re.compile(r"^BB Table: (\d+) bbs")

    def test_the_first_line_is_recognised(self, written):
        _, _, raw = written
        assert raw.split(b"\n", 1)[0].decode("ascii").lower().startswith("drcov")

    def test_the_module_header_matches_its_regex(self, written):
        _, _, raw = written
        lines, _ = _split_header(raw)
        header = next(ln for ln in lines if ln.startswith("Module Table:"))
        match = self.MODULE_HEADER.match(header)
        assert match, f"Cartographer's regex rejects {header!r}"
        assert int(match.group(2)) >= 1, "module count"

    def test_the_bb_header_matches_its_regex(self, written):
        _, _, raw = written
        lines, _ = _split_header(raw)
        header = next(ln for ln in lines if ln.startswith("BB Table:"))
        assert self.BB_HEADER.match(header)

    def test_rows_survive_a_bare_comma_split(self, written):
        """It splits on "," with no space and trims each field, so leading
        spaces are fine but a comma inside a module name is not."""
        _, _, raw = written
        lines, _ = _split_header(raw)
        for row in _module_rows(lines):
            fields = row.split(",")
            assert len(fields) == 7, "a comma in a region name would break this"
            int(fields[0].strip())
            # basePos is 1 for version 2, and "0x" is stripped before parsing.
            int(fields[1].strip().replace("0x", ""), 16)
            assert fields[-1].strip(), "module name"

    def test_module_ids_are_in_range(self, written):
        """`if (moduleId < numModules)` -- out of range blocks are dropped
        silently, which would look like the firmware never ran."""
        _, _, raw = written
        lines, body = _split_header(raw)
        header = next(ln for ln in lines if ln.startswith("Module Table:"))
        count = int(self.MODULE_HEADER.match(header).group(2))
        for offset in range(0, len(body), 8):
            _, _, module_id = struct.unpack("<IHH", body[offset:offset + 8])
            assert module_id < count


class TestTheAddressesAreOffsetsNotAbsolutes:
    """The regression neither parser would report, and the one that matters.

    A block table holding absolute addresses is structurally perfect: both
    tools read it, add the module base, and highlight code hundreds of
    kilobytes away from what ran. Nothing about the file says it is wrong --
    only comparing against where the firmware actually executed does.
    """

    def test_each_record_lands_inside_its_module(self, written):
        _, _, raw = written
        lines, body = _split_header(raw)
        modules = []
        for line in _module_rows(lines):
            fields = line.split(", ")
            modules.append((int(fields[1], 16), int(fields[2], 16)))

        for offset in range(0, len(body), 8):
            start, size, module_id = struct.unpack("<IHH", body[offset:offset + 8])
            base, end = modules[module_id]
            assert base + start < end, (
                f"block at module offset 0x{start:x} is past the module's end; "
                f"absolute addresses have been written where offsets belong"
            )
            assert size > 0

    def test_the_blocks_are_the_ones_that_ran(self, written):
        """Reconstruct absolute addresses and check them against the snippet
        we know executed, so a plausible-but-wrong base cannot pass."""
        target, _, raw = written
        lines, body = _split_header(raw)
        modules = {}
        for line in _module_rows(lines):
            fields = line.split(", ")
            modules[int(fields[0])] = int(fields[1], 16)

        addresses = set()
        for offset in range(0, len(body), 8):
            start, _, module_id = struct.unpack("<IHH", body[offset:offset + 8])
            addresses.add(modules[module_id] + start)

        assert CODE_BASE in addresses, (
            "the snippet's own entry block is missing from the file"
        )
        assert addresses == set(target.coverage.blocks), (
            "the file does not describe the blocks the recorder holds"
        )

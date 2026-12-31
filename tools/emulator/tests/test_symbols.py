# SPDX-License-Identifier: GPL-3.0-or-later
"""Symbol tables, and the fault reports that use them.

Resolving addresses by hand with `nm`/`addr2line` was the single biggest time
sink reported by someone building firmware against this emulator, so these
cover both the lookup and the places it has to show up.
"""

from __future__ import annotations

import logging
import struct
from pathlib import Path

import pytest
from conftest import run_until_halt

from stm32emu.symbols import Symbols, _parse_text, load


class TestLookup:
    @pytest.fixture
    def table(self):
        return Symbols({0x0800_0400: "app_main", 0x0800_0500: "uart_write"})

    def test_exact_match_has_no_offset(self, table):
        assert table.format(0x0800_0400) == "app_main"

    def test_interior_address_gets_an_offset(self, table):
        assert table.format(0x0800_0512) == "uart_write+0x12"

    def test_it_picks_the_nearest_symbol_below(self, table):
        assert table.format(0x0800_04FE) == "app_main+0xfe"

    def test_thumb_bit_is_ignored(self, table):
        """Function pointers carry bit 0 set; the PC may not.

        The cost is that a byte-granular *data* offset rounds down by one --
        acceptable, since what gets looked up here is overwhelmingly code.
        """
        assert table.format(0x0800_0401) == "app_main"

    def test_addresses_below_everything_are_unknown(self, table):
        assert table.format(0x0800_0000) == ""

    def test_a_wild_address_is_not_attributed(self, table):
        """Better no name than the last symbol plus a garbage offset."""
        assert table.format(0x6845_809A) == ""

    def test_annotate_always_shows_the_address(self, table):
        assert table.annotate(0x0800_0400) == "0x08000400 (app_main)"
        assert table.annotate(0xDEAD_BEEF) == "0xdeadbeef"

    def test_an_empty_table_is_falsey(self):
        assert not Symbols()
        assert Symbols().format(0x0800_0400) == ""

    def test_an_odd_address_data_object_is_exact(self):
        table = Symbols([(0x2000_B3F6, "neighbour"), (0x2000_B3F7, "main_menu_sel")])
        assert table.resolve("main_menu_sel") == 0x2000_B3F7
        assert table.format(0x2000_B3F7) == "main_menu_sel"
        assert table.format(0x2000_B3F6) == "neighbour"

    def test_aliases_all_resolve(self):
        table = Symbols([(0x0800_0806, "Default_Handler"),
                         (0x0800_0806, "TIM2_IRQHandler")])
        assert table.resolve("TIM2_IRQHandler") == 0x0800_0806
        assert table.resolve("Default_Handler") == 0x0800_0806
        assert table.format(0x0800_0806) == "Default_Handler"


class TestListingFormats:
    def test_nm_output(self):
        entries = dict(_parse_text(
            "08000400 T app_main\n"
            "08000500 t uart_write\n"
            "20000e4c B g_state\n"
        ))
        assert entries[0x0800_0400] == "app_main"
        assert entries[0x2000_0E4C] == "g_state"

    def test_nm_clears_bit_0_of_code_only(self):
        entries = dict(_parse_text("08000401 T app_main\n2000b3f7 b main_menu_sel\n"))
        assert entries == {0x0800_0400: "app_main", 0x2000_B3F7: "main_menu_sel"}

    def test_name_equals_address(self):
        entries = dict(_parse_text("app_main = 0x08000400\ng_state: 0x20000E4C\n"))
        assert entries[0x0800_0400] == "app_main"
        assert entries[0x2000_0E4C] == "g_state"

    def test_unrecognisable_input_is_an_error(self):
        with pytest.raises(ValueError):
            _parse_text("this is not a symbol listing\n")

    def test_load_reads_a_listing_from_disk(self, tmp_path):
        path = tmp_path / "syms.txt"
        path.write_text("08000400 T app_main\n")
        table = load(path)
        assert table.format(0x0800_0400) == "app_main"
        assert "listing" in table.source


class TestElf:
    """Parsed against whatever arm-none-eabi-gcc actually emits."""

    def test_it_reads_a_real_elf(self, tmp_path):
        elf = _build_tiny_elf(tmp_path)
        if elf is None:
            pytest.skip("arm-none-eabi-gcc not available")
        table = load(elf)
        assert table, "expected symbols from a freshly built ELF"
        assert table.format(_entry_of(table, "main")).startswith("main")

    def test_a_raw_binary_is_rejected_clearly(self, tmp_path):
        path = tmp_path / "firmware.bin"
        path.write_bytes(b"\x00\x01\x02\x03" * 64)
        with pytest.raises(ValueError):
            load(path)


def _entry_of(table: Symbols, name: str) -> int:
    for addr, sym in table._by_addr.items():
        if sym == name:
            return addr
    raise AssertionError(f"{name} not found in {sorted(table._by_addr.values())[:20]}")


def _build_tiny_elf(tmp_path):
    """Compile a two-function firmware with the toolchain in compiler/bin, if there is one."""
    import subprocess
    from pathlib import Path

    gcc = Path("compiler/bin/arm-none-eabi-gcc.exe")
    if not gcc.is_file():
        gcc = Path("compiler/bin/arm-none-eabi-gcc")
    if not gcc.is_file():
        return None

    src = tmp_path / "tiny.c"
    src.write_text(
        "int g_state;\n"
        "void helper(void) { g_state++; }\n"
        "void main(void) { helper(); for(;;); }\n"
    )
    out = tmp_path / "tiny.elf"
    result = subprocess.run(
        [str(gcc), "-mcpu=cortex-m4", "-mthumb", "-nostdlib", "-nostartfiles",
         "-Ttext=0x08000000", "-o", str(out), str(src)],
        capture_output=True,
    )
    return out if result.returncode == 0 and out.is_file() else None


class TestBoardWiring:
    """`cpu.symbols` in a board file has to actually reach the emulator.

    The parser was covered from the start, but nothing exercised the path from
    the YAML key through to `emulator.symbols` -- and it was broken the whole
    time (`Config.resolve` does not exist; the method is `resolve_path`), so
    symbols never loaded from a board file or from `--symbols`. These go
    through a real config rather than a hand-built table.
    """

    def _board(self, tmp_path, symbols: str) -> Path:
        image = tmp_path / "fw.bin"
        image.write_bytes(struct.pack("<II", 0x2000_5000, 0x0800_0101) + b"\xff" * 64)
        (tmp_path / "syms.txt").write_text(
            "08000400 T app_main\n08000500 T uart_write\n", encoding="utf-8"
        )
        board = tmp_path / "board.yaml"
        board.write_text(
            "mcu: stm32f401rc\n"
            "cpu:\n"
            f"  symbols: {symbols}\n"
            "regions:\n"
            "  - name: FLASH\n"
            "    load: fw.bin\n",
            encoding="utf-8",
        )
        return Path(board)

    def _target(self, board):
        from stm32emu.config import load_config
        from stm32emu.harness import Target

        return Target(load_config(board))

    def test_a_path_relative_to_the_board_is_loaded(self, tmp_path):
        target = self._target(self._board(tmp_path, "syms.txt"))
        assert target.emulator.symbols.format(0x0800_0400) == "app_main"
        target.finish()

    def test_an_absolute_path_is_loaded(self, tmp_path):
        board = self._board(tmp_path, str(tmp_path / "syms.txt").replace("\\", "/"))
        target = self._target(board)
        assert target.emulator.symbols.format(0x0800_0400) == "app_main"
        target.finish()

    def test_the_emulator_uses_them_in_reports(self, tmp_path):
        target = self._target(self._board(tmp_path, "syms.txt"))
        assert target.emulator.where(0x0800_0502) == "0x08000502 (uart_write+0x2)"
        target.finish()

    def test_a_missing_file_warns_and_carries_on(self, tmp_path, caplog):
        board = self._board(tmp_path, "no-such-file.elf")
        with caplog.at_level(logging.WARNING):
            target = self._target(board)
        assert "not found" in caplog.text
        assert not target.emulator.symbols, "degrades to no symbols, not a crash"
        target.finish()

    def test_no_symbols_configured_is_silent(self, make_target, caplog):
        with caplog.at_level(logging.WARNING):
            target = make_target(source="b .")
        assert "symbols" not in caplog.text
        assert not target.emulator.symbols


class TestFaultReporting:
    """A bad function pointer should name its call site, not just where it
    landed. Reconstructing that by hand is what this replaces."""

    BAD = 0x6845_809A          # inside MMIO space: mapped, not executable

    @pytest.fixture
    def crashed(self, make_target, caplog):
        target = make_target(
            mcu="stm32f401rc",
            source=f"""
                movs r0, #1
                ldr  r3, ={hex(self.BAD)}
                blx  r3
                b .
            """,
        )
        target.emulator.symbols = Symbols({0x0800_0400: "app_main"})
        target.emulator.options.trap_bad_dispatch = True
        with caplog.at_level(logging.ERROR):
            run_until_halt(target)
        return caplog.text

    def test_it_names_the_bad_target(self, crashed):
        assert "0x6845809a" in crashed

    def test_it_names_the_call_site_with_a_symbol(self, crashed):
        assert "app_main+0x4" in crashed, crashed

    def test_it_shows_the_branch_instruction_and_its_register(self, crashed):
        assert "blx r3" in crashed
        assert "r3=0x6845809a" in crashed

    def test_it_dumps_registers(self, crashed):
        assert "r3=0x6845809a" in crashed
        assert "xpsr=" in crashed

# SPDX-License-Identifier: GPL-3.0-or-later
"""Snapshots, coverage, semihosting, watchpoints and the MMIO profiler."""

from __future__ import annotations

import pickle
import struct
from enum import Enum

import pytest
from conftest import CODE_BASE, run_until_halt

from stm32emu.harness import Target

COUNTER = 0x2000_0100

#: A board declaring one of every external device, so snapshot completeness is
#: checked against all of them rather than against whatever a real board
#: happens to have. Nothing here needs a firmware image or a flash file, which
#: is what keeps it cheap enough to build several times.
EVERY_DEVICE = {
    "usart_probe": [{"peripheral": "USART1"}],
    "i2c_eeprom": [{"peripheral": "I2C1", "size": 256}],
    "display": [{"peripheral": "SPI1", "framebuffer": "LCD", "dc_pin": "PB0"}],
    "touchscreen": [{"peripheral": "SPI2", "framebuffer": "LCD"}],
    "lcd": [{"peripheral": "SW_SPI_LCD", "framebuffer": "LCD"}],
    "keypad": [{"lines": ["PC13", "PC14"], "keys": [{"key": 1, "ground": "PC13"}]}],
    "mfrc522": [{"peripheral": "SPI3", "name": "PCD", "uid": "04a1b2c3"}],
    "buzzer": [{"pin": "PC0", "sound": False}],
}

FRAMEBUFFERS = [{"name": "LCD", "width": 64, "height": 64, "mode": "rgb565"}]


#: The LCD hangs off a bit-banged bus, so the board has to declare one.
SOFTWARE_SPI = {
    "software_spi": [
        {"name": "SW_SPI_LCD", "cs": "PA15", "clk": "PC7", "mosi": "PG3"}
    ]
}


def build_every_device_target() -> Target:
    return Target.from_mcu(
        "stm32f407vg",
        devices=EVERY_DEVICE,
        framebuffers=FRAMEBUFFERS,
        peripherals=SOFTWARE_SPI,
    )


@pytest.fixture
def every_device_target():
    target = build_every_device_target()
    target.reset()
    yield target
    target.finish()


class TestSnapshot:
    #: Increments a RAM word forever, so a snapshot has state worth carrying.
    SNIPPET = """
            ldr  r2, =0x20000100
            movs r0, #0
        loop:
            adds r0, r0, #1
            str  r0, [r2]
            b    loop
    """

    def test_round_trip_restores_registers_and_memory(self, make_target, tmp_path):
        source = make_target(source=self.SNIPPET)
        source.run(max_instructions=20_000, interrupt_period=64)
        saved_r0 = source.reg("r0")
        saved_pc = source.reg("pc")
        saved_mem = source.read_u32(COUNTER)
        path = source.snapshot(tmp_path / "s.snap")
        assert saved_r0 > 0

        target = make_target(source=self.SNIPPET)
        target.reset()
        target.restore(path)
        assert target.reg("r0") == saved_r0
        assert target.reg("pc") == saved_pc
        assert target.read_u32(COUNTER) == saved_mem

    def test_execution_continues_from_the_snapshot(self, make_target, tmp_path):
        source = make_target(source=self.SNIPPET)
        source.run(max_instructions=20_000, interrupt_period=64)
        path = source.snapshot(tmp_path / "s.snap")
        was = source.reg("r0")

        target = make_target(source=self.SNIPPET)
        target.reset()
        target.restore(path)
        target.run(max_instructions=target.stats.instructions + 5_000,
                   interrupt_period=64)
        assert target.reg("r0") > was

    def test_the_instruction_counter_carries_over(self, make_target, tmp_path):
        """Otherwise a restored run reports a boot it never performed."""
        source = make_target(source=self.SNIPPET)
        source.run(max_instructions=20_000, interrupt_period=64)
        instructions = source.stats.instructions
        path = source.snapshot(tmp_path / "s.snap")

        target = make_target(source=self.SNIPPET)
        target.reset()
        target.restore(path)
        assert target.stats.instructions == instructions

    def test_peripheral_state_survives(self, make_target, tmp_path):
        source = make_target(source="b .")
        rcc = source.peripheral("RCC")
        rcc.write(source.system, 0x18, 0x0000_4004)
        path = source.snapshot(tmp_path / "s.snap")

        target = make_target(source="b .")
        target.reset()
        target.restore(path)
        assert target.peripheral("RCC").read(target.system, 0x18) == 0x0000_4004

    def test_gpio_pin_state_survives(self, make_target, tmp_path):
        """Pin levels are keyed by (port, pin), so tuple keys must round-trip."""
        source = make_target(source="b .")
        source.set_pin("PB5", True)
        path = source.snapshot(tmp_path / "s.snap")

        target = make_target(source="b .")
        target.reset()
        target.restore(path)
        assert target.machine.gpio.input_state[1] & (1 << 5)

    def test_restoring_onto_a_different_board_is_refused(self, make_target, tmp_path):
        """A half-and-half machine is worse than a clear error."""
        source = make_target(mcu="stm32f103c8", source="b .")
        path = source.snapshot(tmp_path / "s.snap")

        other = make_target(mcu="stm32f407vg", source="b .")
        other.reset()
        with pytest.raises(ValueError, match="does not match this board"):
            other.restore(path)

    def test_a_snapshot_cannot_carry_code(self, tmp_path):
        """The unpickler refuses every class, so a hostile file cannot run.

        Snapshots are pickles, which would normally mean "never open one you
        did not write". Refusing find_class outright removes that footgun,
        and costs nothing because snapshots only hold plain data anyway.
        """
        import zlib

        from stm32emu.snapshot import MAGIC, load_snapshot

        evil = pickle.dumps({"version": 1, "x": __import__("os").system})
        (tmp_path / "evil.snap").write_bytes(MAGIC + zlib.compress(evil))
        with pytest.raises(pickle.UnpicklingError, match="refusing to load"):
            load_snapshot(tmp_path / "evil.snap")

    def test_a_foreign_file_is_rejected(self, tmp_path):
        (tmp_path / "nope.snap").write_bytes(b"not a snapshot")
        from stm32emu.snapshot import load_snapshot

        with pytest.raises(ValueError, match="not a stm32emu snapshot"):
            load_snapshot(tmp_path / "nope.snap")


class TestSnapshotCompleteness:
    """Nothing may silently drop state.

    The generic capture keeps plain data and skips everything else, which is
    what makes it work without every peripheral implementing serialisation --
    and also what makes it quietly lose state held inside a helper object. A
    `Picc` behind an `Mfrc522`, a `State` enum in the I2C bus and a deque of
    received bytes were all being dropped before this test existed; each
    presented as "the restore mostly worked", which is the hardest kind of
    bug to notice.

    So: every peripheral and device must be fully capturable, declare its
    helpers in `SNAPSHOT_CHILDREN`, or implement `snapshot_state`. Anything
    else fails here rather than in someone's debugging session.
    """

    #: Attribute names that are shared structure, not state. Each is captured
    #: in its own right elsewhere in the snapshot, so a reference to it needs
    #: no capturing -- restore pours into the live board, where the reference
    #: is already correct.
    SHARED = {
        "svd", "config", "nvic", "gpio", "gpio_bus", "machine", "devices",
        "system", "uc", "paths", "framebuffer", "fb", "bus", "clock", "device",
        "selectable", "cr", "systick", "scb", "exti", "framebuffers",
        "replies", "target", "listeners", "read_callbacks", "write_callbacks",
        "irq_names",
    }

    def _offenders(self, obj) -> list[str]:
        from stm32emu.snapshot import _plain

        if callable(getattr(obj, "snapshot_state", None)):
            return []
        children = getattr(obj, "SNAPSHOT_CHILDREN", ())
        bad = []
        for attr, value in vars(obj).items():
            # Private attributes too: capture_object takes them, so one it
            # cannot take is state silently lost like any other (RNG's
            # `_random` was, and this skipped it). Only dunders are exempt.
            if attr.startswith("__") or attr in self.SHARED or attr in children:
                continue
            if isinstance(value, Enum):
                continue                      # captured by value
            ok, _ = _plain(value)
            if not ok:
                bad.append(f"{attr}: {type(value).__name__}")
        return bad

    def _check(self, target) -> None:
        problems = []
        for obj in list(target.machine.bus) + list(target.machine.devices):
            bad = self._offenders(obj)
            if bad:
                name = getattr(obj, "name", type(obj).__name__)
                problems.append(f"{name} ({type(obj).__name__}): {', '.join(bad)}")
        assert not problems, (
            "these hold state a snapshot would silently drop; add the "
            "attribute to SNAPSHOT_CHILDREN, implement snapshot_state, or add "
            "it to SHARED if it is a reference rather than state:\n  "
            + "\n  ".join(problems)
        )

    def test_every_device_type(self, every_device_target):
        """One board declaring one of everything.

        Broader than any real board -- no single device here has an EEPROM
        *and* a keypad *and* a buzzer -- and it costs nothing, since none of
        these devices needs a firmware image behind it.
        """
        self._check(every_device_target)

class TestSnapshotHelperState:
    """The specific losses the audit turned up."""

    def test_a_card_presented_at_runtime_survives(self, every_device_target, tmp_path):
        """The one that matters most: these boards are RFID tools, and a card
        put in the field by a script used to vanish on restore."""
        every_device_target.pcd("PCD").present_card(bytes.fromhex("deadbeef"))
        every_device_target.snapshot(tmp_path / "card.snap")

        target = build_every_device_target()
        try:
            target.reset()
            target.restore(tmp_path / "card.snap")
            card = target.pcd("PCD").card
            assert card is not None and card.present
            assert card.uid == bytes.fromhex("deadbeef")
        finally:
            target.finish()

    def test_a_card_presented_where_none_was_declared_survives(self, tmp_path):
        """A board with no `uid:` starts with card = None, so restoring has to
        *construct* one rather than refill it. That is why Mfrc522 needs the
        full hatch instead of SNAPSHOT_CHILDREN."""
        devices = {"mfrc522": [{"peripheral": "SPI3", "name": "PCD"}]}
        source = Target.from_mcu("stm32f407vg", devices=devices)
        try:
            source.reset()
            assert source.pcd("PCD").card is None
            source.pcd("PCD").present_card(bytes.fromhex("11223344"))
            source.snapshot(tmp_path / "new-card.snap")
        finally:
            source.finish()

        target = Target.from_mcu("stm32f407vg", devices=devices)
        try:
            target.reset()
            target.restore(tmp_path / "new-card.snap")
            assert target.pcd("PCD").card.uid == bytes.fromhex("11223344")
        finally:
            target.finish()

    def test_an_i2c_state_machine_survives(self, make_target, tmp_path):
        from stm32emu.peripherals.i2c import State

        source = make_target(source="b .")
        i2c = source.peripheral("I2C1")
        i2c.state = State.TRANSFER
        i2c.rx.extend([0xAA, 0xBB])
        source.snapshot(tmp_path / "i2c.snap")

        target = make_target(source="b .")
        target.reset()
        target.restore(tmp_path / "i2c.snap")
        restored = target.peripheral("I2C1")
        assert restored.state is State.TRANSFER
        assert list(restored.rx) == [0xAA, 0xBB]

    def test_a_usart_receive_queue_survives(self, make_target, tmp_path):
        source = make_target(source="b .")
        source.peripheral("USART1").rx.extend(b"queued")
        source.snapshot(tmp_path / "u.snap")

        target = make_target(source="b .")
        target.reset()
        target.restore(tmp_path / "u.snap")
        assert bytes(target.peripheral("USART1").rx) == b"queued"

    def test_a_display_command_state_survives(self, every_device_target, tmp_path):
        display = next(
            d for d in every_device_target.machine.devices if hasattr(d, "core")
        )
        display.core.cursor_x = 37
        display.core.madctl = 0x60
        display.core.writing_pixels = True
        every_device_target.snapshot(tmp_path / "d.snap")

        target = build_every_device_target()
        try:
            target.reset()
            target.restore(tmp_path / "d.snap")
            restored = next(d for d in target.machine.devices if hasattr(d, "core"))
            assert restored.core.cursor_x == 37
            assert restored.core.madctl == 0x60
            assert restored.core.writing_pixels is True
        finally:
            target.finish()


class TestCoverage:
    SNIPPET = """
            movs r0, #3
        outer:
            subs r0, r0, #1
            bne  outer
            movs r1, #1
            b .
    """

    def test_blocks_are_recorded(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.record_coverage()
        run_until_halt(target, max_instructions=10_000)
        assert target.coverage.blocks
        assert target.coverage.entries >= len(target.coverage.blocks)

    def test_reset_clears_only_what_ran_before(self, make_target):
        """The differential workflow: what did *this* do?"""
        target = make_target(source=self.SNIPPET)
        target.record_coverage()
        run_until_halt(target, max_instructions=10_000)
        target.coverage.reset()
        assert target.coverage.blocks == {}
        assert target.coverage.entries == 0

    def test_drcov_output_parses(self, make_target, tmp_path):
        target = make_target(source=self.SNIPPET)
        target.record_coverage()
        run_until_halt(target, max_instructions=10_000)
        path = target.coverage.save(tmp_path / "c.drcov")

        raw = path.read_bytes()
        header, _, body = raw.partition(b"BB Table: ")
        assert raw.startswith(b"DRCOV VERSION: 2")
        count = int(body.split(b" bbs\n")[0])
        records = body.split(b" bbs\n", 1)[1]
        assert len(records) == count * 8
        offset, size, module = struct.unpack("<IHH", records[:8])
        assert size > 0
        assert module < header.count(b"\n")

    def test_text_output_lists_addresses(self, make_target, tmp_path):
        target = make_target(source=self.SNIPPET)
        target.record_coverage()
        run_until_halt(target, max_instructions=10_000)
        path = target.coverage.save(tmp_path / "c.txt")
        lines = path.read_text().split()
        assert all(line.startswith("0x") for line in lines)
        assert int(lines[0], 16) >= CODE_BASE

    def test_report_groups_by_region(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.record_coverage()
        run_until_halt(target, max_instructions=10_000)
        assert any("FLASH" in line for line in target.coverage.report())


class TestSemihosting:
    def test_write0_is_captured(self, make_target):
        target = make_target(source="""
                movs r0, #4
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
        """)
        target.load(b"hello\n\x00", 0x0800_0600)
        run_until_halt(target, max_instructions=10_000)
        assert target.semihosting.output == b"hello\n"

    def test_a_call_interrupted_on_the_same_pump_runs_once(self, make_target):
        """An interrupt delivered in the same pump as a semihosting call.

        Two out-of-band PC changes want the same register at the same moment:
        the call's resume address and the exception's vector. If the frame
        stacked the `bkpt`'s own address the handler would return to it and
        the call would run twice -- a duplicated line of output in the mild
        case, a duplicated SYS_EXIT in the bad one. It does not, because the
        register already holds the halfword after the `bkpt`; this pins that
        down, since nothing else covers the combination.
        """
        target = make_target(
            source="""
                movs r0, #4
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
            """,
            handlers={15: "bx lr"},
        )
        target.load(b"hello\n\x00", 0x0800_0600)
        target.reset()
        target.machine.nvic.pend(15)
        run_until_halt(target, max_instructions=10_000)
        assert target.semihosting.output == b"hello\n", (
            "the semihosting call was replayed after the exception returned"
        )

    def test_writec_appends_one_character(self, make_target):
        target = make_target(source="""
                movs r0, #3
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
        """)
        target.load(b"X", 0x0800_0600)
        run_until_halt(target, max_instructions=10_000)
        assert target.semihosting.output == b"X"

    def test_exit_stops_the_run_with_a_status(self, make_target):
        from stm32emu.emulator import StopReason

        target = make_target(source="""
                movs r0, #0x18
                ldr  r1, =0x20026
                bkpt 0xab
                b .
        """)
        stats = target.run(max_instructions=10_000, interrupt_period=64)
        assert stats.stop_reason == StopReason.SEMIHOSTING_EXIT
        assert target.semihosting.exit_code == 0

    def test_extended_exit_carries_a_status(self, make_target):
        """Plain SYS_EXIT has nowhere to put a code on a 32-bit target, so a
        non-zero status needs SYS_EXIT_EXTENDED. Modern newlib uses it."""
        target = make_target(source="""
                movs r0, #0x20
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
        """)
        target.write(0x0800_0600, struct.pack("<II", 0x20026, 3))
        target.run(max_instructions=10_000, interrupt_period=64)
        assert target.semihosting.exit_code == 3

    def test_the_features_probe_serves_the_magic(self, make_target):
        """`:semihosting-features` is a file, not a stream.

        Unit-level cover for the bug a real newlib found: the probe has to
        open, report a length, and read back the SHFB magic with the extended
        -exit bit set, or firmware concludes the host has no extensions and
        every exit status collapses to 0.
        """
        from stm32emu.semihosting import (
            FEATURES_DATA,
            FEATURES_HANDLE,
            SH_EXT_EXIT_EXTENDED,
            SYS_FLEN,
            SYS_ISTTY,
            SYS_OPEN,
            SYS_READ,
        )

        target = make_target(source="b .")
        semi = target.semihosting
        target.load(b":semihosting-features\x00", 0x0800_0700)
        target.write(0x0800_0600, struct.pack("<III", 0x0800_0700, 0, 21))

        assert semi._dispatch(SYS_OPEN, 0x0800_0600) == FEATURES_HANDLE
        target.write(0x0800_0600, struct.pack("<I", FEATURES_HANDLE))
        assert semi._dispatch(SYS_FLEN, 0x0800_0600) == len(FEATURES_DATA)
        assert semi._dispatch(SYS_ISTTY, 0x0800_0600) == 0, "a file, not a tty"

        target.write(0x0800_0600, struct.pack("<III", FEATURES_HANDLE, 0x2000_0300, 5))
        assert semi._dispatch(SYS_READ, 0x0800_0600) == 0, "all bytes delivered"
        data = target.read(0x2000_0300, 5)
        assert data[:4] == b"SHFB"
        assert data[4] & SH_EXT_EXIT_EXTENDED, "extended exit must be advertised"

    def test_readc_returns_fed_input(self, make_target):
        target = make_target(source="""
                movs r0, #7
                movs r1, #0
                bkpt 0xab
                b .
        """)
        target.semihosting.feed("Z")
        run_until_halt(target, max_instructions=10_000)
        assert target.reg("r0") == ord("Z")

    def test_execution_resumes_in_thumb_after_a_call(self, make_target):
        """The bug this guards: writing PC inside the hook drops the Thumb
        bit, and the next instruction decodes as garbage."""
        target = make_target(source="""
                movs r0, #3
                ldr  r1, =0x08000600
                bkpt 0xab
                movs r5, #0x5A
                b .
        """)
        target.load(b"y", 0x0800_0600)
        run_until_halt(target, max_instructions=10_000)
        assert target.reg("r5") == 0x5A

    def test_opening_a_host_file_is_refused(self, make_target):
        target = make_target(source="""
                movs r0, #1
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
        """)
        # An argument block of (name pointer, mode, name length).
        target.write(0x0800_0600, struct.pack("<III", 0x0800_0620, 4, 8))
        target.load(b"/etc/pwd\x00", 0x0800_0620)
        run_until_halt(target, max_instructions=10_000)
        assert target.reg("r0") == 0xFFFF_FFFF        # -1

    def test_the_console_opens(self, make_target):
        target = make_target(source="""
                movs r0, #1
                ldr  r1, =0x08000600
                bkpt 0xab
                b .
        """)
        target.write(0x0800_0600, struct.pack("<III", 0x0800_0620, 4, 3))
        target.load(b":tt\x00", 0x0800_0620)
        run_until_halt(target, max_instructions=10_000)
        assert target.reg("r0") > 0

    def test_a_plain_bkpt_still_halts(self, make_target):
        """Only BKPT 0xAB is ours; anything else is a debugger trap."""
        from stm32emu.emulator import StopReason

        target = make_target(source="""
                movs r0, #1
                bkpt 0x00
                b .
        """)
        stats = target.run(max_instructions=10_000, interrupt_period=64)
        assert stats.stop_reason == StopReason.GDB
        assert target.semihosting.calls == 0


class TestWatchpoints:
    SNIPPET = """
            ldr  r2, =0x20000100
            movs r0, #0x11
            str  r0, [r2]
            movs r0, #0x22
            str  r0, [r2]
            b .
    """

    def test_a_write_watchpoint_halts_the_run(self, make_target):
        from stm32emu.emulator import StopReason

        target = make_target(source=self.SNIPPET)
        target.reset()
        target.watch_at(COUNTER)
        stats = target.run(max_instructions=5_000, interrupt_period=64)
        assert stats.stop_reason == StopReason.WATCHPOINT
        assert target.read_u32(COUNTER) == 0x11

    def test_resuming_makes_progress(self, make_target):
        """The instruction that tripped the watchpoint must retire.

        Unicorn stops with PC still on the store, so a naive resume replays it
        and trips again -- `continue` would hang on one line forever.
        """
        target = make_target(source=self.SNIPPET)
        target.reset()
        target.watch_at(COUNTER)
        target.run(max_instructions=5_000, interrupt_period=64)
        target.run(max_instructions=10_000, interrupt_period=64)
        assert target.read_u32(COUNTER) == 0x22

    def test_clearing_lets_the_run_finish(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.reset()
        target.watch_at(COUNTER)
        assert target.clear_watch(COUNTER)
        run_until_halt(target, max_instructions=10_000)
        assert target.read_u32(COUNTER) == 0x22
        assert target.watchpoints == []

    def test_a_read_watchpoint_fires_on_a_read(self, make_target):
        from stm32emu.emulator import StopReason

        target = make_target(source="""
                ldr  r2, =0x20000100
                ldr  r0, [r2]
                b .
        """)
        target.reset()
        target.watch_at(COUNTER, 4, "read")
        stats = target.run(max_instructions=5_000, interrupt_period=64)
        assert stats.stop_reason == StopReason.WATCHPOINT
        assert target.stopped_at_watchpoint[1] == "rwatch"

    def test_the_reported_tag_names_the_registered_kind(self, make_target):
        """GDB matches the stop reply against what it asked for."""
        target = make_target(source=self.SNIPPET)
        target.reset()
        target.watch_at(COUNTER, 4, "access")
        target.run(max_instructions=5_000, interrupt_period=64)
        assert target.stopped_at_watchpoint[1] == "awatch"


class TestMmioProfile:
    def test_accesses_are_counted_per_address(self, make_target):
        target = make_target(source="""
                ldr  r2, =0x40021018
            loop:
                ldr  r0, [r2]
                b    loop
        """)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)
        top = target.mmio_profile(5)
        assert top
        addr, reads, writes, description = top[0]
        assert addr == 0x4002_1018
        assert reads > 10 and writes == 0
        assert "RCC" in description and "APB2ENR" in description

    def test_profiling_is_off_by_default(self, make_target):
        target = make_target(source="b .")
        assert target.profiling is False
        run_until_halt(target, max_instructions=5_000)
        assert target.mmio_profile() == []

    def test_enabling_invalidates_the_fast_path(self, make_target):
        """A cached address returns before any counting happens, so turning
        profiling on has to clear the cache or the counts silently undercount.
        """
        target = make_target(source="""
                ldr  r2, =0x40021018
            loop:
                ldr  r0, [r2]
                b    loop
        """)
        run_until_halt(target, max_instructions=10_000)     # warms _fast
        assert target.machine.bus._fast
        target.profiling = True
        assert target.machine.bus._fast == {}
        run_until_halt(target, max_instructions=20_000)
        assert target.mmio_profile()[0][1] > 10

    def test_report_names_the_busiest_peripheral(self, make_target):
        target = make_target(source="""
                ldr  r2, =0x40021018
            loop:
                ldr  r0, [r2]
                b    loop
        """)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)
        assert any("RCC" in line for line in target.mmio_profile_report())


class TestTimerCompare:
    def test_a_compare_flag_is_raised(self, make_target):
        """Firmware waiting on CC1IF spun forever before this."""
        target = make_target(source="""
                ldr  r2, =0x40000000     // TIM2
                movs r1, #0
                str  r1, [r2, #0x28]     // PSC = 0
                movs r1, #200
                str  r1, [r2, #0x2C]     // ARR
                movs r1, #100
                str  r1, [r2, #0x34]     // CCR1
                movs r1, #1
                str  r1, [r2]            // CR1.CEN
            wait:
                ldr  r1, [r2, #0x10]     // while (!(SR & CC1IF))
                tst  r1, #2
                beq  wait
                movs r0, #0xCC
                b .
        """)
        run_until_halt(target, max_instructions=200_000)
        assert target.reg("r0") == 0xCC

    def test_a_compare_past_arr_never_matches(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        sys = target.system
        timer.write(sys, timer.OFF_ARR, 100)
        timer.write(sys, timer.OFF_CCR1, 500)      # unreachable
        timer.write(sys, timer.OFF_CR1, timer.CR1_CEN)
        run_until_halt(target, max_instructions=50_000)
        assert not timer.sr & timer._cc_bit(1)
        assert timer.sr & timer.SR_UIF               # but it still wrapped

    def test_pwm_frequency_and_duty(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        sys = target.system
        timer.hclk = 72_000_000
        timer.write(sys, timer.OFF_PSC, 71)          # 1 MHz counter
        timer.write(sys, timer.OFF_ARR, 999)         # 1 kHz
        timer.write(sys, timer.OFF_CCR1, 250)        # 25% duty
        timer.write(sys, timer.OFF_CCMR1, timer.OCM_PWM1 << 4)
        timer.write(sys, timer.OFF_CCER, 1)
        timer.write(sys, timer.OFF_CR1, timer.CR1_CEN)

        frequency, duty = timer.channel_pwm(1)
        assert frequency == pytest.approx(1000.0)
        assert duty == pytest.approx(0.25)

    def test_the_second_channel_of_a_ccmr_is_eight_bits_up(self, make_target):
        """CCMR1 holds two channels of eight bits each, not two of four."""
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        sys = target.system
        timer.write(sys, timer.OFF_CCMR1, timer.OCM_PWM1 << 12)   # OC2M
        assert timer.channel_mode(2) == timer.OCM_PWM1
        assert timer.channel_mode(1) == 0

    def test_channel_flags_are_one_bit_per_channel(self, make_target):
        """CC1IF is SR bit 1, CC4IF is bit 4."""
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        assert [timer._cc_bit(n) for n in (1, 2, 3, 4)] == [2, 4, 8, 16]

    def test_pwm_is_none_when_the_output_is_disabled(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        sys = target.system
        timer.write(sys, timer.OFF_CCMR1, timer.OCM_PWM1 << 4)
        timer.write(sys, timer.OFF_CR1, timer.CR1_CEN)
        assert timer.channel_pwm(1) is None          # CCER CC1E is clear

    def test_a_pwm_buzzer_beeps(self, make_target):
        """The other way a piezo gets driven: firmware programs PWM and the
        hardware makes the square wave, so there are no pin edges to measure.
        """
        target = make_target(
            source="b .",
            devices={"buzzer": [
                {"timer": "TIM2", "channel": 1, "sound": False, "name": "beeper"}
            ]},
        )
        timer = target.peripheral("TIM2")
        sys = target.system
        timer.hclk = 72_000_000
        timer.write(sys, timer.OFF_PSC, 71)          # 1 MHz
        timer.write(sys, timer.OFF_ARR, 399)         # 2.5 kHz
        timer.write(sys, timer.OFF_CCR1, 200)
        timer.write(sys, timer.OFF_CCMR1, timer.OCM_PWM1 << 4)
        timer.write(sys, timer.OFF_CCER, 1)
        timer.write(sys, timer.OFF_CR1, timer.CR1_CEN)

        # Long enough to be a tone rather than a click: the buzzer discards
        # anything under a millisecond, and a millisecond of virtual time is
        # 72,000 cycles at this clock. Busy-loop detection would cut the run
        # short of that, so this one runs to its instruction budget.
        target.run(max_instructions=300_000, interrupt_period=64)
        timer.write(sys, timer.OFF_CR1, 0)           # stop: ends the tone

        buzzer = next(d for d in target.machine.devices if d.name == "beeper")
        assert buzzer.beeps, "PWM produced no tone"
        frequency, seconds = buzzer.beeps[0]
        assert frequency == pytest.approx(2500.0)
        assert seconds > 0

    def test_a_buzzer_needs_exactly_one_drive_source(self):
        from stm32emu.config import BuzzerConfig

        with pytest.raises(ValueError, match="either a pin"):
            BuzzerConfig.model_validate({"sound": False})
        with pytest.raises(ValueError, match="one way or the other"):
            BuzzerConfig.model_validate({"pin": "PC0", "timer": "TIM2"})

    def test_listeners_hear_only_changes(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM2")
        sys = target.system
        seen = []
        timer.add_channel_listener(1, lambda s, ch, state: seen.append(state))

        timer.write(sys, timer.OFF_ARR, 999)
        timer.write(sys, timer.OFF_CCR1, 500)
        timer.write(sys, timer.OFF_CCMR1, timer.OCM_PWM1 << 4)
        timer.write(sys, timer.OFF_CCER, 1)
        timer.write(sys, timer.OFF_CR1, timer.CR1_CEN)
        started = len(seen)
        assert seen[-1] is not None

        timer.write(sys, timer.OFF_CR1, 0)           # stop
        assert seen[-1] is None
        timer.write(sys, timer.OFF_CR1, 0)           # no change, no callback
        assert len(seen) == started + 1


class TestFramebuffersSurviveASnapshot:
    """Pixels are host-side state that nothing in emulated memory holds.

    They are neither a peripheral nor a device -- a display device pokes them
    as SPI or FSMC traffic arrives -- so the generic walk never saw them and a
    restored board came back with a blank screen. That is not a cosmetic
    detail: `PLAYBOOKS.md` recommends snapshotting a booted UI precisely so
    experiments can start from it, and a UI sitting on a menu has no reason to
    repaint, so the screen stayed blank indefinitely.

    Found by checking the claim end to end on a real board rather than by
    checking that the capture covered everything it knew about -- it did, and
    was still wrong.
    """

    FRAMEBUFFERS = [{"name": "LCD", "width": 16, "height": 8, "mode": "rgb565"}]

    def _target(self, make_target):
        return make_target(source="b .", framebuffers=self.FRAMEBUFFERS)

    def test_pixels_come_back(self, make_target, tmp_path):
        target = self._target(make_target)
        fb = target.framebuffer("LCD")
        for x in range(16):
            fb.set_pixel(x, x % 8, x * 16, 255 - x * 16, 0x40)
        before, written = bytes(fb.data), fb.pixels_written
        target.snapshot(tmp_path / "fb.snap")

        restored = self._target(make_target)
        assert not restored.framebuffer("LCD").pixels_written, "starts blank"
        restored.restore(tmp_path / "fb.snap")

        assert bytes(restored.framebuffer("LCD").data) == before
        assert restored.framebuffer("LCD").pixels_written == written

    def test_an_untouched_framebuffer_is_not_carried(self, make_target, tmp_path):
        """Same rule as `SpiFlash`: a blank one restores to the blank it would
        have been. A masking LCD can be 3840x2400, so this is the
        difference between a snapshot you can take often and one you cannot."""
        from stm32emu.snapshot import capture_framebuffers

        target = self._target(make_target)
        assert capture_framebuffers(target.machine) == {}

        target.framebuffer("LCD").set_pixel(0, 0, 1, 2, 3)
        assert "LCD" in capture_framebuffers(target.machine)

    def test_a_resized_framebuffer_is_refused_not_corrupted(self, make_target,
                                                            tmp_path, caplog):
        """Restoring into a board whose panel is a different size must leave
        it blank and say so, rather than write half a picture."""
        import logging

        target = self._target(make_target)
        target.framebuffer("LCD").set_pixel(0, 0, 255, 255, 255)
        target.snapshot(tmp_path / "fb.snap")

        other = make_target(
            source="b .",
            framebuffers=[{"name": "LCD", "width": 8, "height": 8, "mode": "rgb565"}],
        )
        with caplog.at_level(logging.WARNING):
            other.restore(tmp_path / "fb.snap", strict=False)
        assert not other.framebuffer("LCD").pixels_written
        assert any("framebuffer" in r.getMessage() for r in caplog.records)


class TestProfilingBitBandAliases:
    """A bit-band alias must be attributed to the register it acts on.

    Firmware that sets one GPIO pin at a time goes through the alias window,
    so this is not an exotic case. Unattributed, such accesses show as `????`
    and split a port's traffic in half -- in a report whose entire job is saying which
    peripheral a stuck board is hammering.

    The arithmetic is the same one the read/write path uses: an alias word
    addresses one bit of a *byte*, so the bit's position in the containing
    32-bit register is `(byte_addr & 3) * 8 + bit`. Getting that wrong reports
    a plausible register and the wrong bit, which is worse than `????`.
    """

    #: GPIOB ODR on an F4 is 0x40020414. Bit 8 of the register is bit 0 of the
    #: byte at 0x40020415, whose alias is 0x42000000 + 0x20415 * 32.
    ODR = 0x4002_0414
    ALIAS_BIT8 = 0x4200_0000 + (0x2_0415 * 32) + (0 * 4)
    ALIAS_BIT0 = 0x4200_0000 + (0x2_0414 * 32) + (0 * 4)

    @pytest.fixture
    def bus(self, make_target):
        target = make_target(mcu="stm32f407vg", source="b .")
        return target.machine.bus

    def test_the_alias_names_the_register_and_the_bit(self, bus):
        text = bus.describe(self.ALIAS_BIT8)
        assert "GPIOB" in text and "ODR" in text, text
        assert "bit=8" in text, text
        assert f"0x{self.ALIAS_BIT8:08x}" in text, "the alias itself is still shown"

    def test_bit_zero_of_the_register(self, bus):
        text = bus.describe(self.ALIAS_BIT0)
        assert "GPIOB" in text and "bit=0" in text, text

    def test_a_direct_access_is_unchanged(self, bus):
        text = bus.describe(self.ODR)
        assert "GPIOB" in text and "ODR" in text
        assert "bit-band" not in text

    def test_aliases_count_towards_their_peripheral(self, make_target):
        """The per-peripheral tally is what the report leads with, so an
        alias landing in `????` is the version of this that misleads most."""
        target = make_target(mcu="stm32f407vg", source="b .")
        bus = target.machine.bus
        bus.profiling = True
        target.write_u32(self.ALIAS_BIT8, 1)
        target.write_u32(self.ALIAS_BIT8, 0)
        target.read(self.ODR, 4)

        totals = dict(bus.profile_by_peripheral())
        assert totals.get("GPIOB", 0) >= 3, totals
        assert "????" not in totals, totals

    def test_an_alias_of_nothing_still_says_so(self, bus):
        """An alias of an address with no peripheral behind it must not claim
        a name -- it should say what it is an alias *of*, which is the clue."""
        orphan = 0x4200_0000 + (0x3_0000 * 32)
        text = bus.describe(orphan)
        assert "????" in text
        assert "bit-band of 0x40030000" in text, text


class TestProfileNamesTheCode:
    """The profile says *what* is hammered; this says *who* is hammering it.

    Without it you learn a board is spinning on SysTick's VAL and then have to
    bisect with breakpoints to find the loop.  When a SysTick handler runs very
    often the PC at any stop is almost always the handler, so that misleads.
    """

    SNIPPET = """
            ldr  r2, =0x40021018
        loop:
            ldr  r0, [r2]
            ldr  r0, [r2]
            b    loop
    """

    def test_the_polling_instruction_is_named(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)

        bus = target.machine.bus
        sites = bus.profile_sites(0x4002_1018)
        assert sites, "no call sites recorded"
        addresses = {pc for pc, _ in sites}
        # Both loads are in the snippet at CODE_BASE+2 and +4.
        assert addresses <= {CODE_BASE + 2, CODE_BASE + 4}, (
            f"unexpected call sites: {[hex(a) for a in addresses]}"
        )
        assert sum(count for _, count in sites) > 10

    def test_sites_are_ordered_by_frequency(self, make_target):
        target = make_target(source="""
                ldr  r2, =0x40021018
            loop:
                ldr  r0, [r2]
                ldr  r0, [r2]
                ldr  r0, [r2]
                b    loop
        """)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)
        counts = [n for _, n in target.machine.bus.profile_sites(0x4002_1018)]
        assert counts == sorted(counts, reverse=True)

    def test_the_report_includes_them(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)
        report = "\n".join(target.emulator.mmio_profile_report(3))
        assert "from 0x%08x" % (CODE_BASE + 2) in report or \
               "from 0x%08x" % (CODE_BASE + 4) in report, report

    def test_reset_clears_them(self, make_target):
        target = make_target(source=self.SNIPPET)
        target.profiling = True
        run_until_halt(target, max_instructions=20_000)
        assert target.machine.bus.profile_sites(0x4002_1018)
        target.machine.bus.profile_reset()
        assert target.machine.bus.profile_sites(0x4002_1018) == []

    def test_the_table_is_capped(self, make_target):
        """A board touching one register from thousands of sites must not
        grow this without bound."""
        bus = make_target(source="b .").machine.bus
        assert bus.MAX_SITES_PER_ADDRESS <= 64

# SPDX-License-Identifier: GPL-3.0-or-later
"""End-to-end runs of real firmware images, and the CLI."""

from __future__ import annotations

import pytest
from conftest import BOARDS

from stm32emu.cli import main
from stm32emu.emulator import StopReason
from stm32emu.harness import Target


class TestPeripheralSelfTest:
    """The emulator checked from inside a real firmware.

    Everything else in the suite drives peripherals from Python, which
    exercises the registers *we thought* a driver uses. This is C compiled by
    arm-none-eabi-gcc against the real register layout, doing what a
    driver does in the order it does it, and checking against constants
    derived from the algorithms rather than read back out of the emulator --
    a constant taken from the thing under test only proves it agrees with
    itself.

    Built by `tools/make_selftest_firmware.py`; the image is committed so this
    runs without the toolchain. It exits with the number of failed checks.
    """

    BOARD = BOARDS / "f4discovery" / "selftest.yaml"

    @pytest.fixture
    def target(self):
        if not (self.BOARD.parent / "selftest.bin").is_file():
            pytest.skip("self-test firmware not built; "
                        "run tools/make_selftest_firmware.py")
        t = Target.from_config(self.BOARD)
        yield t
        t.finish()

    def test_every_check_passes(self, target):
        from stm32emu.emulator import StopReason

        stats = target.run(max_instructions=20_000_000, interrupt_period=2000)
        output = bytes(target.semihosting.output).decode("utf-8", "replace")

        assert stats.stop_reason == StopReason.SEMIHOSTING_EXIT, (
            f"the firmware did not reach exit():\n{output}"
        )
        assert target.semihosting.exit_code == 0, (
            f"{target.semihosting.exit_code} check(s) failed:\n{output}"
        )
        assert "FAIL" not in output, output

    def test_it_covers_the_peripherals_it_claims(self, target):
        """A firmware that silently stopped checking things would still pass
        the assertion above."""
        target.run(max_instructions=20_000_000, interrupt_period=2000)
        output = bytes(target.semihosting.output).decode("utf-8", "replace")
        for section in ("CRC", "HASH", "CRYP", "RNG", "DWT", "bxCAN",
                        "TIM", "SPI", "I2C", "DMA", "SPI/DMA", "USART",
                        "interrupts"):
            assert section in output, f"{section} was not exercised"
        assert output.count("  ok ") >= 35, output

    def test_the_bytes_reached_the_usart(self, target):
        """Evidence from outside the firmware: it reports its own success, so
        something that never touched the bus would still pass above."""
        target.run(max_instructions=20_000_000, interrupt_period=2000)
        assert b"selftest usart ok" in target.usart_output("USART1")

    def test_the_interrupts_really_were_taken(self, target):
        """Likewise for the interrupt section -- SysTick plus at least the
        two TIM2 updates the firmware waits for."""
        stats = target.run(max_instructions=20_000_000, interrupt_period=2000)
        assert stats.exceptions_taken >= 5


class TestF1PeripheralSelfTest:
    """The same idea as above, aimed at where the two families diverge.

    `CLAUDE.md`'s F1/F4 table lists five splits -- GPIO configuration, the
    EXTI pin mux, RCC, DMA and the core -- and each is a separate
    implementation picked by `ctx.family`, so F4 passing proves nothing about
    F1. Backing out any of the three fixes this arrived with makes it hang or
    fail: see the tool's docstring for which.

    It also drives an interrupt end to end, which no C image had done: the
    vector table is relocated into RAM, a handler installed at run time, and
    EXTI0 software-triggered twice -- so exception entry *and* return are on
    the path, not just entry.
    """

    BOARD = BOARDS / "bluepill" / "selftest_f1.yaml"

    @pytest.fixture
    def target(self):
        if not (self.BOARD.parent / "selftest_f1.bin").is_file():
            pytest.skip("F1 self-test firmware not built; "
                        "run tools/make_f1_selftest_firmware.py")
        t = Target.from_config(self.BOARD)
        yield t
        t.finish()

    def test_every_check_passes(self, target):
        # The RTC check waits out a virtual second, which is `hclk`
        # instructions -- the board file runs this rig at 8 MHz to keep that
        # affordable, and the budget here is that plus room to work.
        stats = target.run(max_instructions=20_000_000, interrupt_period=2000)
        output = bytes(target.semihosting.output).decode("utf-8", "replace")

        assert stats.stop_reason == StopReason.SEMIHOSTING_EXIT, (
            f"the firmware did not reach exit():\n{output}"
        )
        assert target.semihosting.exit_code == 0, (
            f"{target.semihosting.exit_code} check(s) failed:\n{output}"
        )
        assert "FAIL" not in output, output

    def test_it_covers_the_divergences_it_claims(self, target):
        target.run(max_instructions=20_000_000, interrupt_period=2000)
        output = bytes(target.semihosting.output).decode("utf-8", "replace")
        for section in ("ADC", "GPIO", "EXTI/NVIC", "RTC", "DMA", "FLASH"):
            assert section in output, f"{section} was not exercised"
        assert output.count("  ok ") >= 26, output

    def test_the_interrupt_really_was_taken(self, target):
        """Evidence from outside the firmware, not just its own report."""
        stats = target.run(max_instructions=20_000_000, interrupt_period=2000)
        assert stats.exceptions_taken == 2, "EXTI0 was not delivered twice"


class TestSerialShell:
    """A firmware with a prompt, and a conversation with it.

    The panel's serial console shipped tested against synthetic input: post a
    key event, assert the byte turns up in `DR`. That proves the plumbing and
    stops there, because no board in the tree had anything to say back. This
    one does -- `tools/make_shell_firmware.py` builds a command shell that
    blocks in `while (!(SR & RXNE))`, echoes what you type and acts on it.

    What that adds over a canned `input:` string is the timing. A board file's
    `input:` is staged before the run and read whenever firmware gets round to
    it, so it cannot distinguish a console that delivers bytes from one that
    does not: the bytes were already there. Here every byte arrives *during*
    the run, through the same `push_rx` the panel uses.

    The assertion worth having is `led`, which moves a pin. Checking only for
    text in the transcript would pass against a firmware that parroted its
    input back.
    """

    BOARD = BOARDS / "bluepill" / "shell.yaml"
    #: Enough to clear the banner and reach the first prompt.
    BOOT = 200_000
    #: Per command. Generous -- the whole session above runs in ~2.3M.
    BUDGET = 300_000

    @pytest.fixture
    def shell(self):
        if not (self.BOARD.parent / "shell.bin").is_file():
            pytest.skip("shell firmware not built; run tools/make_shell_firmware.py")
        target = Target.from_config(self.BOARD)
        target.run(max_instructions=self.BOOT)
        yield target
        target.finish()

    def say(self, target, text: str) -> str:
        """Type at the firmware and return what came back while it ran."""
        before = len(target.usart_output())
        usart = target.peripheral("USART1")
        for byte in text.encode():
            usart.push_rx(byte)
        # `max_instructions` is an absolute cap counted from reset, not a
        # per-call allowance, so it has to be moved along each time.
        target.run(max_instructions=target.stats.instructions + self.BUDGET)
        return bytes(target.usart_output())[before:].decode("utf-8", "replace")

    def test_it_reaches_its_prompt(self, shell):
        out = bytes(shell.usart_output()).decode("utf-8", "replace")
        assert "stm32emu shell" in out, out
        assert out.endswith("> "), f"no prompt at the end of:\n{out!r}"

    def test_it_echoes_what_you_type(self, shell):
        """Without an echo the console would look identical whether the
        firmware accepted input or ignored it -- the panel renders what
        crossed the wire, not what was pressed."""
        assert self.say(shell, "abc") == "abc"

    def test_a_command_is_parsed_and_answered(self, shell):
        assert "42" in self.say(shell, "add 2 40\r")

    def test_arguments_reach_it_intact(self, shell):
        assert "hello there" in self.say(shell, "echo hello there\r")

    def test_a_command_changes_the_hardware(self, shell):
        """The evidence that does not come from the firmware's own printing.

        PC13 is active low on this board, so `led on` drives it to ground.
        """
        assert shell.pin("PC13") is True, "the LED should start off"
        self.say(shell, "led on\r")
        assert shell.pin("PC13") is False, "'led on' did not reach the GPIO"
        self.say(shell, "led off\r")
        assert shell.pin("PC13") is True

    def test_the_answer_is_computed_when_asked(self, shell):
        """`uptime` reads DWT's cycle counter, so two answers must differ. A
        reply assembled at build time would give the same number twice."""
        import re

        def cycles(text: str) -> int:
            match = re.search(r"(\d+) cycles", text)
            assert match, f"no cycle count in {text!r}"
            return int(match.group(1))

        first = cycles(self.say(shell, "uptime\r"))
        second = cycles(self.say(shell, "uptime\r"))
        assert first < second, "the counter did not move between two asks"

    def test_an_unknown_command_is_reported(self, shell):
        assert "? frobnicate" in self.say(shell, "frobnicate\r")

    def test_backspace_edits_the_line(self, shell):
        """The panel sends 0x08 for Backspace; the firmware has to rub the
        character out rather than treat it as input."""
        assert "42" in self.say(shell, "add 2 4Q\b0\r")

    def test_quit_stops_the_machine(self, shell):
        out = self.say(shell, "quit\r")
        assert "bye" in out
        assert shell.stats.stop_reason == StopReason.SEMIHOSTING_EXIT
        assert shell.semihosting.exit_code == 0

    def test_a_spy_records_both_directions(self, shell):
        """What the panel's console reads. A `usart_probe` is attached to the
        same port and keeps working, which is the point of a spy being
        passive rather than a device."""
        self.say(shell, "add 1 1\r")
        spy = shell.spy("USART1")
        sent = [t for t in spy.transactions if t.sending]
        received = [t for t in spy.transactions if not t.sending]
        assert sent and received, "the spy saw only one direction"
        assert b"add 1 1" in b"".join(bytes(t.miso) for t in received)
        assert b"2" in b"".join(bytes(t.mosi) for t in sent)


class TestNewlibSemihosting:
    """A real hosted-newlib firmware, built by arm-none-eabi-gcc.

    The semihosting implementation was originally written against hand-rolled
    ``bkpt 0xab`` snippets, which test the calls we *thought* firmware makes.
    Real newlib makes different ones, in its own order, and the difference was
    a live bug: it opens ``:semihosting-features`` to ask whether the host
    understands SYS_EXIT_EXTENDED, and because we refused that probe it fell
    back to plain SYS_EXIT -- which on a 32-bit target has nowhere to put an
    exit code, so every ``exit(n)`` arrived as 0.
    """

    BOARD = BOARDS / "bluepill" / "semihosting.yaml"

    @pytest.fixture
    def target(self):
        if not self.BOARD.is_file() or not (self.BOARD.parent / "semihosting.bin").is_file():
            pytest.skip("semihosting demo not built; run tools/make_semihosting_demo.py")
        t = Target.from_config(self.BOARD)
        yield t
        t.finish()

    def test_stdio_comes_out(self, target):
        """printf, puts and a heap allocation, with no UART configured."""
        target.run(max_instructions=5_000_000, interrupt_period=2000)
        out = bytes(target.semihosting.output)
        assert b"hello from newlib" in out
        assert b"printf 42 works 0xbeef" in out, "format arguments"
        assert b"heap ok" in out, "malloc worked, so SYS_HEAPINFO answered sanely"

    def test_stderr_is_a_separate_stream(self, target):
        target.run(max_instructions=5_000_000, interrupt_period=2000)
        assert b"stderr works" in bytes(target.semihosting.stderr)

    def test_it_exits_cleanly(self, target):
        from stm32emu.emulator import StopReason

        stats = target.run(max_instructions=5_000_000, interrupt_period=2000)
        assert stats.stop_reason == StopReason.SEMIHOSTING_EXIT
        assert target.semihosting.exit_code == 0

    def test_the_capability_probe_is_answered(self, target):
        """The fix. Without it newlib never learns extended exit exists."""
        target.run(max_instructions=5_000_000, interrupt_period=2000)
        assert target.semihosting.features_read, (
            "newlib never read :semihosting-features -- exit statuses will "
            "silently collapse to 0"
        )
        assert target.semihosting.exit_extended, (
            "newlib chose plain SYS_EXIT, which cannot carry a status"
        )

    def test_no_host_files_are_opened(self, target, caplog):
        """The refusal is still in place for anything that is not special."""
        import logging

        with caplog.at_level(logging.WARNING):
            target.run(max_instructions=5_000_000, interrupt_period=2000)
        assert not [r for r in caplog.records if "tried to open" in r.message]


class TestDemoFirmware:
    """The bundled demo brings up clocks, GPIO, USART and SysTick, then stops."""

    @pytest.mark.parametrize(
        "board,led,expected_ticks",
        [
            ("bluepill", "PC13", 4),
            ("f4discovery", "PD12", 4),
        ],
    )
    def test_runs_to_completion(self, board, led, expected_ticks, demo_f103, demo_f407):
        target = Target.from_config(BOARDS / board / "board.yaml")
        stats = target.run(
            max_instructions=5_000_000, stop_at_busy_loop=True, interrupt_period=256
        )

        assert b"hello from firmware" in target.usart_output("USART1")
        # The firmware waits for four SysTick interrupts before halting.
        assert target.read_u32(0x2000_0000) >= expected_ticks
        assert stats.exceptions_taken >= expected_ticks
        assert stats.stop_reason == StopReason.BUSY_LOOP
        target.finish()

    def test_clock_enables_are_observable(self, demo_f103):
        """RCC traces are the fastest way to see what a firmware brings up."""
        target = Target.from_config(BOARDS / "bluepill" / "board.yaml")
        target.run(max_instructions=200_000, stop_at_busy_loop=True, interrupt_period=256)
        rcc = target.peripheral("RCC")
        apb2enr = rcc.read(target.system, 0x18)
        assert apb2enr & (1 << 2), "GPIOA clock enabled"
        assert apb2enr & (1 << 4), "GPIOC clock enabled"
        assert apb2enr & (1 << 14), "USART1 clock enabled"
        target.finish()

    def test_led_pin_is_configured_as_an_output(self, demo_f103):
        target = Target.from_config(BOARDS / "bluepill" / "board.yaml")
        target.run(max_instructions=200_000, stop_at_busy_loop=True, interrupt_period=256)
        gpioc = target.peripheral("GPIOC")
        assert gpioc.output_mask() & (1 << 13), "PC13 driven as an output"
        target.finish()

    def test_instruction_budget_is_respected(self, demo_f103):
        target = Target.from_config(BOARDS / "bluepill" / "board.yaml")
        stats = target.run(max_instructions=10_000, interrupt_period=1000)
        assert stats.stop_reason == StopReason.MAX_INSTRUCTIONS
        assert 10_000 <= stats.instructions <= 11_000
        target.finish()

    def test_stop_address(self, demo_f103):
        target = Target.from_config(BOARDS / "bluepill" / "board.yaml")
        # 0x08000160 is the reset routine's first instruction (RESET_OFF).
        stats = target.run(max_instructions=500_000, stop_at=0x0800_0180)
        assert stats.stop_reason == StopReason.STOP_ADDRESS
        assert stats.stop_pc == 0x0800_0180
        target.finish()


class TestHarness:
    def test_from_mcu_with_inline_firmware(self, assemble):
        code = assemble("movs r0, #42\nb .", 0x0800_0000)
        # Vector table then code: build the image by hand.
        import struct

        image = struct.pack("<II", 0x2000_5000, 0x0800_0009) + b"\x00" * 0 + code
        target = Target.from_mcu("stm32f103c8", firmware=image)
        # Code sits right after the 8-byte vector table.
        target.load(assemble("movs r0, #42\nb .", 0x0800_0008), 0x0800_0008)
        target.run(max_instructions=1000, stop_at_busy_loop=True)
        assert target.reg("r0") == 42
        target.finish()

    def test_run_can_be_called_repeatedly(self, make_target):
        """Run, poke at the machine, run again -- the normal harness rhythm.

        Regression: run() used to leave `_stop_requested` set, so every call
        after the first executed nothing and returned instantly, which looks
        just like the firmware ignoring your input.
        """
        target = make_target(
            source="""
                movs r0, #0
            loop:
                adds r0, r0, #1
                b loop
            """,
        )
        target.run(max_instructions=5_000)
        # run() returns the live Stats object, so snapshot the count.
        after_first = target.stats.instructions
        assert after_first >= 5_000

        target.run(max_instructions=after_first + 5_000)
        assert target.stats.instructions > after_first, "second run executed nothing"
        assert target.reg("r0") > 0

    def test_memory_accessors(self, make_target):
        target = make_target(source="b .")
        target.write_u32(0x2000_0010, 0xDEAD_BEEF)
        assert target.read_u32(0x2000_0010) == 0xDEAD_BEEF
        assert target.read(0x2000_0010, 4) == b"\xef\xbe\xad\xde"

    def test_unmapped_access_is_survivable(self, make_target, caplog):
        """By default a stray access maps a zero page rather than dying."""
        import logging

        target = make_target(
            source="""
                movw r0, #0x0000
                movt r0, #0xC000          // outside every region and MMIO window
                ldr  r1, [r0]
                movs r2, #7
                b .
            """,
        )
        with caplog.at_level(logging.WARNING):
            target.run(max_instructions=50_000, stop_at_busy_loop=True)
        assert target.reg("r2") == 7, "execution continued past the bad access"
        assert any("unmapped" in r.getMessage() for r in caplog.records)

    def test_context_manager_finishes_devices(self, tmp_path):
        with Target.from_mcu(
            "stm32f103c8",
            devices={"usart_probe": [{"peripheral": "USART1", "file": str(tmp_path / "u.log")}]},
        ) as target:
            probe = target.machine.devices.find_serial("USART1")
            probe.xfer(target.system, 0x41)
        assert (tmp_path / "u.log").read_bytes() == b"A"


class TestCli:
    def test_devices_listing(self, capsys):
        assert main(["devices"]) == 0
        out = capsys.readouterr().out
        assert "stm32f103c8" in out
        assert "stm32f407vg" in out
        assert "cortex-m3" in out and "cortex-m4" in out

    def test_info(self, capsys, demo_f103):
        assert main(["info", str(BOARDS / "bluepill" / "board.yaml")]) == 0
        out = capsys.readouterr().out
        assert "cortex-m3" in out
        assert "0x08000000" in out
        assert "USART1" in out

    def test_info_lists_peripherals(self, capsys, demo_f103):
        assert main(["info", str(BOARDS / "f4discovery" / "board.yaml"), "--peripherals"]) == 0
        out = capsys.readouterr().out
        assert "GPIOD" in out and "SCS" in out

    def test_run(self, demo_f103):
        code = main(
            [
                "run",
                str(BOARDS / "bluepill" / "board.yaml"),
                "--max-instructions", "500000",
                "--busy-loop-stop",
                "--no-window",
                "--no-log-file",        # keep the suite out of the repo's logs/
            ]
        )
        assert code == 0

    def test_missing_config_is_reported(self, capsys):
        assert main(["info", "does-not-exist.yaml"]) == 2
        assert "error" in capsys.readouterr().err


class TestFlashAliasAtZero:
    """BOOT0 low mirrors flash at address 0 on the real part."""

    def test_off_by_default_so_null_reads_are_visible(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        import pytest as _pytest
        from unicorn import UcError

        with _pytest.raises(UcError):
            target.read(0x0000_0000, 4)

    def test_mirror_matches_flash(self, tmp_path):
        """Configured through a board file, address 0 reads back as flash."""
        import struct

        from stm32emu.config import load_config
        from stm32emu.harness import Target

        image = tmp_path / "fw.bin"
        image.write_bytes(struct.pack("<II", 0x2000_5000, 0x0800_0101) + b"\xff" * 64)
        board = tmp_path / "board.yaml"
        board.write_text(
            "mcu: stm32f401rc\n"
            "cpu:\n"
            "  alias_flash_at_zero: true\n"
            "regions:\n"
            "  - name: FLASH\n"
            "    load: fw.bin\n",
            encoding="utf-8",
        )
        target = Target(load_config(board))
        assert target.read_u32(0x0000_0000) == 0x2000_5000, "mirrors the initial SP"
        assert target.read_u32(0x0000_0004) == 0x0800_0101, "and the reset vector"
        assert target.read(0x0000_0000, 8) == target.read(0x0800_0000, 8)
        target.finish()

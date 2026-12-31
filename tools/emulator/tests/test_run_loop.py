# SPDX-License-Identifier: GPL-3.0-or-later
"""Run-loop and harness behaviour that only shows across more than one run.

Each of these passed every existing test because those run once and look.
The failures need a second step: resume after a GUI step, a second run() after
a watchpoint, a reset after the firmware has changed core state, a coverage
recorder switched on after code has already been translated.
"""

from __future__ import annotations

import pytest
from conftest import CODE_BASE, run_until_halt
from unicorn import UC_HOOK_BLOCK
from unicorn import arm_const as ac

from stm32emu.emulator import StopReason
from stm32emu.peripherals.core import EXC_SYSTICK

LOOP = """
        movs r0, #0
    loop:
        adds r0, r0, #1
        b    loop
"""
HANDLER_RAN = 0x2000_0200
HANDLER = """
        movs r1, #1
        ldr  r2, =0x20000200
        str  r1, [r2]
        bx   lr
"""
HANDLER_ADDR = 0x0800_0800        # where make_target puts the first handler


class OldStylePanel:
    """The GUI's halt protocol, minus the panel: poll() asks to halt on every
    pump while paused -- which is what the real one did during a step -- and
    serve_while_halted() steps once and then resumes."""

    def __init__(self, emulator):
        self.emulator = emulator
        self.paused = False
        self.halts = 0

    def poll(self):
        if self.paused:
            self.emulator.request_stop(StopReason.GDB)

    def serve_while_halted(self):
        self.halts += 1
        self.paused = True
        self.emulator.step(1)
        self.emulator.clear_breakpoints()
        self.paused = False
        return True


class TestStepThenResume:
    def test_the_run_continues_after_a_step(self, make_target):
        target = make_target(source=LOOP)
        target.reset()
        panel = OldStylePanel(target.emulator)
        target.emulator.gui = panel
        target.break_at(CODE_BASE + 2)
        stats = target.run(max_instructions=50_000, interrupt_period=2000)
        assert panel.halts == 1
        assert stats.stop_reason == StopReason.MAX_INSTRUCTIONS, (
            "a stale stop request from the step ended the whole session")


class TestWatchpointResumeOnTheBudget:
    def test_a_handler_taken_on_the_step_over_lands_in_pc(self, make_target):
        target = make_target(
            source="""
                ldr  r4, =0x20000100
            loop:
                str  r0, [r4]
                adds r0, #1
                b    loop
            """,
            handlers={EXC_SYSTICK: HANDLER},
        )
        target.watch_at(0x2000_0100, 4, "write")
        stats = target.run(max_instructions=10_000, interrupt_period=2000)
        assert stats.stop_reason == StopReason.WATCHPOINT
        target.clear_watch(0x2000_0100, 4, "write")
        target.machine.nvic.pend(EXC_SYSTICK)

        # One instruction of budget: exactly the step over the store, whose
        # pump takes the SysTick -- and then the budget ends the run.
        target.run(max_instructions=target.stats.instructions + 1)
        assert target.reg("pc") == HANDLER_ADDR, "handler PC was left in a local"
        assert target.machine.nvic.stack == [EXC_SYSTICK]

        target.run(max_instructions=target.stats.instructions + 5_000)
        assert target.read_u32(HANDLER_RAN) == 1
        assert target.machine.nvic.stack == []


class TestReset:
    def test_reset_inside_a_handler_clears_the_exception(self, make_target):
        target = make_target(source=LOOP, handlers={EXC_SYSTICK: "b ."})
        target.machine.nvic.pend(EXC_SYSTICK)
        target.run(max_instructions=5_000, interrupt_period=64)
        assert target.machine.nvic.stack == [EXC_SYSTICK], "precondition"
        target.reset()
        assert target.machine.nvic.stack == []
        assert target.machine.nvic.active == 0
        assert target.reg("ipsr") == 0

    def test_reset_clears_primask_and_systick(self, make_target):
        target = make_target(source="cpsid i\n b .")
        systick = target.machine.systick
        systick.ctrl = systick.CTRL_ENABLE | systick.CTRL_TICKINT
        run_until_halt(target)
        assert target.reg("primask") == 1, "precondition"
        target.reset()
        assert target.reg("primask") == 0
        assert systick.ctrl == 0

    def test_reset_returns_peripherals_to_power_on(self, make_target):
        target = make_target()
        usart = target.peripheral("USART1")
        usart.cr1 = 0x200C
        target.reset()          # the first reset leaves staged state alone
        assert usart.cr1 == 0x200C
        target.reset()
        assert usart.cr1 == 0

    def test_a_requested_reset_can_be_run_again(self, make_target):
        target = make_target(source="""
            ldr  r0, =0xE000ED0C
            ldr  r1, =0x05FA0004
            str  r1, [r0]
            b .
        """)
        stats = target.run(max_instructions=10_000)
        assert stats.stop_reason == StopReason.RESET
        before = target.stats.instructions
        target.reset()
        target.run(max_instructions=before + 10_000)
        assert target.stats.instructions > before, "nothing ran after the reset"


class TestHooksAddedMidRun:
    def test_coverage_switched_on_after_a_run_sees_old_code(self, make_target):
        target = make_target(source=LOOP)
        target.run(max_instructions=5_000)
        cov = target.record_coverage()
        cov.reset()
        target.run(max_instructions=target.stats.instructions + 5_000)
        assert cov.blocks, "the block hook never fired for translated code"

    def test_busy_loop_stop_on_a_second_run(self, make_target):
        target = make_target(source="b .")
        target.run(max_instructions=1_000)
        stats = target.run(max_instructions=5_000_000, stop_at_busy_loop=True)
        assert stats.stop_reason == StopReason.BUSY_LOOP

    def test_the_block_hook_is_installed_once(self, make_target, monkeypatch):
        target = make_target(source=LOOP)
        added = []
        real = target.uc.hook_add

        def counting(kind, *args, **kwargs):
            if kind == UC_HOOK_BLOCK:
                added.append(kind)
            return real(kind, *args, **kwargs)

        monkeypatch.setattr(target.uc, "hook_add", counting)
        target.record_coverage()
        target.run(max_instructions=1_000, stop_at_busy_loop=True)
        assert len(added) == 1


class TestClockCharging:
    def test_a_breakpoint_stop_is_not_charged_a_whole_chunk(self, make_target):
        target = make_target(source=LOOP)
        target.break_at(CODE_BASE + 2)
        stats = target.run(max_instructions=10_000, interrupt_period=2000)
        assert stats.stop_reason == StopReason.GDB
        assert stats.instructions < 10, f"charged {stats.instructions}"

    def test_a_terminal_stop_does_not_take_a_pending_interrupt(self, make_target):
        target = make_target(
            source="""
                movs r0, #0x18
                ldr  r1, =0x20026
                bkpt 0xab
                b .
            """,
            handlers={EXC_SYSTICK: HANDLER},
        )
        target.machine.nvic.pend(EXC_SYSTICK)
        stats = target.run(max_instructions=10_000, interrupt_period=2000)
        assert stats.stop_reason == StopReason.SEMIHOSTING_EXIT
        assert stats.stop_pc != HANDLER_ADDR, "exit() reported from inside SysTick"
        assert target.machine.nvic.stack == []


class TestStopAddress:
    def test_it_can_be_cleared(self, make_target):
        target = make_target(source=LOOP)
        stats = target.run(max_instructions=10_000, stop_at=CODE_BASE + 2)
        assert stats.stop_reason == StopReason.STOP_ADDRESS
        stats = target.run(max_instructions=20_000, stop_at=None)
        assert stats.stop_reason == StopReason.MAX_INSTRUCTIONS

    def test_the_thumb_bit_is_ignored(self, make_target):
        target = make_target(source=LOOP)
        stats = target.run(max_instructions=10_000, stop_at=(CODE_BASE + 2) | 1)
        assert stats.stop_reason == StopReason.STOP_ADDRESS

    def test_a_stop_address_set_after_the_code_ran(self, make_target):
        """Unicorn compiles the `until` check into translated blocks, so a
        block translated with no stop address never stopped there later --
        except by luck, at a chunk boundary."""
        target = make_target(source=LOOP)
        target.run(max_instructions=5_001, interrupt_period=2001)
        r0 = target.reg("r0")
        stats = target.run(max_instructions=target.stats.instructions + 100_000,
                           stop_at=CODE_BASE + 2)
        assert stats.stop_reason == StopReason.STOP_ADDRESS
        assert target.reg("r0") - r0 <= 1, "ran on past the stop address"

    def test_running_again_leaves_the_stop_address(self, make_target):
        target = make_target(source=LOOP)
        target.run(max_instructions=10_000, stop_at=CODE_BASE + 2)
        r0 = target.reg("r0")
        stats = target.run()
        assert stats.stop_reason == StopReason.STOP_ADDRESS
        assert target.reg("r0") == r0 + 1, "the second run did no work"


def test_run_to_without_a_budget_after_a_budgeted_run(make_target):
    target = make_target(source=LOOP)
    target.run(max_instructions=100)
    assert target.run_to(CODE_BASE + 4) is True


def test_flash_patches_reach_the_mirror_at_zero():
    from stm32emu.config import Config, apply_mcu_defaults
    from stm32emu.system import create_unicorn, map_memory

    config = Config.model_validate({
        "mcu": "stm32f103c8", "regions": [],
        "patches": [{"start": 0x0800_0010, "data": "de ad be ef"}],
    })
    apply_mcu_defaults(config)
    config.cpu.alias_flash_at_zero = True
    uc = create_unicorn(config)
    map_memory(uc, config)
    assert bytes(uc.mem_read(0x10, 4)) == bytes.fromhex("deadbeef")


def test_unknown_button_message_says_none(make_target):
    target = make_target()
    with pytest.raises(KeyError, match=r"\(none\)"):
        target.press("OK")


def test_reset_writes_a_clean_xpsr(make_target):
    target = make_target()
    target.reset()
    target.reset()
    assert target.uc.reg_read(ac.UC_ARM_REG_XPSR) & 0x1FF == 0

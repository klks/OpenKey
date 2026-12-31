# SPDX-License-Identifier: GPL-3.0-or-later
"""Switching the board off.

Two mechanisms, because firmware uses both: Cortex-M Standby (SCR.SLEEPDEEP
plus WFI) and the self-latching power circuit on battery-powered boards, where
the MCU holds its own regulator on through a GPIO.

Unicorn ends a chunk on WFI and leaves PC on the following halfword. Without
these checks the run loop simply resumed there, so firmware that had shut
itself down carried on executing and the panel never went dark.
"""

import pytest
from conftest import run_until_halt

from stm32emu.emulator import StopReason
from stm32emu.util import parse_pin

SET_SLEEPDEEP = """
    ldr r0, =0xE000ED10
    movs r1, #4
    str r1, [r0]
"""


class TestStandby:
    def test_wfi_with_sleepdeep_powers_the_board_off(self, make_target):
        target = make_target(source=SET_SLEEPDEEP + """
            wfi
            b .
        """)
        stats = run_until_halt(target)

        assert target.emulator.powered_off
        assert stats.stop_reason == StopReason.POWERED_OFF
        assert "Standby" in target.emulator.power_off_reason

    def test_wfi_without_sleepdeep_is_just_an_idle_hint(self, make_target):
        """Plain sleep-on-WFI is an idle loop, not a shutdown."""
        target = make_target(source="""
            wfi
            movs r0, #7
            b .
        """)
        run_until_halt(target)

        assert not target.emulator.powered_off
        assert target.reg("r0") == 7, "execution must continue past the wfi"

    def test_a_powered_off_board_executes_nothing(self, make_target):
        target = make_target(source=SET_SLEEPDEEP + """
            wfi
            b .
        """)
        run_until_halt(target)
        before = target.emulator.stats.instructions

        stats = target.run(max_instructions=before + 100_000)
        assert stats.instructions == before
        assert stats.stop_reason == StopReason.POWERED_OFF

    def test_power_on_is_a_cold_start(self, make_target):
        target = make_target(source=SET_SLEEPDEEP + """
            wfi
            b .
        """)
        run_until_halt(target)

        target.emulator.power_on()
        assert not target.emulator.powered_off
        # Standby wakes through the reset vector, so SCR must be clear again --
        # otherwise the very next wfi would look like another shutdown.
        assert target.emulator.scb.scr == 0

    def test_standby_detection_can_be_switched_off(self, make_target):
        target = make_target(source=SET_SLEEPDEEP + """
            wfi
            movs r0, #7
            b .
        """)
        target.config.peripherals.power.standby_is_off = False
        run_until_halt(target)

        assert not target.emulator.powered_off
        assert target.reg("r0") == 7


class TestPowerHold:
    """A board that latches its own supply through a GPIO."""

    @pytest.fixture
    def held(self, make_target):
        # PA5 high = hold. Enable GPIOA, make PA5 an output, drive it high.
        target = make_target(source="""
            ldr r0, =0x40021018
            movs r1, #4
            str r1, [r0]          @ RCC_APB2ENR: GPIOA clock
            ldr r0, =0x40010800
            ldr r1, =0x00300000
            str r1, [r0]          @ CRL: PA5 output push-pull
            ldr r0, =0x40010810
            movs r2, #32
            str r2, [r0]          @ BSRR: PA5 high -- take hold
            b .
        """)
        target.config.peripherals.power.hold_pin = "PA5"
        target.emulator._install_power_hold()
        return target

    def test_releasing_the_hold_pin_powers_off(self, held):
        run_until_halt(held)
        assert held.emulator._hold_armed, "firmware must assert the hold first"
        assert not held.emulator.powered_off

        port, pin = parse_pin("PA5")
        held.machine.gpio.pin_driven(held.system, port, pin, False)

        assert held.emulator.powered_off
        assert "PA5" in held.emulator.power_off_reason

    def test_a_low_pin_before_the_firmware_takes_hold_is_ignored(self, make_target):
        """At reset the pin is simply unconfigured, not released."""
        target = make_target(source="b .")
        target.config.peripherals.power.hold_pin = "PA5"
        target.emulator._install_power_hold()

        port, pin = parse_pin("PA5")
        target.machine.gpio.pin_driven(target.system, port, pin, False)
        assert not target.emulator.powered_off

    def test_boards_without_a_hold_pin_are_unaffected(self, make_target):
        target = make_target(source="b .")
        run_until_halt(target)
        assert not target.emulator.powered_off

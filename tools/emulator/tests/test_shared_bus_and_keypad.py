# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared SPI buses, open-drain pins and
a diode-matrix keypad."""

from __future__ import annotations

import pytest
from conftest import run_until_halt

from stm32emu.config import lookup_mcu


class TestF401Parts:
    def test_rc_is_256k_64k(self):
        info = lookup_mcu("stm32f401rc")
        assert (info["flash"], info["ram"]) == (256 * 1024, 64 * 1024)
        assert info["core"] == "cortex-m4" and info["fpu"] is True
        assert info["default_hclk"] == 84_000_000

    def test_variants_differ(self):
        assert lookup_mcu("stm32f401rd")["flash"] == 384 * 1024
        assert lookup_mcu("stm32f401re")["ram"] == 96 * 1024


class TestSharedSpiBus:
    """Two devices on one SPI, told apart by chip select."""

    @pytest.fixture
    def target(self, make_target):
        return make_target(
            mcu="stm32f401rc",
            source="b .",
            devices={
                "spi_flash": [
                    {"peripheral": "SPI1", "cs_pin": "PB1", "name": "nor",
                     "jedec_id": 0xEF4016, "size": 0x10000},
                    {"peripheral": "SPI1", "cs_pin": "PC4", "name": "other",
                     "jedec_id": 0x1C7017, "size": 0x10000},
                ]
            },
        )

    def _select(self, target, pin: str, asserted: bool) -> None:
        from stm32emu.util import parse_pin

        port, num = parse_pin(pin)
        # Chip select is active low.
        target.machine.gpio.pin_driven(target.system, port, num, not asserted)

    def test_nothing_selected_means_nothing_answers(self, target):
        spi = target.peripheral("SPI1")
        assert spi.target is None
        spi.write(target.system, 0x0C, 0x9F)
        assert spi.read(target.system, 0x0C) == 0xFF

    def test_traffic_reaches_the_selected_device(self, target):
        spi = target.peripheral("SPI1")
        sysm = target.system

        self._select(target, "PB1", True)
        assert spi.target.name == "nor"
        spi.write(sysm, 0x0C, 0x9F)
        spi.read(sysm, 0x0C)
        got = []
        for _ in range(3):
            spi.write(sysm, 0x0C, 0x00)
            got.append(spi.read(sysm, 0x0C))
        assert got == [0xEF, 0x40, 0x16], "the PB1 device answered"

    def test_the_other_device_answers_on_its_own_select(self, target):
        spi = target.peripheral("SPI1")
        sysm = target.system

        self._select(target, "PB1", False)
        self._select(target, "PC4", True)
        assert spi.target.name == "other"
        spi.write(sysm, 0x0C, 0x9F)
        spi.read(sysm, 0x0C)
        got = []
        for _ in range(3):
            spi.write(sysm, 0x0C, 0x00)
            got.append(spi.read(sysm, 0x0C))
        assert got == [0x1C, 0x70, 0x17]

    def test_deselect_resets_the_device_state_machine(self, target):
        spi = target.peripheral("SPI1")
        sysm = target.system
        self._select(target, "PB1", True)
        spi.write(sysm, 0x0C, 0x03)     # start a READ, then abandon it
        spi.read(sysm, 0x0C)            # drain the RX FIFO
        self._select(target, "PB1", False)
        self._select(target, "PB1", True)
        spi.write(sysm, 0x0C, 0x9F)     # a fresh command must be understood
        spi.read(sysm, 0x0C)
        spi.write(sysm, 0x0C, 0x00)
        assert spi.read(sysm, 0x0C) == 0xEF

    def test_single_device_without_cs_still_works(self, make_target):
        """Boards with one device per bus need no chip-select declaration."""
        target = make_target(
            source="b .",
            devices={"spi_flash": [{"peripheral": "SPI1", "jedec_id": 0xEF4016,
                                    "size": 0x1000}]},
        )
        spi = target.peripheral("SPI1")
        assert spi.target is not None


class TestOpenDrain:
    """An open-drain output driven high is released, so the outside world wins."""

    def test_push_pull_output_ignores_external_drive(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="""
                movw r0, #0x0400
                movt r0, #0x4002          // GPIOB
                movs r1, #1
                str  r1, [r0, #0]         // MODER0 = 01, push-pull output
                movs r1, #1
                str  r1, [r0, #0x14]      // ODR = 1
                b .
            """,
        )
        run_until_halt(target)
        target.set_pin("PB0", False)      # try to pull it down from outside
        assert target.pin("PB0") is True, "push-pull wins over external drive"

    def test_open_drain_high_can_be_pulled_low(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="""
                movw r0, #0x0400
                movt r0, #0x4002
                movs r1, #1
                str  r1, [r0, #0]         // MODER0 = 01, output
                movs r1, #1
                str  r1, [r0, #4]         // OTYPER0 = 1, open-drain
                movs r1, #1
                str  r1, [r0, #0x14]      // ODR = 1 -> released
                b .
            """,
        )
        run_until_halt(target)
        # Open-drain nets idle high: the pull-up is usually external, so we do
        # not require PUPDR to be set for this to read as released.
        assert target.pin("PB0") is True, "released open-drain idles high"
        target.set_pin("PB0", False)
        assert target.pin("PB0") is False, "open-drain high is releasable"

    def test_open_drain_low_still_wins(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="""
                movw r0, #0x0400
                movt r0, #0x4002
                movs r1, #1
                str  r1, [r0, #0]
                movs r1, #1
                str  r1, [r0, #4]         // open-drain
                movs r1, #0
                str  r1, [r0, #0x14]      // ODR = 0 -> actively pulling down
                b .
            """,
        )
        run_until_halt(target)
        target.set_pin("PB0", True)
        assert target.pin("PB0") is False, "a pin held low cannot be pulled up"

    def test_pullup_decides_a_floating_input(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="""
                movw r0, #0x0400
                movt r0, #0x4002
                movs r1, #0
                str  r1, [r0, #0]         // MODER0 = 00, input
                movs r1, #1
                str  r1, [r0, #0x0C]      // PUPDR0 = 01, pull-up
                b .
            """,
        )
        run_until_halt(target)
        assert target.pin("PB0") is True, "nothing attached -> the pull-up decides"


class TestMatrixKeypad:
    """The 13-key layout: keys are diodes, so direction matters."""

    KEYS = [
        {"key": 16, "drive": "PC14", "sense": "PC13"},
        {"key": 19, "ground": "PC13"},
        {"key": 21, "drive": "PC3", "sense": "PC14", "name": "back"},
        {"key": 22, "drive": "PC13", "sense": "PC14"},
    ]

    @pytest.fixture
    def target(self, make_target):
        return make_target(
            mcu="stm32f401rc",
            source="b .",
            devices={"keypad": [{"name": "keypad",
                                 "lines": ["PC13", "PC14", "PC15", "PC3"],
                                 "keys": self.KEYS}]},
        )

    def _drive(self, target, pin: str, level: bool) -> None:
        from stm32emu.util import parse_pin

        port, num = parse_pin(pin)
        target.machine.gpio.pin_driven(target.system, port, num, level)

    def test_idle_lines_read_high(self, target):
        pad = target.keypad()
        assert all(pad._level((2, n)) for n in (13, 14, 15, 3))

    def test_pressed_key_pulls_its_sense_line_low(self, target):
        pad = target.keypad()
        pad.press(22)                          # PC13 -> PC14
        self._drive(target, "PC13", False)     # firmware drives PC13 low
        assert pad._level((2, 14)) is False, "PC14 follows PC13 down"
        assert pad._level((2, 15)) is True, "unrelated lines stay high"

    def test_sense_line_only_follows_once_the_drive_line_is_low(self, target):
        pad = target.keypad()
        pad.press(22)
        self._drive(target, "PC13", True)      # not scanning this line yet
        assert pad._level((2, 14)) is True

    def test_direction_distinguishes_two_keys(self, target):
        """Key 22 is PC13->PC14; key 16 is PC14->PC13. Same pair, different keys."""
        pad = target.keypad()
        self._drive(target, "PC13", False)
        self._drive(target, "PC14", True)

        pad.press(22)
        assert pad._level((2, 14)) is False, "key 22 conducts PC13 -> PC14"
        pad.press(16)
        assert pad._level((2, 14)) is True, "key 16 does not conduct that way"

    def test_grounded_key_needs_no_drive(self, target):
        pad = target.keypad()
        pad.press(19)
        assert pad._level((2, 13)) is False, "key 19 grounds PC13 directly"

    def test_release(self, target):
        pad = target.keypad()
        pad.press(22)
        self._drive(target, "PC13", False)
        assert pad._level((2, 14)) is False
        pad.release()
        assert pad._level((2, 14)) is True

    def test_press_by_name(self, target):
        target.press_key("back")
        assert target.keypad().pressed == 21

    def test_unknown_key_is_rejected(self, target):
        with pytest.raises(KeyError, match="unknown key"):
            target.keypad().press(99)

    def test_firmware_sees_the_press_through_idr(self, make_target):
        """End to end: configure the lines as the firmware does, scan, and read
        the pressed key out of IDR."""
        target = make_target(
            mcu="stm32f401rc",
            source="""
                movw r0, #0x0800
                movt r0, #0x4002          // GPIOC
                movw r1, #0x0000
                movt r1, #0x5400          // MODER: PC13/14/15 outputs
                orr  r1, r1, #0x40        // PC3 output
                str  r1, [r0, #0]
                movw r1, #0xE008          // OTYPER: those four open-drain
                str  r1, [r0, #4]
                movw r1, #0xE008
                str  r1, [r0, #0x14]      // ODR: all released (high)
                ldr  r4, [r0, #0x10]      // IDR with nothing driven
                movw r1, #0xC008          // drive PC13 low, rest high
                str  r1, [r0, #0x14]
                ldr  r5, [r0, #0x10]      // IDR while scanning PC13
                b .
            """,
            devices={"keypad": [{"name": "keypad",
                                 "lines": ["PC13", "PC14", "PC15", "PC3"],
                                 "keys": self.KEYS}]},
        )
        target.keypad().press(22)         # PC13 -> PC14
        run_until_halt(target)

        assert target.reg("r4") & (1 << 14), "PC14 high before the scan step"
        assert not target.reg("r5") & (1 << 14), "PC14 pulled low during it"
        assert target.reg("r5") & (1 << 15), "PC15 unaffected"

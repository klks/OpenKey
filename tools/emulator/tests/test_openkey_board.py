# SPDX-License-Identifier: GPL-3.0-or-later
"""Wiring of the OpenKey board, driven through the registers. No firmware needed."""

from __future__ import annotations

from pathlib import Path

import pytest

from stm32emu.config import load_config
from stm32emu.harness import Target

BOARD = Path(__file__).resolve().parent.parent / "devices" / "openkey" / "board.yaml"

GPIO = {"A": 0x4002_0000, "B": 0x4002_0400, "C": 0x4002_0800, "D": 0x4002_0C00}
MODER, OTYPER, PUPDR, IDR, BSRR = 0x00, 0x04, 0x0C, 0x10, 0x18
SPI1, SPI2 = 0x4001_3000, 0x4000_3800
CR1, DR = 0x00, 0x0C
ADC1 = 0x4001_2000

LINES = ("PC3", "PC13", "PC14", "PC15")

#: key -> (line pulled low, line that then reads low); None = wired to ground.
KEYS = {
    "RIGHT": (None, "PC13"),
    "DETECT": ("PC13", "PC3"),
    "C": ("PC13", "PC14"),
    "READ": ("PC13", "PC15"),
    "SIMULATE": ("PC14", "PC3"),
    "UP": ("PC14", "PC13"),
    "WRITE": ("PC14", "PC15"),
    "OTHER": ("PC15", "PC3"),
    "OK": ("PC15", "PC13"),
    "DOWN": ("PC15", "PC14"),
    "LEFT": ("PC3", "PC13"),
    "BACK": ("PC3", "PC14"),
    "EDIT": ("PC3", "PC15"),
}


class Board:
    def __init__(self, target: Target):
        self.t = target

    def write(self, addr: int, value: int) -> None:
        self.t.machine.bus.write(self.t.system, addr, 4, value)

    def read(self, addr: int) -> int:
        return self.t.machine.bus.read(self.t.system, addr, 4)

    def _field(self, reg: int, pin: int, value: int) -> None:
        self.write(reg, (self.read(reg) & ~(3 << 2 * pin)) | (value << 2 * pin))

    def set(self, pin: str, level: bool) -> None:
        self.write(GPIO[pin[1]] + BSRR, 1 << (int(pin[2:]) + (0 if level else 16)))

    def output(self, pin: str, level: bool = True, open_drain: bool = False) -> None:
        base, n = GPIO[pin[1]], int(pin[2:])
        self.set(pin, level)
        if open_drain:
            self.write(base + OTYPER, self.read(base + OTYPER) | 1 << n)
            self._field(base + PUPDR, n, 1)
        self._field(base + MODER, n, 1)

    def level(self, pin: str) -> bool:
        return bool(self.read(GPIO[pin[1]] + IDR) >> int(pin[2:]) & 1)

    def xfer(self, spi: int, *data: int) -> list[int]:
        out = []
        for byte in data:
            self.write(spi + DR, byte)
            out.append(self.read(spi + DR))
        return out


@pytest.fixture
def board():
    config = load_config(BOARD)
    config.framebuffers[0].image = None  # leave nothing behind
    target = Target(config)
    yield Board(target)
    target.finish()


@pytest.fixture
def spi(board):
    for pin in ("PB1", "PC4", "PB10", "PA2", "PB2", "PA3"):
        board.output(pin, True)
    board.output("PB0", False)
    for base in (SPI1, SPI2):
        board.write(base + CR1, 1 << 6 | 1 << 2)  # SPE, MSTR
    return board


def test_loads():
    config = load_config(BOARD)
    sizes = {r.name: r.size for r in config.regions}
    assert (sizes["FLASH"], sizes["SRAM"]) == (512 * 1024, 96 * 1024)
    assert config.devices.spi_flash[0].size == 8 * 1024 * 1024


@pytest.mark.parametrize("key", [None, *KEYS])
def test_keypad(board, key):
    for line in LINES:
        board.output(line, True, open_drain=True)
    assert set(board.t.keypad().key_names.values()) == set(KEYS)
    if key:
        board.t.press_key(key)
    for drive in (None, *LINES, None):
        for line in LINES:
            board.set(line, line != drive)
        expected = {drive} if drive else set()
        if key:
            wanted, sense = KEYS[key]
            if wanted is None or wanted == drive:
                expected.add(sense)
        assert {line for line in LINES if not board.level(line)} == expected, drive


def test_power_button(board):
    board._field(GPIO["A"] + PUPDR, 0, 2)  # pull-down
    assert not board.level("PA0")
    board.t.press("POWER")
    assert board.level("PA0")
    board.t.release()
    assert not board.level("PA0")


def test_flash_id(spi):
    spi.set("PB1", False)
    assert spi.xfer(SPI1, 0x9F, 0, 0, 0)[1:] == [0xEF, 0x40, 0x17]
    spi.set("PB1", True)
    assert spi.xfer(SPI1, 0x9F, 0, 0, 0) == [0xFF] * 4


def test_panel_id(spi):
    spi.set("PC4", False)
    spi.xfer(SPI1, 0x04)
    spi.set("PB0", True)
    assert spi.xfer(SPI1, 0, 0, 0, 0) == [0x00, 0x42, 0xA9, 0x00]


def _command(board: Board, cmd: int, *data: int) -> None:
    board.set("PB0", False)
    board.xfer(SPI1, cmd)
    board.set("PB0", True)
    board.xfer(SPI1, *data)


def test_panel_window(spi):
    fb = spi.t.framebuffer("LCD")
    assert (fb.width, fb.height) == (240, 320)
    spi.set("PC4", False)
    _command(spi, 0x2A, 0, 10, 0, 11)
    _command(spi, 0x2B, 1, 0x3F, 1, 0x3F)  # row 319
    _command(spi, 0x2C, 0xF8, 0x00, 0x00, 0x1F)
    assert fb.get_pixel(10, 319) == (255, 0, 0)
    assert fb.get_pixel(11, 319) == (0, 0, 255)
    assert fb.get_pixel(12, 319) == (0, 0, 0)

    # Deselected: flash traffic must not reach the panel.
    spi.set("PC4", True)
    written = fb.pixels_written
    spi.set("PB1", False)
    _command(spi, 0x2C, 0xFF, 0xFF)
    assert fb.pixels_written == written


@pytest.mark.parametrize("name, cs, reset", [("reader1", "PB10", "PB2"), ("reader2", "PA2", "PA3")])
def test_reader(spi, name, cs, reset):
    read_version = (0x37 << 1) | 0x80
    assert spi.xfer(SPI2, read_version, 0) == [0xFF, 0xFF]
    spi.set(cs, False)
    assert spi.t.pcd(name).selected
    assert spi.xfer(SPI2, read_version, 0)[1] == 0x92
    spi.set(cs, True)
    assert not spi.t.pcd(name).selected
    assert spi.xfer(SPI2, read_version, 0) == [0xFF, 0xFF]
    spi.set(reset, False)
    spi.set(cs, False)
    assert spi.xfer(SPI2, read_version, 0)[1] == 0x00  # powered down


@pytest.mark.parametrize("channel, value", [(12, 2389), (17, 1482)])
def test_adc(board, channel, value):
    board.write(ADC1 + 0x34, channel)  # SQR3
    board.write(ADC1 + 0x08, 1)  # ADON
    board.write(ADC1 + 0x08, 1 | 1 << 30)  # SWSTART
    assert board.read(ADC1 + 0x4C) == value


def test_usb_sense(board):
    board._field(GPIO["A"] + PUPDR, 9, 2)
    assert not board.level("PA9")
    board.t.set_pin("PA9", True)
    assert board.level("PA9")

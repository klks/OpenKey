# SPDX-License-Identifier: GPL-3.0-or-later
"""Device-model and panel behaviour the review found wrong.

SPI flash framing and command semantics, MFRC522 card state, 24Cxx block
addressing and page wrap, the LF tag's clock, and the panel pieces that
looked at the machine in ways that changed it.
"""

from __future__ import annotations

import logging
import os
from types import SimpleNamespace

import pytest

os.environ.setdefault("SDL_VIDEODRIVER", "dummy")

SPI1 = 0x4001_3000
GPIOA_ODR = 0x4001_080C
I2C1 = 0x4000_5400


def w(target, addr, value, size=4):
    target.machine.bus.write(target.system, addr, size, value)


def r(target, addr, size=4):
    return target.machine.bus.read(target.system, addr, size)


def spi_xfer(target, byte):
    w(target, SPI1 + 0x0C, byte)
    return r(target, SPI1 + 0x0C)


def flash_target(make_target, **flash):
    config = {"peripheral": "SPI1", "cs_pin": "PA4", "size": 0x10000, **flash}
    target = make_target(devices={"spi_flash": [config]})
    w(target, SPI1, (1 << 6) | (1 << 2))                  # SPE, master
    w(target, GPIOA_ODR, 1 << 4)                          # CS idle high
    return target, target.machine.devices.find_serial("SPI1")


def command(target, *out, reply=0):
    w(target, GPIOA_ODR, 0)                               # CS low
    got = [spi_xfer(target, b) for b in (*out, *([0] * reply))]
    w(target, GPIOA_ODR, 1 << 4)                          # CS high
    return got[len(out):]


class TestSpiFlash:
    def test_a_second_command_is_decoded(self, make_target):
        target, _ = flash_target(make_target, jedec_id=0xEF4016)
        assert command(target, 0x9F, reply=3) == [0xEF, 0x40, 0x16]
        assert command(target, 0x90, 0, 0, 0, reply=2) == [0xEF, 0x15], (
            "0x90 answers the DEVICE id (capacity - 1), not the JEDEC byte")

    def test_no_cs_pin_is_warned_about(self, make_target, caplog):
        with caplog.at_level(logging.WARNING):
            make_target(devices={"spi_flash": [{"peripheral": "SPI1", "size": 0x1000}]})
        assert any("frames its commands by chip select" in m for m in caplog.messages)

    def test_page_program_clears_wel(self, make_target):
        target, flash = flash_target(make_target)
        command(target, 0x06)
        command(target, 0x02, 0, 0, 0, 0x5A)
        assert command(target, 0x05, reply=1) == [0x00], "WEL survived a page program"
        assert flash.data[0] == 0x5A

    def test_erase_past_the_end_does_not_grow_the_image(self, make_target):
        target, flash = flash_target(make_target)
        command(target, 0x06)
        command(target, 0x20, 0x01, 0x00, 0x00)           # 0x10000 on a 64 KiB part
        assert len(flash.data) == 0x10000


class TestMfrc522Card:
    @pytest.fixture
    def pcd(self, make_target):
        target = make_target(devices={"mfrc522": [{
            "peripheral": "SPI2", "cs_pin": "PB10", "uid": "04a1b2c3",
            "keys_a": {1: "a0a1a2a3a4a5"}}]})
        return target.machine.devices.find_serial("SPI2")

    def test_snapshot_keeps_keys_blocks_and_auth(self, pcd):
        pcd.card.set_block(4, bytes(range(16)))
        pcd.card.authenticated_sector = 1
        state = pcd.snapshot_state()
        pcd.restore_state(state)
        assert pcd.card.keys_a == {1: bytes.fromhex("a0a1a2a3a4a5")}
        assert pcd.card.block(4) == bytes(range(16))
        assert pcd.card.authenticated_sector == 1

    def test_a_presented_card_has_the_boards_keys(self, pcd):
        pcd.present_card(bytes.fromhex("11223344"))
        assert pcd.card.keys_a == {1: bytes.fromhex("a0a1a2a3a4a5")}

    def test_removing_the_card_ends_its_authentication(self, pcd):
        pcd.card.authenticated_sector = 1
        pcd.regs[0x08] |= 0x08                            # MFCrypto1On
        pcd.remove_card()
        pcd.present_card()
        assert pcd.card.authenticated_sector is None
        assert not pcd.regs[0x08] & 0x08

    def test_fifo_alerts_and_overflow(self, pcd):
        sys = None
        assert pcd.read_register(0x07) & 0x03 == 0x01    # empty: LoAlert only
        pcd.write_register(sys, 0x09, 0x55)
        assert pcd.read_register(0x07) & 0x03 == 0x01, "one byte is not 'nearly full'"
        for _ in range(63):
            pcd.write_register(sys, 0x09, 0x55)
        assert pcd.read_register(0x07) & 0x02, "HiAlert when nearly full"
        pcd.write_register(sys, 0x09, 0x55)               # the 65th
        assert pcd.regs[0x06] & 0x10, "ErrorReg.BufferOvfl"


class TestEeprom:
    def _write(self, target, dev, word, data):
        w(target, I2C1, 1 | (1 << 8) | (1 << 10))
        r(target, I2C1 + 0x14)
        w(target, I2C1 + 0x10, dev << 1)
        r(target, I2C1 + 0x14)
        r(target, I2C1 + 0x18)
        for byte in (word, *data):
            w(target, I2C1 + 0x10, byte)
        w(target, I2C1, 1 | (1 << 9))

    def test_24c16_block_bits_come_from_the_device_address(self, make_target):
        target = make_target(devices={"i2c_eeprom": [{
            "peripheral": "I2C1", "address": 0x50, "size": 2048, "addr_bytes": 1}]})
        self._write(target, 0x53, 0x10, [0xAB])
        eeprom = target.machine.devices.find_serial("I2C1")
        assert eeprom.data[0x310] == 0xAB

    def test_a_page_write_wraps_within_its_page(self, make_target):
        target = make_target(devices={"i2c_eeprom": [{
            "peripheral": "I2C1", "address": 0x50, "size": 256, "addr_bytes": 1,
            "page_size": 8}]})
        self._write(target, 0x50, 0x06, [1, 2, 3, 4])
        eeprom = target.machine.devices.find_serial("I2C1")
        assert list(eeprom.data[0x00:0x08]) == [3, 4, 255, 255, 255, 255, 1, 2]


def test_lf_downlink_tick_follows_hclk():
    from stm32emu.devices.lf125 import Lf125

    cfg = SimpleNamespace(fmt="em4100", pin="PB5", tag_id="0x0102030405", present=True,
                          half_bit_cycles=0, name="LF", carrier_khz=125.0,
                          bandwidth_pct=8.0, bit_rate_div=64)
    bus = SimpleNamespace(add_read_callback=lambda *a, **k: None)
    assert Lf125(cfg, bus, 84_000_000).TICK_CYCLES == 42
    assert Lf125(cfg, bus, 168_000_000).TICK_CYCLES == 84


class TestPanel:
    def test_sid_format_is_not_em4100(self):
        from stm32emu.devices.lf125 import Lf125
        from stm32emu.gui import Gui

        cfg = SimpleNamespace(fmt="em4100", pin="PB5", tag_id="0x0102030405", present=True,
                              half_bit_cycles=0, name="LF", carrier_khz=125.0,
                              bandwidth_pct=8.0, bit_rate_div=64)
        tag = Lf125(cfg, SimpleNamespace(add_read_callback=lambda *a, **k: None), 84_000_000)
        Gui._select_lf_format(SimpleNamespace(_lf_choice={}), tag, "SID64")
        assert tag._segments, "a SID card built an EM4100 half-bit stream"

    def test_close_takes_the_console_spies_off(self, make_target):
        pytest.importorskip("pygame")
        from stm32emu.gui import attach_gui

        target = make_target(mcu="stm32f401rc", framebuffers=[
            {"name": "LCD", "width": 32, "height": 24, "mode": "rgb565"}])
        target.reset()
        usart = target.peripheral("USART1")
        gui = attach_gui(target.emulator, target.framebuffers)
        assert usart.spies
        gui.close()
        assert usart.spies == []

    def test_two_windowed_framebuffers_share_the_display(self, make_target):
        pytest.importorskip("pygame")
        target = make_target(framebuffers=[
            {"name": "A", "width": 40, "height": 30, "window": True},
            {"name": "B", "width": 80, "height": 60, "window": True, "window_scale": 2}])
        fbs = target.framebuffers
        fbs.open_windows()
        try:
            a, b = fbs.get("A"), fbs.get("B")
            assert a._window is b._window
            assert a._origin == (0, 0) and b._origin == (40 + fbs.WINDOW_GAP, 0)
            fbs._set_touch((b._origin[0] + 5, 5), True)
            assert b.touch == (10, 10) and a.touch is None
        finally:
            fbs.finish()

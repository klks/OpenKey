# SPDX-License-Identifier: GPL-3.0-or-later
"""External devices and framebuffers."""

from __future__ import annotations

import pytest

from stm32emu.config import (
    DisplayConfig,
    DisplayReply,
    FramebufferConfig,
    PathResolver,
    SpiFlashConfig,
)
from stm32emu.devices.display import DisplayCore, FsmcDisplay, SpiDisplay


class _GpioStub:
    """Just enough GPIO bus for SpiDisplay to register its D/C callback."""

    def add_write_callback(self, port, pin, fn):
        self.callback = (port, pin, fn)
from stm32emu.devices.spi_flash import SpiFlash
from stm32emu.framebuffer import Framebuffer, FramebufferSet, rgb565_to_rgb888


def clock(device, values, sys=None):
    """Clock a list of bytes through a serial device, returning the responses."""
    return [device.xfer(sys, v) for v in values]


class TestSpiFlash:
    @pytest.fixture
    def flash(self, tmp_path):
        config = SpiFlashConfig(peripheral="SPI1", jedec_id=0xEF4016, size=0x10000)
        device = SpiFlash(config, PathResolver(tmp_path))
        device.chip_select(None, True)
        return device

    def test_jedec_id(self, flash):
        assert clock(flash, [0x9F, 0, 0, 0])[1:] == [0xEF, 0x40, 0x16]

    def test_read_returns_stored_data(self, flash):
        flash.data[0x1234:0x1238] = b"\xde\xad\xbe\xef"
        # READ, 3 address bytes, then the stream.
        result = clock(flash, [0x03, 0x00, 0x12, 0x34, 0, 0, 0, 0])
        assert result[4:] == [0xDE, 0xAD, 0xBE, 0xEF]

    def test_fast_read_consumes_a_dummy_byte(self, flash):
        flash.data[0x10:0x13] = b"\x01\x02\x03"
        result = clock(flash, [0x0B, 0x00, 0x00, 0x10, 0xFF, 0, 0, 0])
        assert result[5:] == [0x01, 0x02, 0x03]

    def test_page_program_requires_write_enable(self, flash):
        clock(flash, [0x02, 0x00, 0x00, 0x00, 0xAA])
        assert flash.data[0] == 0xFF, "programming without WREN must be ignored"

        flash.chip_select(None, False)
        flash.chip_select(None, True)
        clock(flash, [0x06])                     # WREN
        flash.chip_select(None, False)
        flash.chip_select(None, True)
        clock(flash, [0x02, 0x00, 0x00, 0x00, 0xAA])
        assert flash.data[0] == 0xAA

    def test_programming_can_only_clear_bits(self, flash):
        flash.write_enabled = True
        flash.data[0] = 0xF0
        clock(flash, [0x02, 0x00, 0x00, 0x00, 0x3C])
        assert flash.data[0] == 0xF0 & 0x3C, "NOR flash programming ANDs bits"

    def test_sector_erase(self, flash):
        flash.data[0x0000:0x3000] = b"\x00" * 0x3000
        flash.write_enabled = True
        clock(flash, [0x20, 0x00, 0x10, 0x00])       # erase the 4K sector at 0x1000
        assert flash.data[0x1000:0x2000] == b"\xff" * 0x1000
        assert flash.data[0x0FFF] == 0x00, "sector below is untouched"
        assert flash.data[0x2000] == 0x00, "sector above is untouched"

    def test_status_register_never_busy(self, flash):
        result = clock(flash, [0x05, 0x00])
        assert result[1] & 1 == 0, "WIP must be clear"

    def test_chip_select_resets_the_state_machine(self, flash):
        clock(flash, [0x03, 0x00, 0x00])         # partway through an address
        flash.chip_select(None, False)
        flash.chip_select(None, True)
        assert clock(flash, [0x9F, 0, 0, 0])[1:] == [0xEF, 0x40, 0x16]

    def test_reads_wrap_at_the_end_of_the_device(self, flash):
        flash.data[0] = 0x42
        result = clock(flash, [0x03, 0x00, 0xFF, 0xFF, 0, 0])
        assert result[5] == 0x42

    def test_image_file_is_loaded(self, tmp_path):
        image = tmp_path / "flash.bin"
        image.write_bytes(b"HELLO" + b"\xff" * 100)
        device = SpiFlash(
            SpiFlashConfig(peripheral="SPI1", size=0x1000, file="flash.bin"),
            PathResolver(tmp_path),
        )
        assert bytes(device.data[:5]) == b"HELLO"

    def test_writeback_persists_changes(self, tmp_path):
        image = tmp_path / "flash.bin"
        image.write_bytes(b"\xff" * 0x100)
        device = SpiFlash(
            SpiFlashConfig(peripheral="SPI1", size=0x100, file="flash.bin", writeback=True),
            PathResolver(tmp_path),
        )
        device.chip_select(None, True)
        device.write_enabled = True
        clock(device, [0x02, 0x00, 0x00, 0x00, 0x55])
        device.finish(None)
        assert image.read_bytes()[0] == 0x55


class TestI2cEeprom:
    def test_read_after_write_through_the_harness(self, make_target):
        target = make_target(
            devices={
                "i2c_eeprom": [
                    {"peripheral": "I2C1", "address": 0x50, "size": 0x100, "addr_bytes": 1}
                ]
            },
            source="b .",
        )
        eeprom = target.machine.devices.find_serial("I2C1")
        eeprom.data[0x20] = 0x77

        eeprom.chip_select(None, True)
        eeprom.xfer(None, (0x50 << 1) | 0)      # address, write
        eeprom.xfer(None, 0x20)                 # pointer
        eeprom.chip_select(None, False)
        eeprom.chip_select(None, True)
        eeprom.xfer(None, (0x50 << 1) | 1)      # address, read
        assert eeprom.xfer(None, 0xFF) == 0x77

    def test_wrong_address_is_ignored(self, tmp_path):
        from stm32emu.config import I2cEepromConfig
        from stm32emu.devices.i2c_eeprom import I2cEeprom

        eeprom = I2cEeprom(
            I2cEepromConfig(peripheral="I2C1", address=0x50, size=0x100),
            PathResolver(tmp_path),
        )
        eeprom.chip_select(None, True)
        eeprom.xfer(None, (0x51 << 1) | 0)
        assert not eeprom.addressed


class TestFramebuffer:
    def test_rgb565_conversion_spans_full_range(self):
        assert rgb565_to_rgb888(0x0000) == (0, 0, 0)
        assert rgb565_to_rgb888(0xFFFF) == (255, 255, 255)
        assert rgb565_to_rgb888(0xF800) == (255, 0, 0)
        assert rgb565_to_rgb888(0x07E0) == (0, 255, 0)
        assert rgb565_to_rgb888(0x001F) == (0, 0, 255)

    def test_set_pixel_and_bounds(self, tmp_path):
        fb = Framebuffer(FramebufferConfig(name="fb", width=4, height=4), tmp_path)
        fb.set_pixel(1, 2, 10, 20, 30)
        offset = (2 * 4 + 1) * 3
        assert bytes(fb.data[offset : offset + 3]) == bytes((10, 20, 30))
        fb.set_pixel(99, 99, 1, 2, 3)          # out of bounds: ignored
        assert fb.pixels_written == 1

    def test_png_path_may_be_a_string(self, tmp_path):
        """`save_png` is the one framebuffer method a script calls directly,
        and passing a plain string is the obvious thing to do. It used to
        fail three frames down with an AttributeError on `Path.parent`,
        which reads like an emulator bug rather than a bad call."""
        fb = Framebuffer(FramebufferConfig(name="fb", width=4, height=4), tmp_path)
        fb.fill(1, 2, 3)
        out = fb.save_png(str(tmp_path / "sub" / "shot.png"))
        assert out.is_file()

    def test_png_is_written(self, tmp_path):
        fb = Framebuffer(
            FramebufferConfig(name="fb", width=8, height=8, image="out.png"), tmp_path
        )
        fb.fill(255, 0, 0)
        path = fb.save_png()
        assert path.is_file()
        from PIL import Image

        with Image.open(path) as image:
            assert image.size == (8, 8)
            assert image.getpixel((0, 0)) == (255, 0, 0)

    def test_require_reports_unknown_names(self, tmp_path):
        fbs = FramebufferSet([FramebufferConfig(name="lcd", width=2, height=2)], tmp_path)
        assert fbs.require("lcd") is not None
        with pytest.raises(KeyError, match="unknown framebuffer"):
            fbs.require("nope")


class TestDisplay:
    @pytest.fixture
    def display(self, tmp_path):
        fb = Framebuffer(FramebufferConfig(name="tft", width=16, height=8), tmp_path)
        config = DisplayConfig(
            peripheral="FSMC.BANK1",
            framebuffer="tft",
            cmd_addr_bit=0x2000,
            replies=[DisplayReply(cmd=0xD3, data=b"\x00\x00\x93\x41")],
        )
        return FsmcDisplay(config, fb), fb

    def test_ramwr_fills_the_window(self, display):
        device, fb = display
        # CASET 0..3, PASET 0..1, then RAMWR of 8 red pixels. Window bounds are
        # 16-bit values sent as four separate byte-wide parameter writes.
        device.write(None, 0x0000, 0x2A, 2)
        for value in (0x00, 0x00, 0x00, 0x03):
            device.write(None, 0x2000, value, 2)
        device.write(None, 0x0000, 0x2B, 2)
        for value in (0x00, 0x00, 0x00, 0x01):
            device.write(None, 0x2000, value, 2)
        device.write(None, 0x0000, 0x2C, 2)
        for _ in range(8):
            device.write(None, 0x2000, 0xF800, 2)   # red

        assert fb.pixels_written == 8
        assert bytes(fb.data[0:3]) == bytes((255, 0, 0))
        # Pixel (4,0) is outside the 0..3 column window and must be untouched.
        assert bytes(fb.data[4 * 3 : 4 * 3 + 3]) == bytes((0, 0, 0))

    def test_configured_reply_is_returned(self, display):
        device, _ = display
        device.write(None, 0x0000, 0xD3, 2)
        assert [device.read(None, 0x2000) for _ in range(4)] == [0x00, 0x00, 0x93, 0x41]

    def test_command_vs_data_is_selected_by_the_address_bit(self, display):
        device, _ = display
        device.write(None, 0x0000, 0x36, 2)       # MADCTL command
        assert device.core.command == 0x36
        device.write(None, 0x2000, 0x20, 2)       # data: landscape
        assert device.core.madctl & 0x20

    # -- RAMRD (0x2E), the read direction -----------------------------------
    #
    # The oracles here are the ILI9341 datasheet, not this project: 0x2E is the
    # memory read, it answers 18-bit 6-6-6 with each component in D[7:2], and
    # one dummy byte precedes the first pixel byte on the 4-line serial
    # interface. See the module docstring in devices/display.py for where each
    # fact comes from and for the independent corroboration of the dummy count.

    @staticmethod
    def _core(tmp_path, w=4, h=4, **kw):
        fb = Framebuffer(FramebufferConfig(name="tft", width=w, height=h), tmp_path)
        core = DisplayCore(
            DisplayConfig(peripheral="SPI1", framebuffer="tft", **kw), fb)
        return core, fb

    @staticmethod
    def _window(core, x0, x1, y0, y1):
        core.on_command(0x2A)
        for v in (x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF):
            core.on_data(v, 8)
        core.on_command(0x2B)
        for v in (y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF):
            core.on_data(v, 8)

    @staticmethod
    def _write565(core, values):
        core.on_command(0x2C)
        for v in values:
            core.on_data((v >> 8) & 0xFF, 8)
            core.on_data(v & 0xFF, 8)

    @staticmethod
    def _read_bytes(core, n):
        """Clock `n` bytes out of the panel the way a full-duplex master does."""
        out = []
        for _ in range(n):
            core.on_data(0xFF, 8)          # the master's dummy MOSI byte
            out.append(core.next_reply())
        return out

    def test_ramrd_answers_one_dummy_byte_then_three_bytes_a_pixel(self, tmp_path):
        core, _ = self._core(tmp_path)
        self._window(core, 0, 0, 0, 0)
        self._write565(core, [0xF800])                     # pure red
        self._window(core, 0, 0, 0, 0)
        core.on_command(0x2E)
        got = self._read_bytes(core, 4)
        assert got[0] == 0x00                              # the dummy byte
        # 5-bit 0x1F red -> RGB888 0xFF -> six bits left-aligned -> 0xFC.
        assert got[1:] == [0xFC, 0x00, 0x00]
        assert core.pixels_read == 1

    def test_ramrd_round_trips_every_565_value_it_was_given(self, tmp_path):
        """The re-pack the datasheet forces, checked end to end.

        A host recovers RGB565 by keeping the TOP 5/6/5 bits of the three
        returned bytes. That is exact whatever the controller does with the
        spare low bit when it expands a 5-6-5 write into 18-bit frame memory,
        which is the one thing the datasheets disagree about.
        """
        core, _ = self._core(tmp_path)
        values = [0x0000, 0xFFFF, 0xF800, 0x07E0, 0x001F, 0x1234, 0xABCD,
                  0x5A5A, 0x8410, 0x7BEF, 0x0821, 0xFFE0, 0x07FF, 0xF81F,
                  0x39C7, 0xC618]
        self._window(core, 0, 3, 0, 3)
        self._write565(core, values)
        self._window(core, 0, 3, 0, 3)
        core.on_command(0x2E)
        raw = self._read_bytes(core, 1 + 3 * len(values))[1:]
        back = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3)
                for i in range(0, len(raw), 3)]
        assert back == values
        assert core.pixels_read == len(values)

    def test_ramrd_walks_the_window_and_wraps_like_ramwr(self, tmp_path):
        core, _ = self._core(tmp_path, w=8, h=8)
        # A 2x2 window in the middle, so a wrong wrap lands on a pixel that was
        # never written and the values disagree rather than merely shifting.
        self._window(core, 2, 3, 5, 6)
        self._write565(core, [0xF800, 0x07E0, 0x001F, 0xFFE0])
        self._window(core, 2, 3, 5, 6)
        core.on_command(0x2E)
        raw = self._read_bytes(core, 1 + 3 * 6)[1:]        # two pixels past the end
        back = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3)
                for i in range(0, len(raw), 3)]
        assert back == [0xF800, 0x07E0, 0x001F, 0xFFE0, 0xF800, 0x07E0]

    def test_a_masters_dummy_writes_are_not_command_parameters(self, tmp_path):
        """Full duplex means the master clocks bytes OUT while reading in.

        If those landed in `params` the fifth of them would re-arm whatever
        command was current, and a capture would quietly re-window itself.
        """
        core, _ = self._core(tmp_path)
        self._window(core, 1, 2, 1, 2)
        core.on_command(0x2E)
        self._read_bytes(core, 32)
        assert (core.x0, core.x1, core.y0, core.y1) == (1, 2, 1, 2)
        assert core.params == []

    def test_ramrd_reads_through_the_same_madctl_transform_as_ramwr(self, tmp_path):
        core, fb = self._core(tmp_path, w=4, h=4)
        core.on_command(0x36)
        core.on_data(0x20, 8)                              # MV: transpose
        self._window(core, 0, 1, 2, 2)
        self._write565(core, [0xF800, 0x07E0])
        # The pixels landed transposed on the glass...
        assert fb.get_pixel(2, 0)[:1] == (255,)
        # ...and RAMRD of the same frame-memory window must find them again.
        self._window(core, 0, 1, 2, 2)
        core.on_command(0x2E)
        raw = self._read_bytes(core, 1 + 6)[1:]
        back = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3)
                for i in range(0, len(raw), 3)]
        assert back == [0xF800, 0x07E0]

    def test_a_panel_that_does_not_drive_read_data_answers_a_constant(self, tmp_path):
        """`read_supported: false` -- several ST7789 wirings have no SDO.

        It answers 0xFF for every byte on purpose: varying garbage would
        re-pack into a plausible picture, and the point of modelling this at
        all is that such a capture must be obviously wrong.
        """
        core, _ = self._core(tmp_path, read_supported=False)
        self._window(core, 0, 3, 0, 3)
        self._write565(core, [0xF800] * 16)
        self._window(core, 0, 3, 0, 3)
        core.on_command(0x2E)
        assert self._read_bytes(core, 16) == [0xFF] * 16
        assert core.pixels_read == 0

    def test_the_dummy_byte_count_is_configurable(self, tmp_path):
        core, _ = self._core(tmp_path, read_dummy_bytes=3)
        self._window(core, 0, 0, 0, 0)
        self._write565(core, [0x001F])
        self._window(core, 0, 0, 0, 0)
        core.on_command(0x2E)
        assert self._read_bytes(core, 6) == [0, 0, 0, 0x00, 0x00, 0xFC]

    def test_the_command_byte_does_not_answer_itself_over_spi(self, tmp_path):
        """Full duplex is not the same as answering instantly.

        A controller is still RECEIVING the command during that byte; the
        dummy clock and the first data byte both follow it. Answering on the
        command byte ate the dummy of a RAMRD, which shifted every pixel by
        one byte - and the resulting capture still compared byte-identical
        across a solid background, so only a whole-screen checksum saw it.
        """
        fb = Framebuffer(FramebufferConfig(name="tft", width=4, height=4), tmp_path)
        gpio = _GpioStub()
        dev = SpiDisplay(
            DisplayConfig(peripheral="SPI1", framebuffer="tft", dc_pin="PB0"),
            fb, gpio)
        # Paint one red pixel through the same front-end.
        dev._on_dc(None, False)
        dev.xfer(None, 0x2C)
        dev._on_dc(None, True)
        dev.xfer(None, 0xF8)
        dev.xfer(None, 0x00)

        dev._on_dc(None, False)
        assert dev.xfer(None, 0x2E) == 0x00      # the command answers nothing
        dev._on_dc(None, True)
        assert dev.xfer(None, 0xFF) == 0x00      # THEN the dummy byte
        assert [dev.xfer(None, 0xFF) for _ in range(3)] == [0xFC, 0x00, 0x00]
        assert dev.core.pixels_read == 1

    def test_a_whole_burst_fetches_exactly_the_pixels_asked_for(self, tmp_path):
        """A COUNT, because an off-by-one here is invisible on flat colour."""
        core, _ = self._core(tmp_path, w=8, h=8)
        self._window(core, 0, 7, 3, 3)
        core.on_command(0x2E)
        self._read_bytes(core, 1 + 3 * 8)
        assert core.pixels_read == 8

    def test_a_later_command_ends_the_read(self, tmp_path):
        core, _ = self._core(tmp_path)
        self._window(core, 0, 3, 0, 3)
        core.on_command(0x2E)
        self._read_bytes(core, 4)
        core.on_command(0x00)                              # NOP
        assert core.reading_pixels is False
        before = core.pixels_read
        assert self._read_bytes(core, 4) == [0, 0, 0, 0]
        assert core.pixels_read == before

    def test_eight_bit_bus_packs_two_writes_per_pixel(self, tmp_path):
        fb = Framebuffer(FramebufferConfig(name="tft", width=4, height=4), tmp_path)
        core = DisplayCore(DisplayConfig(peripheral="SPI1", framebuffer="tft"), fb)
        core.x0, core.x1, core.y0, core.y1 = 0, 3, 0, 3
        core.on_command(0x2C)
        core.on_data(0xF8, 8)
        core.on_data(0x00, 8)
        assert fb.pixels_written == 1
        assert bytes(fb.data[0:3]) == bytes((255, 0, 0))


class TestTouchscreen:
    @pytest.fixture
    def target(self, make_target):
        return make_target(
            framebuffers=[{"name": "tft", "width": 320, "height": 240}],
            devices={
                "touchscreen": [
                    {"peripheral": "SPI2", "framebuffer": "tft", "irq_pin": "PC4"}
                ]
            },
            source="b .",
        )

    def test_untouched_panel_holds_penirq_high(self, target):
        ts = target.machine.devices.find_serial("SPI2")
        ts.poll(target.system)
        assert target.pin("PC4") is True, "PENIRQ idles high"

    def test_touch_drives_penirq_low_and_reports_position(self, target):
        fb = target.framebuffer("tft")
        ts = target.machine.devices.find_serial("SPI2")

        fb.touch = (160, 120)                   # centre of the panel
        ts.poll(target.system)
        assert target.pin("PC4") is False, "PENIRQ asserts while touched"

        # Control byte 0xD0 = start, channel 101 (X), 12-bit.
        ts.xfer(target.system, 0xD0)
        hi, lo = ts.xfer(target.system, 0), ts.xfer(target.system, 0)
        x = ((hi << 8) | lo) >> 3
        assert 1900 < x < 2200, f"centre touch should read mid-scale, got {x}"

        ts.xfer(target.system, 0x90)            # channel 001 = Y
        hi, lo = ts.xfer(target.system, 0), ts.xfer(target.system, 0)
        y = ((hi << 8) | lo) >> 3
        assert 1900 < y < 2200

    def test_overlapped_control_byte_keeps_the_low_result_byte(self, target):
        """XPT2046 "15-clock" reads send the next control byte during the
        previous result's low byte; restarting the conversion used to throw
        that byte away and return 0x00 in its place."""
        fb = target.framebuffer("tft")
        ts = target.machine.devices.find_serial("SPI2")
        fb.touch = (160, 120)
        ts.xfer(target.system, 0xD0)
        hi = ts.xfer(target.system, 0)
        lo_overlapped = ts.xfer(target.system, 0xD0)      # next control byte
        ts.xfer(target.system, 0)
        lo_plain = ts.xfer(target.system, 0)
        assert lo_overlapped == lo_plain
        assert (((hi << 8) | lo_overlapped) >> 3) & 0x1F, "low bits were lost"

    def test_release_restores_penirq(self, target):
        fb = target.framebuffer("tft")
        ts = target.machine.devices.find_serial("SPI2")
        fb.touch = (10, 10)
        ts.poll(target.system)
        fb.touch = None
        ts.poll(target.system)
        assert target.pin("PC4") is True

    def test_axis_flipping(self, make_target):
        target = make_target(
            framebuffers=[{"name": "tft", "width": 320, "height": 240}],
            devices={
                "touchscreen": [
                    {"peripheral": "SPI2", "framebuffer": "tft", "flip_x": True}
                ]
            },
            source="b .",
        )
        fb = target.framebuffer("tft")
        ts = target.machine.devices.find_serial("SPI2")
        fb.touch = (0, 0)
        ts.xfer(target.system, 0xD0)
        hi, lo = ts.xfer(target.system, 0), ts.xfer(target.system, 0)
        assert (((hi << 8) | lo) >> 3) > 4000, "flipped x=0 should read full scale"


class TestUsartProbe:
    def test_output_is_captured_and_logged_per_line(self, make_target, caplog):
        target = make_target(
            devices={"usart_probe": [{"peripheral": "USART1"}]}, source="b ."
        )
        probe = target.machine.devices.find_serial("USART1")
        import logging

        with caplog.at_level(logging.INFO):
            for byte in b"hello\r\nworld\n":
                probe.xfer(target.system, byte)
        assert target.usart_output("USART1") == b"hello\r\nworld\n"
        messages = [r.getMessage() for r in caplog.records]
        assert any("hello" in m for m in messages)
        assert any("world" in m for m in messages)

    def test_output_file(self, make_target, tmp_path):
        target = make_target(
            devices={"usart_probe": [{"peripheral": "USART1", "file": str(tmp_path / "uart.log")}]},
            source="b .",
        )
        probe = target.machine.devices.find_serial("USART1")
        for byte in b"logged":
            probe.xfer(target.system, byte)
        probe.finish(target.system)
        assert (tmp_path / "uart.log").read_bytes() == b"logged"


class TestMadctl:
    """MADCTL changes how frame memory is scanned onto the glass, not where
    the drawing window is."""

    def _core(self, tmp_path, madctl: int, w: int = 4, h: int = 4):
        fb = Framebuffer(FramebufferConfig(name="tft", width=w, height=h), tmp_path)
        core = DisplayCore(DisplayConfig(peripheral="SPI1", framebuffer="tft"), fb)
        core.madctl = madctl
        core.x0, core.x1, core.y0, core.y1 = 0, w - 1, 0, h - 1
        return core, fb

    def _first_pixel(self, core, fb):
        """Write one red pixel at memory origin; report where it landed."""
        core.on_command(0x2C)
        core.on_data(0xF800, 16)
        for y in range(fb.height):
            for x in range(fb.width):
                o = (y * fb.width + x) * 3
                if bytes(fb.data[o:o + 3]) != b"\x00\x00\x00":
                    return (x, y)
        return None

    def test_no_transform(self, tmp_path):
        core, fb = self._core(tmp_path, 0x00)
        assert self._first_pixel(core, fb) == (0, 0)

    def test_my_mirrors_vertically(self, tmp_path):
        """0x88 has MY set; ignoring it renders the screen upside down."""
        core, fb = self._core(tmp_path, 0x88)
        assert self._first_pixel(core, fb) == (0, fb.height - 1)

    def test_mx_mirrors_horizontally(self, tmp_path):
        core, fb = self._core(tmp_path, 0x40)
        assert self._first_pixel(core, fb) == (fb.width - 1, 0)

    def test_mx_and_my_together(self, tmp_path):
        core, fb = self._core(tmp_path, 0xC0)
        assert self._first_pixel(core, fb) == (fb.width - 1, fb.height - 1)

    def test_mv_transposes(self, tmp_path):
        core, fb = self._core(tmp_path, 0x20)
        core.on_command(0x2C)
        core.on_data(0xF800, 16)      # memory (0,0)
        core.on_data(0x07E0, 16)      # memory (1,0) -> transposed to (0,1)
        def at(x, y):
            o = (y * fb.width + x) * 3
            return bytes(fb.data[o:o + 3])
        assert at(0, 0) == bytes((255, 0, 0))
        assert at(0, 1) == bytes((0, 255, 0)), "second pixel went down, not across"

    def test_bgr_bit_does_not_swap_colours(self, tmp_path):
        """MADCTL's BGR bit describes the panel's own wiring; firmware sets it
        to match its hardware, so the data still lands as written. Swapping
        here would double-correct and turn blue into orange."""
        core, fb = self._core(tmp_path, 0x08)
        core.on_command(0x2C)
        core.on_data(0x001F, 16)      # pure blue in RGB565
        assert bytes(fb.data[0:3]) == bytes((0, 0, 255))


class TestFsmcChipSelects:
    """Bank 1 has four chip-select pins, and boards use more than one.

    NE1..NE4 sit 64 MB apart, and the old routing masked with 0xF0000000 --
    so every chip select landed on whatever single device was attached to
    bank 1, which looks correct only while nothing else is attached.

    `FSMC.BANK1` stays a catch-all for the whole bank so existing board files
    keep working. Naming a chip select is how a board says what its hardware
    is, and the only way to hang two devices off one controller.
    """

    NE1 = 0x6000_0000
    NE4 = 0x6C00_0000
    RAMWR = 0x2C

    def _target(self, make_target, *displays):
        return make_target(
            mcu="stm32f407vg",
            source="b .",
            framebuffers=[{"name": f"fb{i}", "width": 16, "height": 8,
                           "mode": "rgb565"} for i in range(len(displays))],
            devices={"display": [
                {"peripheral": p, "framebuffer": f"fb{i}", "cmd_addr_bit": 0x2000}
                for i, p in enumerate(displays)
            ]},
        )

    def _display(self, target, peripheral):
        return target.machine.devices.find_mem(peripheral)

    def test_a_device_on_ne4_receives_ne4_traffic(self, make_target):
        target = self._target(make_target, "FSMC.NE4")
        device = self._display(target, "FSMC.NE4")
        target.write_u32(self.NE4, self.RAMWR)
        assert device.core.command == self.RAMWR, "the write never arrived"

    def test_the_command_bit_is_read_from_the_chip_select_offset(self, make_target):
        """A device on NE4 sees offset 0 at 0x6C000000. Measuring from the
        bank base instead would leave 0x0C000000 in the offset, so every
        address-derived field -- `cmd_addr_bit` included -- reads the wrong
        bits."""
        target = self._target(make_target, "FSMC.NE4")
        device = self._display(target, "FSMC.NE4")
        target.write_u32(self.NE4, self.RAMWR)          # command half
        assert device.core.writing_pixels, "RAMWR was not seen as a command"
        target.write_u32(self.NE4 + 0x2000, 0xF800)     # data half
        assert device.core.fb.pixels_written == 1, "the pixel was not written"

    def test_ne4_traffic_does_not_reach_a_device_on_ne1(self, make_target):
        """The bug, stated directly."""
        target = self._target(make_target, "FSMC.NE1")
        device = self._display(target, "FSMC.NE1")
        device.core.command = 0
        target.write_u32(self.NE4, self.RAMWR)
        assert device.core.command == 0, (
            "a write to chip select 4 reached the device on chip select 1"
        )

    def test_bank1_still_catches_every_chip_select(self, make_target):
        """Existing board files say BANK1 and must keep working."""
        target = self._target(make_target, "FSMC.BANK1")
        device = self._display(target, "FSMC.BANK1")
        for addr in (self.NE1, 0x6400_0000, 0x6800_0000, self.NE4):
            device.core.command = 0
            target.write_u32(addr, self.RAMWR)
            assert device.core.command == self.RAMWR, f"0x{addr:08x} was dropped"

    def test_a_named_chip_select_wins_over_the_catch_all(self, make_target):
        """With both declared, NE4 traffic goes to the NE4 device -- otherwise
        naming one would be indistinguishable from not naming it."""
        target = self._target(make_target, "FSMC.BANK1", "FSMC.NE4")
        catch_all = self._display(target, "FSMC.BANK1")
        on_ne4 = self._display(target, "FSMC.NE4")
        catch_all.core.command = on_ne4.core.command = 0

        target.write_u32(self.NE4, self.RAMWR)
        assert on_ne4.core.command == self.RAMWR
        assert catch_all.core.command == 0, "the catch-all stole NE4's traffic"

        target.write_u32(self.NE1, self.RAMWR)
        assert catch_all.core.command == self.RAMWR, "NE1 should reach the catch-all"
def test_reset_reaches_ATTACHED_DEVICES_and_not_only_peripherals(make_target):
    """`ExtDevice.reset` is documented as "called once before execution
    starts", and once nothing called it: `Emulator.reset` walked
    the peripheral bus only, so every device's reset was dead code.

    Only one device implemented it and it merely zeroed a counter, so nothing
    was visibly wrong - which is exactly why it went unnoticed.  The cost is
    that the base class advertises a lifecycle hook a device author cannot
    rely on, and this test is what makes it reliable.
    """
    from stm32emu.devices.base import ExtDevice

    class Probe(ExtDevice):
        def __init__(self):
            self.resets = 0
            self.saw_peripherals = None

        def reset(self, sys):
            self.resets += 1
            # Devices are reset AFTER peripherals, so peripheral state is
            # already valid here - a device may read a timer's ARR or a GPIO
            # level from inside its own reset.
            self.saw_peripherals = sys.peripherals is not None

    target = make_target()
    probe = Probe()
    target.machine.devices.add(probe)

    target.reset()
    assert probe.resets == 1, "ExtDevice.reset was never called"
    assert probe.saw_peripherals is True

    target.reset()
    assert probe.resets == 2, "reset is once PER reset, not once ever"
def test_every_device_reset_matches_the_hook_signature():
    """A device whose reset() takes the wrong arguments breaks the RESET of
    any board it is on, and nothing else.

    Found the hard way: BusSpy defined `reset(self)` while the hook passes
    `(self, sys)`, so wiring up the device-reset fan-out produced
    "BusSpy.reset() takes 1 positional argument but 2 were given" across
    sixteen firmware tests - a signature error only a full board run reached.

    *** IT SCANS THE DEVICE MODULES, NOT ExtDevice's SUBCLASSES, AND THE FIRST
    VERSION OF THIS TEST GOT THAT WRONG. ***  `BusSpy` is a PLAIN CLASS - it is
    added to the DeviceRegistry and reset with everything else, but it does not
    inherit ExtDevice at all, so a subclass walk found only Lf125 and the test
    passed with the broken signature still in place.  The registry is
    duck-typed; a check over it has to be too.
    """
    import importlib
    import inspect
    import pkgutil

    import stm32emu.devices as devpkg

    seen = []
    for mod in pkgutil.iter_modules(devpkg.__path__):
        module = importlib.import_module(f"stm32emu.devices.{mod.name}")
        for name, obj in vars(module).items():
            if not inspect.isclass(obj) or obj.__module__ != module.__name__:
                continue
            fn = obj.__dict__.get("reset")
            if fn is None or not callable(fn):
                continue
            params = list(inspect.signature(fn).parameters)
            seen.append(f"{name}.reset{tuple(params)}")
            assert len(params) >= 2, (
                f"{name}.reset{tuple(params)} cannot be called as the device "
                f"hook, which passes (self, sys)"
            )
    assert len(seen) >= 2, (
        f"only {len(seen)} device reset(s) found ({seen}) - the scan is "
        f"watching almost nothing, which reads the same as a pass"
    )

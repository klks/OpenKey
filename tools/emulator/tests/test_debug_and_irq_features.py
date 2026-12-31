# SPDX-License-Identifier: GPL-3.0-or-later
"""GDB's view of the FPU, HASH/CRYP interrupts, and display pixel formats."""

from __future__ import annotations

import logging
import socket
import threading
import xml.etree.ElementTree as ET

import pytest
from test_gdb import Client, serve_one
from unicorn import arm_const as ac

from stm32emu.gdbserver import GdbServer
from stm32emu.peripherals.core import EXC_IRQ0


@pytest.fixture
def port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _session(target, port):
    server = GdbServer(target.emulator, port)
    box = {}
    thread = threading.Thread(target=lambda: box.setdefault("c", Client(port)))
    thread.start()
    server.wait_for_connection()
    thread.join()
    return server, box["c"]


class TestGdbFpu:
    def test_an_m4f_describes_and_serves_the_vfp_registers(self, make_target, port):
        target = make_target(mcu="stm32f407vg")
        target.reset()
        target.uc.reg_write(ac.UC_ARM_REG_D1, 0x1122_3344_5566_7788)
        target.uc.reg_write(ac.UC_ARM_REG_FPSCR, 0x0300_0000)
        server, client = _session(target, port)
        try:
            client.send("qXfer:features:read:target.xml:0,4000")
            serve_one(server)
            doc = ET.fromstring(client.recv_packet()[1:])
            features = {f.get("name") for f in doc.iter("feature")}
            assert "org.gnu.gdb.arm.vfp" in features
            client.send(f"p{17 + 1:x}")                  # d1
            serve_one(server)
            assert client.recv_packet() == "8877665544332211"
            client.send(f"p{17 + 16:x}")                 # fpscr
            serve_one(server)
            assert client.recv_packet() == "00000003"
            client.send("g")
            serve_one(server)
            assert len(client.recv_packet()) == 2 * (17 * 4 + 16 * 8 + 4)
            client.send(f"P{17:x}=efcdab8967452301")     # write d0
            serve_one(server)
            assert client.recv_packet() == "OK"
            assert target.uc.reg_read(ac.UC_ARM_REG_D0) == 0x0123_4567_89AB_CDEF
        finally:
            client.close()
            server.close()

    def test_an_m3_has_no_vfp_feature(self, make_target, port):
        target = make_target()
        target.reset()
        server, client = _session(target, port)
        try:
            client.send("qXfer:features:read:target.xml:0,4000")
            serve_one(server)
            assert "arm.vfp" not in client.recv_packet()
        finally:
            client.close()
            server.close()


class TestCryptoInterrupts:
    def test_hash_digest_complete_interrupt(self, make_target):
        target = make_target(mcu="stm32f407vg")
        hsh = target.peripheral("HASH")
        sys = target.system
        exc = EXC_IRQ0 + hsh.irq
        hsh.write(sys, hsh.OFF_IMR, hsh.IMR_DCIE)
        assert not target.machine.nvic.pending & (1 << exc)
        hsh.write(sys, hsh.OFF_CR, hsh.CR_INIT)
        hsh.write(sys, hsh.OFF_DIN, 0x61626300)
        hsh.write(sys, hsh.OFF_STR, hsh.STR_DCAL | 24)
        assert target.machine.nvic.pending & (1 << exc)

    def test_cryp_output_ready_interrupt(self, make_target):
        target = make_target(mcu="stm32f407vg")
        cryp = target.peripheral("CRYP")
        sys = target.system
        exc = EXC_IRQ0 + cryp.irq
        cryp.write(sys, cryp.OFF_IMSCR, cryp.IM_OUT)
        cryp.write(sys, cryp.OFF_CR, (cryp.MODE_AES_ECB << cryp.CR_ALGOMODE_SHIFT)
                   | cryp.CR_CRYPEN)
        assert not target.machine.nvic.pending & (1 << exc)
        for word in range(4):
            cryp.write(sys, cryp.OFF_DIN, word)
        assert cryp.read(sys, cryp.OFF_MISR) == cryp.IM_OUT
        assert target.machine.nvic.pending & (1 << exc)
        assert cryp.read(sys, cryp.OFF_RISR) & cryp.IM_IN, "input FIFO has room"


class TestDisplayFormats:
    def _display(self, make_target):
        target = make_target(
            framebuffers=[{"name": "LCD", "width": 8, "height": 4}],
            devices={"display": [{"peripheral": "SPI1", "cs_pin": "PA4", "dc_pin": "PA3",
                                  "framebuffer": "LCD"}]},
        )
        disp = target.machine.devices.find_serial("SPI1")
        return target, disp.core, target.framebuffer("LCD")

    def test_ramwr_continue_carries_on(self, make_target):
        _, core, fb = self._display(make_target)
        core.on_command(0x2C)
        core.on_data(0xF8)
        core.on_data(0x00)                   # red at (0,0)
        core.on_command(0x3C)
        core.on_data(0x07)
        core.on_data(0xE0)                   # green, at (1,0) -- not back at (0,0)
        assert fb.get_pixel(0, 0)[0] > 200
        assert fb.get_pixel(1, 0)[1] > 200

    def test_18_bit_pixels(self, make_target):
        _, core, fb = self._display(make_target)
        core.on_command(0x3A)
        core.on_data(0x66)
        core.on_command(0x2C)
        for byte in (0xFC, 0x00, 0x84):
            core.on_data(byte)
        assert fb.get_pixel(0, 0) == (0xFF, 0x00, 0x86)
        assert core.cursor_x == 1, "three bytes are one pixel"

    def test_an_unmodelled_format_says_so(self, make_target, caplog):
        _, core, _ = self._display(make_target)
        core.on_command(0x3A)
        core.on_data(0x33)                   # 12-bit
        core.on_command(0x2C)
        with caplog.at_level(logging.WARNING):
            core.on_data(0x12)
            core.on_data(0x34)
        assert sum("COLMOD" in m for m in caplog.messages) == 1

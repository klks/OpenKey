# SPDX-License-Identifier: GPL-3.0-or-later
"""Byte and halfword stores to peripheral registers, and side-effect-free reads.

F1 CMSIS declares the USART, SPI and I2C registers `uint16_t`, so the most
ordinary line of F1 firmware -- `USART1->DR = c` -- is a `strh`. The bus used
to merge a narrow store by *reading* the register first, and on a data
register a read consumes data: every transmitted byte popped a received one.
These drive real Thumb stores through Unicorn, not just `bus.write`.
"""

from __future__ import annotations

from conftest import run_until_halt

from stm32emu.devices.base import SerialDevice

USART1 = 0x4001_3800
USART1_DR = USART1 + 0x04
NVIC_ISER0 = 0xE000_E100
NVIC_ICER0 = 0xE000_E180
EXTI_PR = 0x4001_0414
SYST_CSR = 0xE000_E010
I2C1 = 0x4000_5400


class TestNarrowStoreToADataRegister:
    def test_strh_to_usart_dr_does_not_eat_a_received_byte(self, make_target):
        target = make_target(source=f"""
            ldr  r1, ={USART1_DR:#x}
            movs r0, #0x55
            strh r0, [r1]
            ldrh r2, [r1]
            ldrh r3, [r1]
            b .
        """)
        usart = target.peripheral("USART1")
        usart.push_rx(0x11)
        usart.push_rx(0x22)
        run_until_halt(target)
        assert target.reg("r2") == 0x11
        assert target.reg("r3") == 0x22
        assert usart.tx_count == 1

    def test_strh_to_i2c_dr_clocks_only_the_byte_written(self, make_target):
        class Recorder(SerialDevice):
            def __init__(self):
                self.sent: list[int] = []

            def xfer(self, sys, value):
                self.sent.append(value)
                return 0

        target = make_target()
        i2c = target.peripheral("I2C1")
        i2c.device = rec = Recorder()
        bus, sys = target.machine.bus, target.system
        bus.write(sys, I2C1 + 0x00, 4, 1 | (1 << 8))       # PE, START
        bus.write(sys, I2C1 + 0x10, 2, 0xA0)                # address, write
        bus.read(sys, I2C1 + 0x14, 4)                       # SR1 ...
        bus.read(sys, I2C1 + 0x18, 4)                       # ... SR2 clears ADDR
        rec.sent.clear()
        bus.write(sys, I2C1 + 0x10, 2, 0x55)                # data byte, as strh
        assert rec.sent == [0x55]
        assert not i2c.rx, "a phantom receive was clocked in by the merge read"


class TestNarrowStoreToAWriteOneRegister:
    def test_strb_to_icer_disables_only_its_own_byte(self, make_target):
        target = make_target(source=f"""
            ldr  r1, ={NVIC_ISER0:#x}
            ldr  r0, =0xFF01
            str  r0, [r1]
            ldr  r1, ={NVIC_ICER0:#x}
            movs r0, #1
            strb r0, [r1]
            ldr  r1, ={NVIC_ISER0:#x}
            ldr  r2, [r1]
            b .
        """)
        run_until_halt(target)
        assert target.reg("r2") == 0xFF00

    def test_strb_to_exti_pr_clears_only_its_own_byte(self, make_target):
        target = make_target()
        target.peripheral("EXTI").pr = 0x0101
        target.machine.bus.write(target.system, EXTI_PR, 1, 0x01)
        assert target.peripheral("EXTI").pr == 0x0100

    def test_narrow_store_to_syst_csr_keeps_countflag(self, make_target):
        target = make_target()
        systick = target.machine.systick
        systick.countflag = True
        target.machine.bus.write(target.system, SYST_CSR, 1, 0x05)
        assert systick.countflag, "a merge read of CSR cleared COUNTFLAG"
        assert systick.ctrl == 0x05


class TestLookingDoesNotTouch:
    def test_peek_memory_over_usart_dr_leaves_the_queue(self, make_target):
        target = make_target()
        usart = target.peripheral("USART1")
        usart.push_rx(0x41)
        data = target.system.peek_memory(USART1, 8)
        assert data[4] == 0x41
        assert list(usart.rx) == [0x41]

    def test_peek_memory_spans_ram_and_mmio(self, make_target):
        target = make_target()
        target.write_u32(0x2000_0000, 0xCAFEBABE)
        assert target.system.peek_memory(0x2000_0000, 4) == bytes.fromhex("bebafeca")

    def test_gdb_memory_read_does_not_pop_usart(self, make_target):
        from stm32emu.gdbserver import GdbServer

        target = make_target()
        usart = target.peripheral("USART1")
        usart.push_rx(0x41)
        server = GdbServer.__new__(GdbServer)
        server.emulator = target.emulator
        server.uc = target.uc
        assert server._read_memory(f"{USART1:x},8")[8:10] == "41"
        assert list(usart.rx) == [0x41]

    def test_watch_on_usart_dr_does_not_change_what_firmware_reads(self, assemble):
        from conftest import CODE_BASE

        from stm32emu.harness import Target

        target = Target.from_mcu("stm32f103c8", watch=((USART1_DR, 4),))
        target.load(assemble(f"""
            ldr  r1, ={USART1_DR:#x}
            ldr  r2, [r1]
            ldr  r3, [r1]
            b .
        """, CODE_BASE), CODE_BASE)
        target.write_vector_table(CODE_BASE)
        usart = target.peripheral("USART1")
        usart.push_rx(0x41)
        usart.push_rx(0x42)
        try:
            run_until_halt(target)
            assert (target.reg("r2"), target.reg("r3")) == (0x41, 0x42)
        finally:
            target.finish()

    def test_rng_peek_does_not_draw(self, make_target):
        target = make_target(mcu="stm32f407vg")
        rng = target.peripheral("RNG")
        rng.cr = rng.CR_RNGEN
        ahead = rng.peek(target.system, rng.OFF_DR)
        assert rng.read(target.system, rng.OFF_DR) == ahead

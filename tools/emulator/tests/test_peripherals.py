# SPDX-License-Identifier: GPL-3.0-or-later
"""Communication peripherals, timers, EXTI and the odds and ends."""

from __future__ import annotations

import pytest
from conftest import run_until_halt

from stm32emu.peripherals.core import EXC_IRQ0
from stm32emu.peripherals.exti import line_to_irq


class TestRcc:
    @pytest.mark.parametrize(
        "mcu,rcc_base,pll_on,pll_ready",
        [("stm32f103c8", 0x4002_1000, 24, 25), ("stm32f407vg", 0x4002_3800, 24, 25)],
    )
    def test_ready_bits_follow_enable_bits(self, make_target, mcu, rcc_base, pll_on, pll_ready):
        """Firmware spins on PLLRDY; it must appear as soon as PLLON is set."""
        target = make_target(mcu=mcu, source="b .")
        rcc = target.peripheral("RCC")
        sysm = target.system
        rcc.write(sysm, 0x00, (1 << pll_on) | (1 << 16))   # PLLON | HSEON
        value = rcc.read(sysm, 0x00)
        assert value & (1 << pll_ready), "PLLRDY must be set"
        assert value & (1 << 17), "HSERDY must be set"
        rcc.write(sysm, 0x00, 0)
        assert not rcc.read(sysm, 0x00) & (1 << pll_ready)

    def test_clock_switch_status_mirrors_request(self, make_target):
        target = make_target(source="b .")
        rcc = target.peripheral("RCC")
        rcc.write(target.system, 0x04, 0b10)          # SW = PLL
        assert (rcc.read(target.system, 0x04) >> 2) & 0b11 == 0b10   # SWS

    def test_f4_cfgr_is_at_a_different_offset(self, make_target):
        """F4 inserts PLLCFGR, so CFGR moves from 0x04 to 0x08."""
        f1 = make_target(mcu="stm32f103c8", source="b .").peripheral("RCC")
        f4 = make_target(mcu="stm32f407vg", source="b .").peripheral("RCC")
        assert f1.OFF_CFGR == 0x04
        assert f4.OFF_CFGR == 0x08


class TestFlashAndPwr:
    def test_flash_never_reports_busy(self, make_target):
        target = make_target(source="b .")
        flash = target.peripheral("FLASH")
        assert flash.read(target.system, 0x0C) & 1 == 0

    def test_flash_unlock_sequence(self, make_target):
        target = make_target(source="b .")
        flash = target.peripheral("FLASH")
        assert not flash.unlocked
        flash.write(target.system, 0x04, 0x4567_0123)
        flash.write(target.system, 0x04, 0xCDEF_89AB)
        assert flash.unlocked
        assert not flash.read(target.system, 0x10) & (1 << 31)   # LOCK clear

    def test_f1_prefetch_status_mirrors_enable(self, make_target):
        target = make_target(source="b .")
        flash = target.peripheral("FLASH")
        flash.write(target.system, 0x00, (1 << 4) | 2)   # PRFTBE + 2 wait states
        assert flash.read(target.system, 0x00) & (1 << 5)

    def test_f4_voltage_scaling_ready(self, make_target):
        """F4 startup waits on PWR_CSR.VOSRDY before raising the clock."""
        target = make_target(mcu="stm32f407vg", source="b .")
        pwr = target.peripheral("PWR")
        assert pwr.read(target.system, 0x04) & (1 << 14)

    def test_iwdg_status_is_never_busy(self, make_target):
        target = make_target(source="b .")
        iwdg = target.peripheral("IWDG")
        assert iwdg.read(target.system, 0x0C) == 0
        iwdg.write(target.system, 0x00, 0xAAAA)
        assert iwdg.kicks == 1


class TestCrc:
    def test_matches_reference_crc32(self, make_target):
        """STM32's CRC unit: poly 0x04C11DB7, init 0xFFFFFFFF, no reflection."""
        target = make_target(source="b .")
        crc = target.peripheral("CRC")
        sysm = target.system

        def reference(words):
            value = 0xFFFF_FFFF
            for word in words:
                value ^= word
                for _ in range(32):
                    value = ((value << 1) ^ 0x04C1_1DB7) & 0xFFFF_FFFF if value & 0x8000_0000 else (value << 1) & 0xFFFF_FFFF
            return value

        words = [0x1234_5678, 0xDEAD_BEEF, 0x0000_0001]
        crc.write(sysm, 0x08, 1)          # reset
        for word in words:
            crc.write(sysm, 0x00, word)
        assert crc.read(sysm, 0x00) == reference(words)

    def test_reset_restores_seed(self, make_target):
        target = make_target(source="b .")
        crc = target.peripheral("CRC")
        crc.write(target.system, 0x00, 0x1234)
        crc.write(target.system, 0x08, 1)
        assert crc.read(target.system, 0x00) == 0xFFFF_FFFF


class TestUsart:
    def test_firmware_transmit_reaches_the_probe(self, make_target):
        target = make_target(
            devices={"usart_probe": [{"peripheral": "USART1"}]},
            source="""
                movw r0, #0x3800
                movt r0, #0x4001          // USART1 (F1)
                movw r1, #0x200C
                str  r1, [r0, #0x0C]      // CR1: UE | TE | RE
                movs r1, #0x48            // 'H'
                str  r1, [r0, #4]
                movs r1, #0x69            // 'i'
                str  r1, [r0, #4]
                b .
            """,
        )
        run_until_halt(target)
        assert target.usart_output("USART1") == b"Hi"

    def test_status_register_always_ready_to_send(self, make_target):
        target = make_target(source="b .")
        usart = target.peripheral("USART1")
        sr = usart.read(target.system, 0x00)
        assert sr & (1 << 7), "TXE must be set"
        assert sr & (1 << 6), "TC must be set"
        assert not sr & (1 << 5), "RXNE clear with no input"

    def test_received_bytes_appear_in_dr(self, make_target):
        target = make_target(source="b .")
        usart = target.peripheral("USART1")
        usart.push_rx(0x41)
        assert usart.read(target.system, 0x00) & (1 << 5)   # RXNE
        assert usart.read(target.system, 0x04) == 0x41
        assert not usart.read(target.system, 0x00) & (1 << 5)

    def test_configured_input_is_fed_to_firmware(self, make_target):
        target = make_target(
            devices={"usart_probe": [{"peripheral": "USART1", "input": "414243"}]},
            source="b .",
        )
        usart = target.peripheral("USART1")
        got = bytes(usart.read(target.system, 0x04) for _ in range(3))
        assert got == b"ABC"


class TestSpi:
    def test_full_duplex_exchange_with_a_flash(self, make_target):
        """Reading the JEDEC ID exercises the streaming state machine."""
        target = make_target(
            devices={"spi_flash": [{"peripheral": "SPI1", "jedec_id": 0xEF4016, "size": 0x10000}]},
            source="b .",
        )
        spi = target.peripheral("SPI1")
        sysm = target.system
        flash = target.machine.devices.find_serial("SPI1")
        flash.chip_select(sysm, True)

        spi.write(sysm, 0x00, 1 << 6)      # CR1: SPE
        spi.write(sysm, 0x0C, 0x9F)        # command
        spi.read(sysm, 0x0C)               # discard the byte clocked in with it
        got = []
        for _ in range(3):
            spi.write(sysm, 0x0C, 0x00)
            got.append(spi.read(sysm, 0x0C))
        assert got == [0xEF, 0x40, 0x16]

    def test_sixteen_bit_frames_clock_two_bytes(self, make_target):
        target = make_target(
            devices={"spi_flash": [{"peripheral": "SPI1", "jedec_id": 0xEF4016, "size": 0x10000}]},
            source="b .",
        )
        spi = target.peripheral("SPI1")
        sysm = target.system
        spi.write(sysm, 0x00, (1 << 6) | (1 << 11))   # SPE | DFF (16-bit)
        assert spi.frame_bits == 16
        flash = target.machine.devices.find_serial("SPI1")
        flash.chip_select(sysm, True)
        spi.write(sysm, 0x0C, 0x9F00)      # command byte then a dummy byte
        value = spi.read(sysm, 0x0C)
        assert value & 0xFF == 0xEF, "second byte of the frame returns the manufacturer id"

    def test_status_flags(self, make_target):
        target = make_target(source="b .")
        spi = target.peripheral("SPI2")
        assert spi.read(target.system, 0x08) & (1 << 1)      # TXE
        assert not spi.read(target.system, 0x08) & (1 << 7)  # not BSY


class TestI2c:
    def test_eeprom_write_then_read(self, make_target):
        target = make_target(
            devices={
                "i2c_eeprom": [
                    {"peripheral": "I2C1", "address": 0x50, "size": 0x100, "addr_bytes": 2}
                ]
            },
            source="b .",
        )
        i2c = target.peripheral("I2C1")
        sysm = target.system

        # Write 0xAB to offset 0x0010.
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_START)
        assert i2c.read(sysm, 0x14) & i2c.SR1_SB, "START must raise SB"
        i2c.write(sysm, 0x10, 0x50 << 1)          # address + write
        assert i2c.read(sysm, 0x14) & i2c.SR1_ADDR, "ADDR must be set"
        i2c.read(sysm, 0x14)                       # SR1 then SR2 clears ADDR
        i2c.read(sysm, 0x18)
        assert not i2c.read(sysm, 0x14) & i2c.SR1_ADDR
        i2c.write(sysm, 0x10, 0x00)
        i2c.write(sysm, 0x10, 0x10)
        i2c.write(sysm, 0x10, 0xAB)
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_STOP)

        eeprom = target.machine.devices.find_serial("I2C1")
        assert eeprom.data[0x10] == 0xAB

    def test_missing_device_nacks(self, make_target):
        target = make_target(source="b .")
        i2c = target.peripheral("I2C1")
        sysm = target.system
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_START)
        i2c.write(sysm, 0x10, 0x50 << 1)
        assert i2c.read(sysm, 0x14) & i2c.SR1_AF, "no device should produce a NACK"

    # -- more than one transaction ------------------------------------------
    #
    # Everything above does a single transfer, which is why all of it passed
    # while real firmware hung on its second. These drive the peripheral the
    # way a driver does: read-modify-write on CR1, and a repeated START
    # between the write and the read.

    def _eeprom_target(self, make_target):
        # 8 KiB, not 256 bytes. The pointer is taken modulo the device size,
        # so a small part silently discards exactly the high bits that an
        # accumulating word address would corrupt -- a 256-byte EEPROM makes
        # the bug invisible and the test pass for the wrong reason.
        return make_target(
            devices={
                "i2c_eeprom": [
                    {"peripheral": "I2C1", "address": 0x50, "size": 0x2000,
                     "addr_bytes": 2}
                ]
            },
            source="b .",
        )

    @staticmethod
    def _start(i2c, sysm, addr7, reading):
        """START, address, and the SR1-then-SR2 read that clears ADDR."""
        cr1 = i2c.read(sysm, 0x00)                 # read-modify-write, as a
        i2c.write(sysm, 0x00, cr1 | i2c.CR1_START)  # driver does
        assert i2c.read(sysm, 0x14) & i2c.SR1_SB, "START must raise SB"
        i2c.write(sysm, 0x10, (addr7 << 1) | (1 if reading else 0))
        assert i2c.read(sysm, 0x14) & i2c.SR1_ADDR, "ADDR must be set"
        i2c.read(sysm, 0x14)
        i2c.read(sysm, 0x18)

    @staticmethod
    def _stop(i2c, sysm):
        i2c.write(sysm, 0x00, i2c.read(sysm, 0x00) | i2c.CR1_STOP)

    def test_start_and_stop_are_self_clearing(self, make_target):
        """Hardware clears both once the condition is generated.

        Keeping them set is not a cosmetic difference: every driver sets them
        with `CR1 |= START`, so a retained bit is re-asserted by the next
        unrelated write to CR1 -- and a retained STOP tears down the
        transaction the retained START just began.
        """
        target = self._eeprom_target(make_target)
        i2c, sysm = target.peripheral("I2C1"), target.system

        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_START)
        assert not i2c.read(sysm, 0x00) & i2c.CR1_START, "START must self-clear"
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_STOP)
        assert not i2c.read(sysm, 0x00) & i2c.CR1_STOP, "STOP must self-clear"

    def test_a_second_transaction_starts(self, make_target):
        """The exact hang: after one transfer, the next START was wiped by a
        retained STOP and the driver spun on SB forever."""
        target = self._eeprom_target(make_target)
        i2c, sysm = target.peripheral("I2C1"), target.system
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_ACK)

        self._start(i2c, sysm, 0x50, reading=False)
        self._stop(i2c, sysm)

        cr1 = i2c.read(sysm, 0x00)
        i2c.write(sysm, 0x00, cr1 | i2c.CR1_START)
        assert i2c.read(sysm, 0x14) & i2c.SR1_SB, (
            "the second START never took effect"
        )

    def test_write_then_read_back_over_a_repeated_start(self, make_target):
        """The idiom every EEPROM driver uses, and the one that was broken.

        A repeated START re-frames the transfer -- the next byte is an address
        again, not data. Without telling the device, the read phase's address
        byte was written *into* the EEPROM and the read returned nothing.
        """
        target = self._eeprom_target(make_target)
        i2c, sysm = target.peripheral("I2C1"), target.system
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_ACK)

        self._start(i2c, sysm, 0x50, reading=False)
        for byte in (0x00, 0x10, 0xDE, 0xAD, 0xBE, 0xEF):
            i2c.write(sysm, 0x10, byte)
        self._stop(i2c, sysm)

        self._start(i2c, sysm, 0x50, reading=False)
        i2c.write(sysm, 0x10, 0x00)
        i2c.write(sysm, 0x10, 0x10)
        self._start(i2c, sysm, 0x50, reading=True)     # repeated START
        got = bytes(i2c.read(sysm, 0x10) for _ in range(4))
        self._stop(i2c, sysm)

        assert got == b"\xde\xad\xbe\xef"

    def test_the_word_address_does_not_accumulate(self, make_target):
        """Each address phase latches the pointer from scratch.

        Single-byte addressing on a part larger than 256 bytes, because that
        is the only shape where it shows: with two address bytes and a
        power-of-two size, the pointer's `% size` cancels the stale high bits
        exactly, so accumulating looks correct by arithmetic accident.
        """
        target = make_target(
            devices={
                "i2c_eeprom": [
                    {"peripheral": "I2C1", "address": 0x50, "size": 0x2000,
                     "addr_bytes": 1}
                ]
            },
            source="b .",
        )
        i2c, sysm = target.peripheral("I2C1"), target.system
        eeprom = target.machine.devices.find_serial("I2C1")
        i2c.write(sysm, 0x00, i2c.CR1_PE | i2c.CR1_ACK)

        for offset, value in ((0x11, 0xAA), (0x20, 0xBB)):
            self._start(i2c, sysm, 0x50, reading=False)
            i2c.write(sysm, 0x10, offset)
            i2c.write(sysm, 0x10, value)
            self._stop(i2c, sysm)

        assert eeprom.data[0x11] == 0xAA
        assert eeprom.data[0x20] == 0xBB, "the second write landed elsewhere"


class TestDma:
    def test_f1_memory_to_peripheral(self, make_target):
        """DMA1 channel 4 feeds USART1 TX, a very common F1 arrangement."""
        target = make_target(
            devices={"usart_probe": [{"peripheral": "USART1"}]},
            source="b .",
        )
        sysm = target.system
        target.write(0x2000_0100, b"DMA!")

        # USART1 has to ask for DMA (CR3.DMAT) or the channel just waits.
        target.peripheral("USART1").write(sysm, 0x14, 1 << 7)

        dma = target.peripheral("DMA1")
        channel = 3                       # channel 4, zero-indexed
        base = 0x08 + channel * 0x14
        dma.write(sysm, base + 0x08, 0x4001_3804)   # CPAR -> USART1->DR
        dma.write(sysm, base + 0x0C, 0x2000_0100)   # CMAR
        dma.write(sysm, base + 0x04, 4)             # CNDTR
        dma.write(sysm, base + 0x00, (1 << 4) | (1 << 7) | 1)  # DIR=mem->periph, MINC, EN

        assert target.usart_output("USART1") == b"DMA!"
        assert dma.read(sysm, 0x00) & (0b0010 << (4 * channel)), "TCIF should be set"

    def test_f1_peripheral_to_memory(self, make_target):
        target = make_target(source="b .")
        sysm = target.system
        usart = target.peripheral("USART1")
        for byte in b"RX!":
            usart.push_rx(byte)
        usart.write(sysm, 0x14, 1 << 6)              # CR3.DMAR

        dma = target.peripheral("DMA1")
        base = 0x08 + 4 * 0x14
        dma.write(sysm, base + 0x08, 0x4001_3804)
        dma.write(sysm, base + 0x0C, 0x2000_0200)
        dma.write(sysm, base + 0x04, 3)
        dma.write(sysm, base + 0x00, (1 << 7) | 1)   # MINC, EN, DIR=periph->mem
        assert target.read(0x2000_0200, 3) == b"RX!"

    def test_f4_stream_memory_to_memory(self, make_target):
        target = make_target(mcu="stm32f407vg", source="b .")
        sysm = target.system
        target.write(0x2000_0000, bytes(range(16)))

        dma = target.peripheral("DMA2")
        stream = 0
        base = 0x10 + stream * 0x18
        dma.write(sysm, base + 0x08, 0x2000_0000)   # PAR = source
        dma.write(sysm, base + 0x0C, 0x2000_1000)   # M0AR = destination
        dma.write(sysm, base + 0x04, 16)            # NDTR
        # DIR=mem2mem, PINC (the source is the peripheral port, and without
        # PINC it reads one address over and over -- RM0090), MINC, EN.
        dma.write(sysm, base + 0x00, (2 << 6) | (1 << 9) | (1 << 10) | 1)
        assert target.read(0x2000_1000, 16) == bytes(range(16))
        assert dma.read(sysm, 0x00) & (1 << 5), "TCIF0 in LISR"

    def test_f4_uses_streams_not_channels(self, make_target):
        f1 = make_target(mcu="stm32f103c8", source="b .").peripheral("DMA1")
        f4 = make_target(mcu="stm32f407vg", source="b .").peripheral("DMA1")
        assert f1.NUM_CHANNELS == 7
        assert f4.NUM_STREAMS == 8
        assert f4.STREAM_STRIDE == 0x18


class TestTimers:
    def test_update_event_fires_an_interrupt(self, make_target):
        target = make_target(
            source="""
                movw r0, #0xE100
                movt r0, #0xE000
                movw r1, #0x0000
                movt r1, #0x1000          // bit 28
                str  r1, [r0]             // enable IRQ28 (TIM2)
                movw r0, #0x0000
                movt r0, #0x4000          // TIM2
                movs r1, #0
                str  r1, [r0, #0x28]      // PSC = 0
                movs r1, #99
                str  r1, [r0, #0x2C]      // ARR = 99
                movs r1, #1
                str  r1, [r0, #0x0C]      // DIER: UIE
                movs r1, #1
                str  r1, [r0, #0]         // CR1: CEN
                b .
            """,
            handlers={
                EXC_IRQ0 + 28: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    ldr  r2, [r3]
                    adds r2, r2, #1
                    str  r2, [r3]
                    movw r0, #0x0000
                    movt r0, #0x4000
                    movs r1, #0
                    str  r1, [r0, #0x10]  // clear SR.UIF
                    bx   lr
                """
            },
        )
        # The IRQ number comes from the SVD, not a hardcoded table.
        assert target.peripheral("TIM2").irq == 28
        target.write_u32(0x2000_0000, 0)
        target.run(max_instructions=100_000, interrupt_period=64)
        assert target.read_u32(0x2000_0000) > 5

    def test_counter_advances_and_wraps(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM3")
        sysm = target.system
        timer.write(sysm, 0x2C, 99)      # ARR
        timer.write(sysm, 0x00, 1)       # CEN
        timer.tick(sysm, 50)
        assert timer.read(sysm, 0x24) == 50
        timer.tick(sysm, 60)
        assert timer.read(sysm, 0x24) == 10, "counter wraps at ARR+1"
        assert timer.read(sysm, 0x10) & 1, "UIF set on wrap"

    def test_prescaler_divides(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM3")
        sysm = target.system
        timer.write(sysm, 0x28, 9)       # PSC = 9 -> divide by 10
        timer.write(sysm, 0x2C, 0xFFFF)
        timer.write(sysm, 0x00, 1)
        timer.tick(sysm, 100)
        assert timer.read(sysm, 0x24) == 10

    def test_stopped_timer_does_not_count(self, make_target):
        target = make_target(source="b .")
        timer = target.peripheral("TIM3")
        timer.tick(target.system, 1000)
        assert timer.read(target.system, 0x24) == 0

    def test_f4_tim2_is_32_bit(self, make_target):
        f4 = make_target(mcu="stm32f407vg", source="b .")
        assert f4.peripheral("TIM2").max_count == 0xFFFF_FFFF
        assert f4.peripheral("TIM3").max_count == 0xFFFF
        f1 = make_target(mcu="stm32f103c8", source="b .")
        assert f1.peripheral("TIM2").max_count == 0xFFFF


class TestExti:
    def test_line_to_irq_mapping(self):
        assert line_to_irq(0) == 6
        assert line_to_irq(4) == 10
        assert [line_to_irq(n) for n in range(5, 10)] == [23] * 5
        assert [line_to_irq(n) for n in range(10, 16)] == [40] * 6

    @pytest.mark.parametrize("mcu", ["stm32f103c8", "stm32f407vg"])
    def test_pin_edge_raises_the_interrupt(self, make_target, mcu):
        target = make_target(mcu=mcu, source="b .")
        exti = target.peripheral("EXTI")
        nvic = target.machine.nvic
        sysm = target.system

        exti.write(sysm, exti.OFF_IMR, 1 << 0)     # unmask line 0
        exti.write(sysm, exti.OFF_RTSR, 1 << 0)    # rising edge

        target.set_pin("PA0", True)
        assert exti.read(sysm, exti.OFF_PR) & 1, "pending bit set"
        assert nvic.pending & (1 << (EXC_IRQ0 + 6)), "EXTI0 raises IRQ6"

    def test_falling_edge_only_when_enabled(self, make_target):
        target = make_target(source="b .")
        exti = target.peripheral("EXTI")
        sysm = target.system
        exti.write(sysm, exti.OFF_IMR, 1 << 1)
        exti.write(sysm, exti.OFF_RTSR, 1 << 1)    # rising only

        target.set_pin("PA1", True)
        exti.write(sysm, exti.OFF_PR, 0xFFFF)      # clear
        target.set_pin("PA1", False)               # falling: not enabled
        assert not exti.read(sysm, exti.OFF_PR) & (1 << 1)

    def test_source_port_selection(self, make_target):
        """EXTICR decides which port drives a line; the others are ignored."""
        target = make_target(source="b .")
        exti = target.peripheral("EXTI")
        cr = target.peripheral("AFIO")
        sysm = target.system
        exti.write(sysm, exti.OFF_IMR, 1 << 2)
        exti.write(sysm, exti.OFF_RTSR, 1 << 2)
        cr.write(sysm, 0x08, 0x0200)               # line 2 <- port C

        target.set_pin("PA2", True)
        assert not exti.read(sysm, exti.OFF_PR) & (1 << 2), "port A is not selected"
        target.set_pin("PC2", True)
        assert exti.read(sysm, exti.OFF_PR) & (1 << 2), "port C is"

    def test_pending_bit_is_write_one_to_clear(self, make_target):
        target = make_target(source="b .")
        exti = target.peripheral("EXTI")
        sysm = target.system
        exti.write(sysm, exti.OFF_IMR, 1 << 3)
        exti.write(sysm, exti.OFF_RTSR, 1 << 3)
        target.set_pin("PA3", True)
        assert exti.read(sysm, exti.OFF_PR) & (1 << 3)
        exti.write(sysm, exti.OFF_PR, 1 << 3)
        assert not exti.read(sysm, exti.OFF_PR) & (1 << 3)

    def test_f1_uses_afio_and_f4_uses_syscfg(self, make_target):
        f1 = make_target(mcu="stm32f103c8", source="b .")
        f4 = make_target(mcu="stm32f407vg", source="b .")
        assert f1.machine.exti_cr.name == "AFIO"
        assert f4.machine.exti_cr.name == "SYSCFG"


class TestSoftwareSpi:
    def test_bit_banged_bytes_reach_the_device(self, make_target):
        """Toggle CS/CLK/MOSI by hand and check the device sees a whole byte."""
        target = make_target(
            peripherals={
                "software_spi": [
                    {"name": "SW_SPI", "cs": "PA4", "clk": "PA5", "mosi": "PA7", "miso": "PA6"}
                ]
            },
            devices={"spi_flash": [{"peripheral": "SW_SPI", "jedec_id": 0xEF4016, "size": 0x1000}]},
            source="b .",
        )
        sysm = target.system
        bus = target.machine.gpio
        sw = target.machine.software_spi[0]

        bus.pin_driven(sysm, 0, 4, False)          # CS low = selected
        for bit in [1, 0, 0, 1, 1, 1, 1, 1]:       # 0x9F, MSB first
            bus.pin_driven(sysm, 0, 7, bool(bit))  # MOSI
            bus.pin_driven(sysm, 0, 5, True)       # CLK rising: sample
            bus.pin_driven(sysm, 0, 5, False)

        assert sw.bytes_transferred == 1
        flash = target.machine.devices.find_serial("SW_SPI")
        assert flash.command == 0x9F, "the flash decoded a JEDEC ID command"


class TestOtgFsGlobal:
    """Enough of GRSTCTL that a USB driver's core reset can finish.

    Left as generic SVD storage, GRSTCTL answers 0x20000000 -- AHBIDL clear --
    and every OTG driver spins forever on its first wait. That is what stopped
    a USB build from reaching its UI.
    """

    GRSTCTL = 0x5000_0010
    AHBIDL = 1 << 31
    CSRST = 1 << 0
    TXFFLSH = 1 << 5

    @pytest.fixture
    def target(self, make_target):
        return make_target(mcu="stm32f401rc", source="b .")

    def test_ahbidl_reads_set(self, target):
        """The AHB master is always idle here; nothing else can be waited on."""
        assert target.read_u32(self.GRSTCTL) & self.AHBIDL

    def test_core_soft_reset_self_clears(self, target):
        target.write_u32(self.GRSTCTL, self.CSRST)
        assert not target.read_u32(self.GRSTCTL) & self.CSRST

    def test_fifo_flush_self_clears(self, target):
        target.write_u32(self.GRSTCTL, self.TXFFLSH)
        assert not target.read_u32(self.GRSTCTL) & self.TXFFLSH

    def test_other_bits_still_store(self, target):
        """Only the self-clearing bits are special; the rest stay storage."""
        target.write_u32(self.GRSTCTL, 0x0000_03C0)      # TXFNUM
        assert target.read_u32(self.GRSTCTL) & 0x0000_03C0 == 0x0000_03C0

    def test_the_reset_handshake_completes(self, target):
        """The sequence every OTG driver opens with."""
        assert target.read_u32(self.GRSTCTL) & self.AHBIDL, "wait for idle"
        target.write_u32(self.GRSTCTL, target.read_u32(self.GRSTCTL) | self.CSRST)
        assert not target.read_u32(self.GRSTCTL) & self.CSRST, "wait for reset"


class TestAdcChannels:
    """One ADC often serves several unrelated nets, so readings are per-channel."""

    def _select(self, adc, sysm, channel: int) -> None:
        adc.write(sysm, adc.OFF_SQR3, channel)      # SQ1 = channel

    def test_channels_read_independently(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            peripherals={"adc": [{"peripheral": "ADC1",
                                  "channels": {12: 2547, 11: 400},
                                  "default": 0x800}]},
        )
        adc = target.peripheral("ADC1")
        sysm = target.system

        self._select(adc, sysm, 12)
        assert adc.read(sysm, adc.OFF_DR) == 2547, "battery channel"
        self._select(adc, sysm, 11)
        assert adc.read(sysm, adc.OFF_DR) == 400, "LF level channel"
        self._select(adc, sysm, 3)
        assert adc.read(sysm, adc.OFF_DR) == 0x800, "unlisted channel gets the default"

    def test_default_without_configuration(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        adc = target.peripheral("ADC1")
        assert adc.read(target.system, adc.OFF_DR) == 0x800

    def test_readings_are_clamped_to_12_bits(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            peripherals={"adc": [{"peripheral": "ADC1", "channels": {5: 0xFFFF}}]},
        )
        adc = target.peripheral("ADC1")
        self._select(adc, target.system, 5)
        assert adc.read(target.system, adc.OFF_DR) == 0xFFF

    def test_eoc_clears_on_read(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        adc = target.peripheral("ADC1")
        sysm = target.system
        adc.write(sysm, adc.OFF_CR2, 1 | (1 << 30))   # ADON | SWSTART
        assert adc.read(sysm, adc.OFF_SR) & adc.SR_EOC
        adc.read(sysm, adc.OFF_DR)
        assert not adc.read(sysm, adc.OFF_SR) & adc.SR_EOC


class TestRtcRuns:
    """A frozen RTC is a hang, not just a wrong reading.

    `t0 = counter; while (counter - t0 < n);` is how RTC-based timeouts and
    long button holds are written, and it never ends against a register that
    only ever returns what was written to it. Both families' docstrings used
    to claim the counter advanced; neither did.

    These advance the virtual clock by hand rather than executing 72 million
    instructions per simulated second.
    """

    def _tick(self, target, seconds: int) -> None:
        target.emulator.cycles += seconds * target.machine.hclk

    def test_f1_counter_advances(self, make_target):
        target = make_target(mcu="stm32f103c8", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        assert rtc.read(sysm, rtc.OFF_CNTL) == 0
        self._tick(target, 90)
        assert rtc.read(sysm, rtc.OFF_CNTL) == 90

    def test_f1_counter_survives_16_bits(self, make_target):
        """CNTH/CNTL are halves of one 32-bit count, and firmware reads both."""
        target = make_target(mcu="stm32f103c8", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        self._tick(target, 100_000)
        counter = (rtc.read(sysm, rtc.OFF_CNTH) << 16) | rtc.read(sysm, rtc.OFF_CNTL)
        assert counter == 100_000

    def test_f1_write_rebases_rather_than_offsetting(self, make_target):
        """Setting the clock starts counting from the value written."""
        target = make_target(mcu="stm32f103c8", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        self._tick(target, 500)
        rtc.write(sysm, rtc.OFF_CNTH, 0)
        rtc.write(sysm, rtc.OFF_CNTL, 1000)
        assert rtc.read(sysm, rtc.OFF_CNTL) == 1000
        self._tick(target, 5)
        assert rtc.read(sysm, rtc.OFF_CNTL) == 1005

    def test_f4_calendar_advances(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        assert rtc.read(sysm, rtc.OFF_TR) == 0x0000_0000, "00:00:00 at reset"
        self._tick(target, 3661)                       # 01:01:01
        assert rtc.read(sysm, rtc.OFF_TR) == 0x0001_0101

    def test_f4_date_rolls_over_correctly(self, make_target):
        """Real calendar arithmetic: 2000 was a leap year, so 29 February."""
        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        self._tick(target, 59 * 86_400)                # 2000-01-01 + 59 days
        rtc.read(sysm, rtc.OFF_TR)
        assert rtc.read(sysm, rtc.OFF_DR) & 0x00FF_FFFF == 0x0002_29 | (2 << 13)

    def test_f4_setting_the_calendar_sticks(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        rtc.write(sysm, rtc.OFF_DR, (0x24 << 16) | (3 << 13) | (0x06 << 8) | 0x12)
        rtc.write(sysm, rtc.OFF_TR, (0x23 << 16) | (0x59 << 8) | 0x58)
        assert rtc.read(sysm, rtc.OFF_TR) == 0x0023_5958
        self._tick(target, 3)                          # over midnight
        assert rtc.read(sysm, rtc.OFF_TR) == 0x0000_0001
        assert rtc.read(sysm, rtc.OFF_DR) & 0xFF_FFFF == 0x24_0613 | (4 << 13)

    def test_f4_reading_tr_latches_the_pair(self, make_target):
        """The shadow-register rule: TR then DR must describe one instant."""
        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        rtc.write(sysm, rtc.OFF_TR, 0x0023_5959)
        tr = rtc.read(sysm, rtc.OFF_TR)
        self._tick(target, 1)                          # midnight, between reads
        assert tr == 0x0023_5959
        assert rtc.read(sysm, rtc.OFF_DR) & 0xFF == 0x01, "still the first day"

    def test_f4_init_handshake_still_completes(self, make_target):
        """The loop every driver opens with: request INIT, wait for INITF."""
        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        rtc.write(sysm, rtc.OFF_ISR, rtc.ISR_INIT)
        assert rtc.read(sysm, rtc.OFF_ISR) & rtc.ISR_INITF
        assert rtc.read(sysm, rtc.OFF_ISR) & rtc.ISR_RSF

    def test_f4_nonsense_calendar_write_is_ignored(self, make_target, caplog):
        import logging

        target = make_target(mcu="stm32f401rc", source="b .")
        rtc, sysm = target.peripheral("RTC"), target.system
        with caplog.at_level(logging.WARNING):
            rtc.write(sysm, rtc.OFF_DR, 0x0000_9999)   # month 99, day 99
        assert rtc.read(sysm, rtc.OFF_DR) & 0xFF == 0x01
        assert any("invalid calendar" in r.getMessage() for r in caplog.records)


class TestFlashControllerBits:
    """CR's bit positions differ between the families, with no overlap."""

    def test_f1_uses_its_own_lock_bit(self, make_target):
        target = make_target(mcu="stm32f103c8", source="b .")
        flash, sysm = target.peripheral("FLASH"), target.system
        assert flash.read(sysm, flash.OFF_CR) & (1 << 7), "locked out of reset"
        flash.write(sysm, flash.OFF_KEYR, flash.KEY1)
        flash.write(sysm, flash.OFF_KEYR, flash.KEY2)
        assert not flash.read(sysm, flash.OFF_CR) & (1 << 7), "unlocked"

    def test_f4_uses_its_own_lock_bit(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        flash, sysm = target.peripheral("FLASH"), target.system
        assert flash.read(sysm, flash.OFF_CR) & (1 << 31)
        flash.write(sysm, flash.OFF_KEYR, flash.KEY1)
        flash.write(sysm, flash.OFF_KEYR, flash.KEY2)
        assert not flash.read(sysm, flash.OFF_CR) & (1 << 31)

    # SR's bits move between families exactly as CR's do, and this test used to
    # hide that: it asserted `& flash.SR_EOP` against one family-blind constant
    # and then `& 1` as "BSY stays clear" - but bit 0 is BSY on F1 and EOP on
    # F4, so on an F4 part it was asserting the completion flag is NOT set.
    #
    # The positions are spelled out per family here rather than read back off
    # the object, so the test states what the reference manuals say instead of
    # agreeing with whatever the model happens to do.
    #   F1  (RM0008 s3.5.5): BSY 0, PGERR 2, WRPRTERR 4, EOP 5
    #   F4  (RM0368 s3.9.5): EOP 0, OPERR 1, WRPERR 4, PGAERR 5, PGPERR 6,
    #                        PGSERR 7, RDERR 8, BSY 16
    @pytest.mark.parametrize(
        "mcu,strt,eop,bsy",
        [("stm32f103c8", 1 << 6, 1 << 5, 1 << 0),
         ("stm32f401rc", 1 << 16, 1 << 0, 1 << 16)],
    )
    def test_starting_an_operation_reports_it_finished(
        self, make_target, mcu, strt, eop, bsy
    ):
        target = make_target(mcu=mcu, source="b .")
        flash, sysm = target.peripheral("FLASH"), target.system
        flash.write(sysm, flash.OFF_KEYR, flash.KEY1)
        flash.write(sysm, flash.OFF_KEYR, flash.KEY2)
        flash.write(sysm, flash.OFF_CR, (1 << 1) | strt)   # page erase, start
        sr = flash.read(sysm, flash.OFF_SR)
        assert sr & eop, "EOP never set"
        assert not sr & bsy, "BSY stays clear"
        assert not flash.read(sysm, flash.OFF_CR) & strt, "STRT self-clears"

    def test_f4_completion_does_not_look_like_a_programming_error(self, make_target):
        """The regression guard for a defect that bricked firmware updates.

        With F1's numbering on an F4 part, completing an operation set bit 5 -
        which F4 defines as PGAERR.  A driver that tests `FLASH_SR & 0xE0` for
        PGA/PGP/PGS then sees every successful erase as a programming fault.
        """
        target = make_target(mcu="stm32f401rc", source="b .")
        flash, sysm = target.peripheral("FLASH"), target.system
        flash.write(sysm, flash.OFF_KEYR, flash.KEY1)
        flash.write(sysm, flash.OFF_KEYR, flash.KEY2)
        flash.write(sysm, flash.OFF_CR, (1 << 1) | (1 << 16))
        sr = flash.read(sysm, flash.OFF_SR)
        assert not sr & 0xE0, (
            f"completion set a PGAERR/PGPERR/PGSERR bit (SR=0x{sr:08X}); "
            "firmware that checks for programming errors will reject a good erase"
        )


class TestAdcPollingLoops:
    """The loops an ADC driver blocks in, which storage-only registers hang.

    Both of these are the failure mode `GenericPeripheral`'s docstring warns
    about, reached through a peripheral that is otherwise modelled: a status
    or self-clearing bit that firmware spins on and that never changes.
    """

    def _f1(self, make_target):
        target = make_target(mcu="stm32f103c8", source="b .")
        return target.peripheral("ADC1"), target.system

    def test_f1_calibration_bits_read_back_clear(self, make_target):
        """`CR2 |= RSTCAL; while (CR2 & RSTCAL);` -- and the same for CAL.

        Every F1 driver calibrates before its first conversion, so storing
        these two bits is an unconditional hang on the F1 boards.
        """
        adc, sysm = self._f1(make_target)
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON)
        for bit in (adc.CR2_RSTCAL, adc.CR2_CAL):
            adc.write(sysm, adc.OFF_CR2, adc.read(sysm, adc.OFF_CR2) | bit)
            assert not adc.read(sysm, adc.OFF_CR2) & bit

    def test_f1_second_adon_write_starts_a_conversion(self, make_target):
        """On F1 the first ADON write powers up; the second one converts."""
        adc, sysm = self._f1(make_target)
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON)
        assert not adc.read(sysm, adc.OFF_SR) & adc.SR_EOC, "power-up is not a start"
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON)
        assert adc.read(sysm, adc.OFF_SR) & adc.SR_EOC

    def test_f1_calibration_is_not_a_conversion(self, make_target):
        """The manual's condition: no *other* bit may change in the same write."""
        adc, sysm = self._f1(make_target)
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON)
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON | adc.CR2_CAL)
        assert not adc.read(sysm, adc.OFF_SR) & adc.SR_EOC

    def test_continuous_mode_keeps_eoc_set(self, make_target):
        """`while (!(SR & EOC)); v = DR;` in a loop, the continuous-mode idiom.

        Reading DR clears EOC, but the block has already begun the next
        conversion -- so the flag is back before firmware can look. Clearing
        it for good hangs the second iteration.
        """
        target = make_target(mcu="stm32f401rc", source="b .")
        adc, sysm = target.peripheral("ADC1"), target.system
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON | adc.CR2_CONT | (1 << 30))
        for _ in range(3):
            assert adc.read(sysm, adc.OFF_SR) & adc.SR_EOC
            adc.read(sysm, adc.OFF_DR)

    def test_single_mode_still_stops(self, make_target):
        """The other half of that rule: without CONT, one start is one sample."""
        target = make_target(mcu="stm32f401rc", source="b .")
        adc, sysm = target.peripheral("ADC1"), target.system
        adc.write(sysm, adc.OFF_CR2, adc.CR2_ADON | (1 << 30))
        adc.read(sysm, adc.OFF_DR)
        assert not adc.read(sysm, adc.OFF_SR) & adc.SR_EOC


class TestStandardPeripheralLibraryEvents:
    """`I2C_CheckEvent`, which is how ST's own driver waits on this bus.

    It reads SR1, then SR2, combines them into
    `lastevent = SR1 | (SR2 << 16)` masked to 24 bits, and compares against a
    composite constant. Two things follow, and missing either one hangs any
    firmware built on the standard peripheral library:

    * every bit of the event must be visible in **one** SR1/SR2 pair, because
    * that same pair is what clears ADDR -- so there is exactly one read in
      which ADDR can ever be seen, and no second chance.

    SR1 must report ADDR together with TXE, or `MASTER_TRANSMITTER_MODE_SELECTED`
    is unobservable: the SR2 read in the same check takes ADDR away for good.
    """

    # ST SPL constants, from stm32f4xx_i2c.h.
    MASTER_MODE_SELECT = 0x0003_0001               # BUSY|MSL|SB
    MASTER_TRANSMITTER_MODE_SELECTED = 0x0007_0082  # BUSY|MSL|ADDR|TXE|TRA
    MASTER_RECEIVER_MODE_SELECTED = 0x0003_0002     # BUSY|MSL|ADDR
    MASTER_BYTE_TRANSMITTED = 0x0007_0084           # BUSY|MSL|TRA|TXE|BTF

    @pytest.fixture
    def bus(self, make_target):
        target = make_target(
            devices={"i2c_eeprom": [{"peripheral": "I2C1", "address": 0x50,
                                     "size": 0x100, "addr_bytes": 1}]},
            source="b .",
        )
        return target.peripheral("I2C1"), target.system

    def _check_event(self, i2c, sysm):
        """Exactly what I2C_CheckEvent does, side effects included."""
        sr1 = i2c.read(sysm, i2c.OFF_SR1)
        sr2 = i2c.read(sysm, i2c.OFF_SR2)
        return (sr1 | (sr2 << 16)) & 0x00FF_FFFF

    def test_master_mode_select_after_start(self, bus):
        i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        assert self._check_event(i2c, sysm) == self.MASTER_MODE_SELECT

    def test_transmitter_mode_selected_is_observable(self, bus):
        """The bug: this is the only call in which ADDR is ever visible."""
        i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        self._check_event(i2c, sysm)
        i2c.write(sysm, i2c.OFF_DR, 0x50 << 1)          # address, writing
        assert self._check_event(i2c, sysm) == self.MASTER_TRANSMITTER_MODE_SELECTED

    def test_receiver_mode_selected_is_observable(self, bus):
        i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        self._check_event(i2c, sysm)
        i2c.write(sysm, i2c.OFF_DR, (0x50 << 1) | 1)    # address, reading
        assert self._check_event(i2c, sysm) == self.MASTER_RECEIVER_MODE_SELECTED

    def test_addr_is_gone_after_that_one_read(self, bus):
        """Which is why the event has to be complete the first time."""
        i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        self._check_event(i2c, sysm)
        i2c.write(sysm, i2c.OFF_DR, 0x50 << 1)
        self._check_event(i2c, sysm)
        assert not self._check_event(i2c, sysm) & i2c.SR1_ADDR

    def test_byte_transmitted_once_in_the_data_phase(self, bus):
        """And the data-phase event stays distinct from the address one --
        setting BTF during ADDR would make this indistinguishable."""
        i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        self._check_event(i2c, sysm)
        i2c.write(sysm, i2c.OFF_DR, 0x50 << 1)
        addressed = self._check_event(i2c, sysm)
        assert addressed == self.MASTER_TRANSMITTER_MODE_SELECTED
        assert addressed != self.MASTER_BYTE_TRANSMITTED
        i2c.write(sysm, i2c.OFF_DR, 0x00)               # a data byte
        assert self._check_event(i2c, sysm) == self.MASTER_BYTE_TRANSMITTED


class TestStopDuringARead:
    """A STOP requested mid-read must not discard the byte in flight.

    ST's single-byte receive, which is what every driver for this part does:

        I2C_AcknowledgeConfig(I2Cx, DISABLE);
        I2C_GenerateSTOP(I2Cx, ENABLE);
        while (!I2C_CheckEvent(I2Cx, I2C_EVENT_MASTER_BYTE_RECEIVED));
        data = I2C_ReceiveData(I2Cx);

    STOP is asked for *before* the byte is read, because on hardware the
    condition is generated after the transfer in progress completes and RXNE
    still sets for that byte. Tearing the transfer down on the STOP write
    left RXNE permanently clear, so the wait spun for ever.
    """

    SR1_RXNE = 1 << 6
    MASTER_BYTE_RECEIVED = 0x0003_0040

    @pytest.fixture
    def bus(self, make_target):
        target = make_target(
            devices={"i2c_eeprom": [{"peripheral": "I2C1", "address": 0x50,
                                     "size": 0x100, "addr_bytes": 1}]},
            source="b .",
        )
        i2c = target.peripheral("I2C1")
        eeprom = target.machine.devices.find_serial("I2C1")
        eeprom.data[0x08] = 0xA5
        return target, i2c, target.system

    def _address_for_read(self, i2c, sysm):
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_ACK | i2c.CR1_START)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.write(sysm, i2c.OFF_DR, 0x50 << 1)          # write, to set the pointer
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.read(sysm, i2c.OFF_SR2)
        i2c.write(sysm, i2c.OFF_DR, 0x08)               # word address
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_ACK | i2c.CR1_START)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.write(sysm, i2c.OFF_DR, (0x50 << 1) | 1)    # re-address for reading
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.read(sysm, i2c.OFF_SR2)

    def test_rxne_still_arrives_after_stop_is_requested(self, bus):
        _, i2c, sysm = bus
        self._address_for_read(i2c, sysm)
        # Clear ACK and request STOP *before* reading, as the driver does.
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)
        assert i2c.read(sysm, i2c.OFF_SR1) & self.SR1_RXNE, (
            "RXNE never set after STOP, so the driver's wait loop cannot end"
        )

    def test_the_event_the_driver_waits_on_matches(self, bus):
        _, i2c, sysm = bus
        self._address_for_read(i2c, sysm)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)
        sr1 = i2c.read(sysm, i2c.OFF_SR1)
        sr2 = i2c.read(sysm, i2c.OFF_SR2)
        event = (sr1 | (sr2 << 16)) & 0x00FF_FFFF
        assert event & self.MASTER_BYTE_RECEIVED == self.MASTER_BYTE_RECEIVED

    def test_the_byte_is_the_right_one(self, bus):
        _, i2c, sysm = bus
        self._address_for_read(i2c, sysm)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)
        i2c.read(sysm, i2c.OFF_SR1)
        assert i2c.read(sysm, i2c.OFF_DR) == 0xA5

    def test_the_stop_lands_once_the_byte_is_read(self, bus):
        """Deferred, not cancelled: the bus must be idle afterwards or the
        next START would look like a repeated one."""
        from stm32emu.peripherals.i2c import State

        _, i2c, sysm = bus
        self._address_for_read(i2c, sysm)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)
        i2c.read(sysm, i2c.OFF_DR)
        assert i2c.state == State.IDLE
        assert not i2c.read(sysm, i2c.OFF_SR2) & i2c.SR2_BUSY

    def test_a_stop_while_writing_is_immediate(self, bus):
        """Only the read direction defers; a write has nothing in flight."""
        from stm32emu.peripherals.i2c import State

        _, i2c, sysm = bus
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.write(sysm, i2c.OFF_DR, 0x50 << 1)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.read(sysm, i2c.OFF_SR2)
        i2c.write(sysm, i2c.OFF_DR, 0x00)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)
        assert i2c.state == State.IDLE

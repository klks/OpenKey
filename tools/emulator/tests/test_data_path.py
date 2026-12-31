# SPDX-License-Identifier: GPL-3.0-or-later
"""DMA, I2C, SPI, bit-banged SPI, GPIO, timer and ADC behaviour checked
against RM0008/RM0090 -- each test is a case the review reproduced going
wrong, with the expected value taken from the manual, not the emulator."""

from __future__ import annotations

from types import SimpleNamespace

import pytest

from stm32emu.peripherals.core import EXC_IRQ0
from stm32emu.peripherals.dma import _collect_irqs

# F1 addresses (RM0008).
DMA1 = 0x4002_0000
ADC1_DR = 0x4001_244C
GPIOA_BSRR = 0x4001_0810
TIM2_CCR1 = 0x4000_0034
USART1 = 0x4001_3800
I2C1 = 0x4000_5400
SPI1_DR_F4 = 0x4001_300C
RAM = 0x2000_0400


def w(target, addr, value, size=4):
    target.machine.bus.write(target.system, addr, size, value)


def r(target, addr, size=4):
    return target.machine.bus.read(target.system, addr, size)


def f1_channel(target, ch, *, par, mar, count, ccr):
    """Program DMA1 channel `ch` (1-based) and enable it last."""
    base = DMA1 + 0x08 + (ch - 1) * 0x14
    w(target, base + 0x08, par)
    w(target, base + 0x0C, mar)
    w(target, base + 0x04, count)
    w(target, base + 0x00, ccr)
    return base


MINC, PINC, DIR, CIRC, TCIE, HTIE, EN = 1 << 7, 1 << 6, 1 << 4, 1 << 5, 1 << 1, 1 << 2, 1
P16, M16, P32, M32 = 1 << 8, 1 << 10, 2 << 8, 2 << 10


class TestDmaWidth:
    def test_adc_samples_arrive_as_halfwords(self, make_target):
        target = make_target()
        w(target, 0x4001_2408, 1 | (1 << 8))            # ADC1 CR2: ADON, DMA
        f1_channel(target, 1, par=ADC1_DR, mar=RAM, count=2, ccr=P16 | M16 | MINC | EN)
        assert target.read(RAM, 4) == bytes.fromhex("00080008")

    def test_a_word_to_bsrr_resets_the_pin(self, make_target):
        target = make_target()
        gpio = target.peripheral("GPIOA")
        gpio.odr = 1
        target.write_u32(RAM, 0x0001_0000)              # BR0
        f1_channel(target, 2, par=GPIOA_BSRR, mar=RAM, count=1,
                   ccr=P32 | M32 | DIR | EN)
        assert gpio.odr & 1 == 0

    def test_a_halfword_reaches_a_timer_ccr_whole(self, make_target):
        target = make_target()
        target.write(RAM, (0x1234).to_bytes(2, "little"))
        f1_channel(target, 2, par=TIM2_CCR1, mar=RAM, count=1, ccr=P16 | M16 | DIR | EN)
        assert target.peripheral("TIM2").ccr[0] == 0x1234


class TestDmaFlagsAndModes:
    def test_cgif_clears_every_flag_of_its_channel(self, make_target):
        target = make_target()
        dma = target.peripheral("DMA1")
        dma.isr = 0xF | (0xF << 4)
        w(target, DMA1 + 0x04, 1)                       # CGIF1
        assert dma.isr == 0xF << 4

    def test_f1_mem2mem_with_dir_reads_from_cmar(self, make_target):
        target = make_target()
        target.write(RAM, b"abcd")
        f1_channel(target, 1, par=RAM + 0x100, mar=RAM, count=4,
                   ccr=(1 << 14) | DIR | MINC | PINC | EN)
        assert target.read(RAM + 0x100, 4) == b"abcd"
        assert target.read(RAM, 4) == b"abcd", "the source was overwritten"

    def test_rewriting_ccr_does_not_restart_a_channel(self, make_target):
        target = make_target()
        w(target, USART1 + 0x14, 1 << 7)                # DMAT
        base = f1_channel(target, 4, par=USART1 + 4, mar=RAM, count=2,
                          ccr=DIR | MINC | CIRC | EN)
        usart = target.peripheral("USART1")
        sent = usart.tx_count
        w(target, base, DIR | MINC | CIRC | TCIE | EN)  # read-modify-write
        assert usart.tx_count == sent

    def test_nothing_behind_the_address_is_a_transfer_error(self, make_target):
        target = make_target()
        base = f1_channel(target, 1, par=0x4000_7C00, mar=RAM, count=4,
                          ccr=DIR | MINC | EN)
        isr = target.peripheral("DMA1").isr
        assert isr & 0b1000 and not isr & 0b0010, "TEIF, not TCIF"
        assert not r(target, base) & EN, "the channel is disabled"

    def test_shared_dma2_channel4_5_vector(self):
        svd = SimpleNamespace(interrupts=[SimpleNamespace(name="DMA2_Channel4_5", value=59),
                                          SimpleNamespace(name="DMA2_Channel3", value=58)])
        irqs = _collect_irqs(svd, 7)
        assert irqs[3] == irqs[4] == 59
        assert irqs[2] == 58


class TestPacedReceive:
    def _usart_rx(self, target, count, ccr_extra=0):
        w(target, USART1 + 0x14, 1 << 6)               # DMAR
        return f1_channel(target, 5, par=USART1 + 4, mar=RAM, count=count,
                          ccr=MINC | ccr_extra | EN)

    def test_nothing_arrived_nothing_transferred(self, make_target):
        target = make_target()
        target.write(RAM, b"\xaa" * 4)
        base = self._usart_rx(target, 4)
        assert r(target, base + 4) == 4, "a receive DMA completed with no data"
        assert target.read(RAM, 4) == b"\xaa" * 4

    def test_bytes_are_taken_as_they_arrive(self, make_target):
        target = make_target()
        base = self._usart_rx(target, 4)
        usart = target.peripheral("USART1")
        for byte in b"hi":
            usart.push_rx(byte)
        target.machine.dma_kick(target.system)
        assert target.read(RAM, 2) == b"hi"
        assert r(target, base + 4) == 2
        isr = target.peripheral("DMA1").isr >> 16
        assert isr & 4 and not isr & 2, "HTIF at half, no TCIF yet"

    def test_circular_receive_wraps(self, make_target):
        target = make_target()
        base = self._usart_rx(target, 4, CIRC | HTIE)
        usart = target.peripheral("USART1")
        for byte in b"abcdef":
            usart.push_rx(byte)
            target.machine.dma_kick(target.system)
        assert target.read(RAM, 4) == b"efcd"
        assert r(target, base + 4) == 2
        assert r(target, base) & EN, "circular channel stays enabled"

    def test_idle_after_a_burst(self, make_target):
        target = make_target()
        self._usart_rx(target, 8)
        usart = target.peripheral("USART1")
        usart.push_rx(0x41)
        target.machine.dma_kick(target.system)
        assert r(target, USART1) & (1 << 4), "IDLE not set once the line went quiet"
        r(target, USART1 + 4)                           # SR then DR clears it
        assert not r(target, USART1) & (1 << 4)

    def test_tx_waits_for_its_request(self, make_target):
        target = make_target()
        target.write(RAM, b"go")
        f1_channel(target, 4, par=USART1 + 4, mar=RAM, count=2, ccr=DIR | MINC | EN)
        usart = target.peripheral("USART1")
        assert usart.tx_count == 0, "sent without CR3.DMAT"
        w(target, USART1 + 0x14, 1 << 7)
        assert usart.tx_count == 2


class TestSpi:
    def test_transmit_receive_dma_reads_the_jedec_id(self, make_target):
        target = make_target(
            mcu="stm32f407vg",
            devices={"spi_flash": [{"peripheral": "SPI1", "jedec_id": 0xEF4016,
                                    "size": 0x1000}]},
        )
        dma2 = 0x4002_6400
        target.write(RAM, bytes([0x9F, 0, 0, 0]))
        w(target, 0x4001_3000, 1 << 6 | 1 << 2)         # SPE, master
        w(target, 0x4001_3004, 1)                       # RXDMAEN
        rx, tx = dma2 + 0x10 + 0 * 0x18, dma2 + 0x10 + 3 * 0x18
        for stream, cr, mem in ((rx, 0, RAM + 0x10), (tx, 1 << 6, RAM)):
            w(target, stream + 0x08, SPI1_DR_F4)
            w(target, stream + 0x0C, mem)
            w(target, stream + 0x04, 4)
            w(target, stream, cr | (1 << 10) | 1)       # MINC, EN
        w(target, 0x4001_3004, 3)                       # + TXDMAEN
        assert target.read(RAM + 0x10, 4) == bytes([0xFF, 0xEF, 0x40, 0x16])

    def test_overrun_keeps_the_first_frame(self, make_target):
        target = make_target()
        spi = target.peripheral("SPI1")
        for byte in (1, 2, 3):
            w(target, spi.base + spi.OFF_DR, byte)
        assert len(spi.rx) == 1
        assert r(target, spi.base + spi.OFF_SR) & spi.SR_OVR
        r(target, spi.base + spi.OFF_DR)                # HAL's clear: DR, SR
        r(target, spi.base + spi.OFF_SR)
        assert not r(target, spi.base + spi.OFF_SR) & (spi.SR_OVR | spi.SR_RXNE)


class TestI2c:
    @pytest.fixture
    def eeprom_target(self, make_target):
        target = make_target(devices={"i2c_eeprom": [
            {"peripheral": "I2C1", "address": 0x50, "size": 256, "addr_bytes": 1}]})
        eeprom = target.machine.devices.find_serial("I2C1")
        eeprom.data[0x10:0x12] = b"\x5a\xa5"
        return target

    def _start(self, target):
        w(target, I2C1, 1 | (1 << 8) | (1 << 10))       # PE, START, ACK
        assert r(target, I2C1 + 0x14) & 1               # SB

    def _address(self, target, byte):
        w(target, I2C1 + 0x10, byte)
        sr1 = r(target, I2C1 + 0x14)
        r(target, I2C1 + 0x18)
        return sr1

    def test_hal_two_byte_read_waits_on_btf(self, eeprom_target):
        target = eeprom_target
        self._start(target)
        self._address(target, 0xA0)
        w(target, I2C1 + 0x10, 0x10)                    # word address
        self._start(target)
        self._address(target, 0xA1)
        assert r(target, I2C1 + 0x14) & (1 << 2), "BTF never set on receive"
        w(target, I2C1, 1 | (1 << 9))                   # STOP
        assert (r(target, I2C1 + 0x10), r(target, I2C1 + 0x10)) == (0x5A, 0xA5)

    def test_an_absent_address_is_not_acknowledged(self, eeprom_target):
        target = eeprom_target
        self._start(target)
        sr1 = self._address(target, 0x3C << 1)
        assert sr1 & (1 << 10), "AF not set"
        assert not sr1 & (1 << 1), "ADDR set for a device that is not there"


class TestSoftwareSpiMiso:
    def test_a_bit_banged_jedec_read(self, make_target):
        target = make_target(
            peripherals={"software_spi": [
                {"name": "SW_SPI", "cs": "PA4", "clk": "PA5", "mosi": "PA7", "miso": "PA6"}]},
            devices={"spi_flash": [{"peripheral": "SW_SPI", "jedec_id": 0xEF4016,
                                    "size": 0x1000}]},
        )
        sysm, bus = target.system, target.machine.gpio
        sw = target.machine.software_spi[0]
        bus.pin_driven(sysm, 0, 4, False)

        def xfer(out: int) -> int:
            got = 0
            for bit in range(7, -1, -1):
                bus.pin_driven(sysm, 0, 7, bool(out >> bit & 1))
                bus.pin_driven(sysm, 0, 5, True)        # mode 0: sample on rise
                got = (got << 1) | sw.on_miso(sysm)
                bus.pin_driven(sysm, 0, 5, False)
            return got

        replies = [xfer(b) for b in (0x9F, 0, 0, 0)]
        assert replies[1:] == [0xEF, 0x40, 0x16]


class TestGpio:
    GPIOB = 0x4002_0400                                  # F4

    def test_a_direction_change_moves_the_pin(self, make_target):
        target = make_target(mcu="stm32f407vg")
        w(target, self.GPIOB + 0x0C, 1)                  # PUPDR: PB0 pull-up
        seen = []
        target.machine.gpio.add_write_callback(1, 0, lambda sys, level: seen.append(level))
        w(target, self.GPIOB + 0x00, 1)                  # MODER: output (ODR=0)
        w(target, self.GPIOB + 0x00, 0)                  # back to input
        assert seen == [False, True]

    def test_driving_a_pulled_up_pin_high_is_not_an_edge(self, make_target):
        target = make_target(mcu="stm32f407vg")
        w(target, self.GPIOB + 0x0C, 1)                  # pull-up
        edges = []
        target.machine.gpio.add_listener(lambda sys, p, pin, level: edges.append(level))
        bus = target.machine.gpio
        bus.set_input(target.system, 1, 0, True)
        assert edges == []
        bus.set_input(target.system, 1, 0, False)
        bus.release_input(target.system, 1, 0)
        assert edges == [False, True], "a key release on a pulled-up pin is a rising edge"


class TestTimer:
    def _timer(self, make_target):
        target = make_target()
        return target, target.peripheral("TIM3")

    def test_urs_suppresses_the_ug_interrupt_flag(self, make_target):
        target, tim = self._timer(make_target)
        w(target, tim.base, tim.CR1_URS)
        w(target, tim.base + tim.OFF_EGR, 1)
        assert not tim.sr & tim.SR_UIF

    def test_down_counting(self, make_target):
        target, tim = self._timer(make_target)
        tim.arr, tim.cnt = 1000, 500
        tim.cr1 = tim.CR1_CEN | tim.CR1_DIR
        tim.tick(target.system, 10)
        assert tim.cnt == 490
        tim.tick(target.system, 500)
        assert tim.cnt == 991 and tim.sr & tim.SR_UIF, "underflow reloads ARR"

    def test_compare_flag_before_the_wrap(self, make_target):
        target, tim = self._timer(make_target)
        tim.arr, tim.ccr[0] = 1000, 30
        tim.cr1 = tim.CR1_CEN
        tim.tick(target.system, 50)
        assert tim.sr & (1 << 1), "CC1IF waited for the wrap"
        assert not tim.sr & (1 << 2), "CC2 (CCR=0) was not passed"

    def test_input_capture_channel_raises_no_compare_flag(self, make_target):
        target, tim = self._timer(make_target)
        tim.arr, tim.ccr[0], tim.ccmr1 = 100, 10, 0b01    # CC1S = input
        tim.cr1 = tim.CR1_CEN
        tim.tick(target.system, 250)
        assert not tim.sr & (1 << 1)

    def test_repetition_counter(self, make_target):
        target = make_target()
        tim = target.peripheral("TIM1")
        tim.arr = 9
        w(target, tim.base + tim.OFF_RCR, 2)            # an update every 3 overflows
        tim.cr1 = tim.CR1_CEN
        tim.tick(target.system, 20)
        assert not tim.sr & tim.SR_UIF
        tim.tick(target.system, 10)
        assert tim.sr & tim.SR_UIF and tim.updates == 1

    def test_one_pulse_stops_with_the_counter_reloaded(self, make_target):
        target, tim = self._timer(make_target)
        tim.arr = 99
        tim.cr1 = tim.CR1_CEN | tim.CR1_OPM
        tim.tick(target.system, 150)
        assert not tim.cr1 & tim.CR1_CEN
        assert tim.cnt == 0 and tim.updates == 1

    def test_center_aligned(self, make_target):
        target, tim = self._timer(make_target)
        tim.arr = 100
        tim.cr1 = tim.CR1_CEN | (1 << 5)                 # CMS = 01
        tim.tick(target.system, 150)
        assert tim.cnt == 50
        assert tim.cr1 & tim.CR1_DIR, "DIR reports counting down"
        assert tim.updates == 1                          # the overflow at ARR


class TestAdc:
    def test_scan_walks_the_sequence(self, make_target):
        target = make_target()
        adc = target.peripheral("ADC1")
        adc.channels = {1: 100, 2: 200, 3: 300}
        w(target, adc.base + adc.OFF_SQR1, 2 << 20)               # three conversions
        w(target, adc.base + adc.OFF_SQR3, 1 | (2 << 5) | (3 << 10))
        w(target, adc.base + adc.OFF_CR1, adc.CR1_SCAN)
        w(target, adc.base + adc.OFF_CR2, 1)
        w(target, adc.base + adc.OFF_CR2, 1)                      # F1: second ADON starts
        got = [r(target, adc.base + adc.OFF_DR) for _ in range(4)]
        assert got == [100, 200, 300, 100]

    def test_eocie_raises_the_adc_interrupt(self, make_target):
        target = make_target()
        adc = target.peripheral("ADC1")
        w(target, adc.base + adc.OFF_CR1, adc.CR1_EOCIE)
        w(target, adc.base + adc.OFF_CR2, 1)
        w(target, adc.base + adc.OFF_CR2, 1)
        assert target.machine.nvic.pending & (1 << (EXC_IRQ0 + adc.irq))

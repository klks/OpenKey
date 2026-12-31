# SPDX-License-Identifier: GPL-3.0-or-later
"""The passive bus listener: what was said on a bus, without reading `-vv` prose
or writing a throwaway script.
"""

from __future__ import annotations

import pytest


class TestI2cSpy:
    @pytest.fixture
    def spied(self, make_target):
        target = make_target(
            devices={
                "i2c_eeprom": [{"peripheral": "I2C1", "address": 0x50,
                                "size": 0x100, "addr_bytes": 1}],
                "bus_spy": [{"peripheral": "I2C1", "name": "watcher"}],
            },
            source="b .",
        )
        return target, target.peripheral("I2C1"), target.system

    def _write(self, i2c, sysm, address, data):
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.write(sysm, i2c.OFF_DR, address << 1)
        i2c.read(sysm, i2c.OFF_SR1)
        i2c.read(sysm, i2c.OFF_SR2)
        for byte in data:
            i2c.write(sysm, i2c.OFF_DR, byte)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)

    def test_the_device_and_the_bytes_are_recorded(self, spied):
        target, i2c, sysm = spied
        self._write(i2c, sysm, 0x50, [0x08, 0xAB])
        spy = target.spy("I2C1")
        assert len(spy.transactions) == 1
        transaction = spy.last
        assert transaction.address == 0x50
        assert transaction.reading is False
        assert bytes(transaction.mosi) == b"\x08\xab"

    def test_it_does_not_answer_the_bus(self, spied):
        """Passive: attaching one must not change what the firmware sees."""
        target, i2c, sysm = spied
        self._write(i2c, sysm, 0x50, [0x08, 0xAB])
        eeprom = target.machine.devices.find_serial("I2C1")
        assert eeprom.data[0x08] == 0xAB, "the real device still got the write"

    def test_traffic_to_a_device_that_is_not_there_is_still_seen(self, make_target):
        """The case it is most useful for. A board addressing a chip nobody
        declared shows as a transaction that no one answered, rather than one
        line of prose at -vv."""
        target = make_target(
            devices={"bus_spy": [{"peripheral": "I2C1"}]},
            source="b .",
        )
        i2c, sysm = target.peripheral("I2C1"), target.system
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_START)
        i2c.write(sysm, i2c.OFF_DR, 0x68 << 1)
        i2c.write(sysm, i2c.OFF_CR1, i2c.CR1_PE | i2c.CR1_STOP)

        spy = target.spy("I2C1")
        assert spy.last is not None, "nothing recorded for an absent device"
        assert spy.last.address == 0x68

    def test_transactions_can_be_filtered_by_address(self, spied):
        target, i2c, sysm = spied
        self._write(i2c, sysm, 0x50, [0x01])
        self._write(i2c, sysm, 0x51, [0x02])
        spy = target.spy("I2C1")
        assert len(spy.to(0x50)) == 1
        assert len(spy.to(0x51)) == 1

    def test_the_capacity_is_bounded(self, make_target):
        target = make_target(
            devices={
                "i2c_eeprom": [{"peripheral": "I2C1", "address": 0x50,
                                "size": 0x100, "addr_bytes": 1}],
                "bus_spy": [{"peripheral": "I2C1", "capacity": 4}],
            },
            source="b .",
        )
        i2c, sysm = target.peripheral("I2C1"), target.system
        for i in range(10):
            self._write(i2c, sysm, 0x50, [i])
        spy = target.spy("I2C1")
        assert len(spy.transactions) == 4, "the deque must cap"
        assert spy.frames == 10, "but the total is still counted"


class TestSpiSpy:
    @pytest.fixture
    def spied(self, make_target):
        target = make_target(
            devices={
                "spi_flash": [{"peripheral": "SPI1", "jedec_id": 0xEF4016,
                               "size": 0x10000}],
                "bus_spy": [{"peripheral": "SPI1"}],
            },
            source="b .",
        )
        return target, target.peripheral("SPI1"), target.system

    def test_both_directions_are_captured(self, spied):
        target, spi, sysm = spied
        flash = target.machine.devices.find_serial("SPI1")
        flash.chip_select(sysm, True)
        spi.write(sysm, spi.OFF_CR1, 1 << 6)
        for byte in (0x9F, 0x00, 0x00, 0x00):
            spi.write(sysm, spi.OFF_DR, byte)
            spi.read(sysm, spi.OFF_DR)

        spy = target.spy("SPI1")
        transaction = spy.last
        assert bytes(transaction.mosi) == b"\x9f\x00\x00\x00"
        # The JEDEC id comes back in the three slots after the command.
        assert bytes(transaction.miso)[1:] == b"\xef\x40\x16"

    def test_a_dma_burst_is_recorded_like_any_other(self, spied):
        """Bytes are captured where every path converges, so a DMA transfer
        is not a blind spot."""
        target, spi, sysm = spied
        flash = target.machine.devices.find_serial("SPI1")
        flash.chip_select(sysm, True)
        spi.write(sysm, spi.OFF_CR1, 1 << 6)
        spi.write_dma(sysm, spi.OFF_DR, [0x06, 0x02, 0x00], 1)

        spy = target.spy("SPI1")
        assert bytes(spy.last.mosi) == b"\x06\x02\x00"

    def test_an_unknown_bus_says_what_is_declared(self, make_target):
        target = make_target(
            devices={"bus_spy": [{"peripheral": "SPI1"}]}, source="b ."
        )
        with pytest.raises(KeyError, match="SPI1"):
            target.spy("I2C2")

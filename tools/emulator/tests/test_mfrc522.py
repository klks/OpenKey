# SPDX-License-Identifier: GPL-3.0-or-later
"""MFRC522 reader and the ISO14443-A card it talks to."""

from __future__ import annotations

import pytest

from stm32emu.config import Mfrc522Config
from stm32emu.devices.mfrc522 import (
    CMD_CALCCRC,
    CMD_SOFTRESET,
    CMD_TRANSCEIVE,
    IRQ_IDLE,
    IRQ_RX,
    IRQ_TIMER,
    PICC_HLTA,
    PICC_REQA,
    PICC_SEL_CL1,
    PICC_WUPA,
    BitFramingReg,
    ComIrqReg,
    CommandReg,
    CRCResultRegH,
    CRCResultRegL,
    DivIrqReg,
    FIFODataReg,
    FIFOLevelReg,
    Mfrc522,
    Picc,
    RxModeReg,
    TxControlReg,
    VersionReg,
    crc_a,
)
from stm32emu.peripherals.gpio import GpioBus


def make_pcd(**kwargs) -> Mfrc522:
    cfg = Mfrc522Config(peripheral="SPI2", name="PCD1", **kwargs)
    return Mfrc522(cfg, GpioBus())


class TestCrcA:
    def test_catalogue_check_value(self):
        """CRC-16/ISO-IEC-14443-3-A has a published check value: the CRC of
        the ASCII string "123456789" is 0xBF05. We emit low byte first, as it
        goes on the wire."""
        result = crc_a(b"123456789")
        assert (result[1] << 8) | result[0] == 0xBF05

    def test_matches_a_bitwise_reference(self):
        """Cross-check the byte-wise form against a plain bit-at-a-time CRC.

        The catalogue lists init=0xC6C6 in the non-reflected domain; this is a
        reflected algorithm (refin/refout true), so the bitwise form starts
        from reflect16(0xC6C6) = 0x6363 and uses the reversed polynomial.
        """

        def reference(data: bytes) -> int:
            crc = 0x6363
            for byte in data:
                crc ^= byte
                for _ in range(8):
                    crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
            return crc & 0xFFFF

        for sample in (b"", b"\x00", b"\x26", b"\x93\x70\x04\xa1\xb2\xc3\xd4", b"123456789"):
            got = crc_a(sample)
            assert (got[1] << 8) | got[0] == reference(sample), sample

    def test_is_order_sensitive(self):
        assert crc_a(b"\x01\x02") != crc_a(b"\x02\x01")

    def test_is_deterministic_and_order_sensitive(self):
        assert crc_a(b"\x01\x02") == crc_a(b"\x01\x02")
        assert crc_a(b"\x01\x02") != crc_a(b"\x02\x01")


class TestSpiProtocol:
    """Read sends (reg<<1)|0x80 twice and takes the second byte; write sends
    reg<<1 then the value. Matches the model's wire protocol."""

    def _read(self, pcd: Mfrc522, reg: int) -> int:
        pcd.chip_select(None, True)
        addr = ((reg << 1) & 0x7E) | 0x80
        pcd.xfer(None, addr)                      # address phase
        value = pcd.xfer(None, addr)              # value arrives here
        pcd.chip_select(None, False)
        return value

    def _write(self, pcd: Mfrc522, reg: int, value: int) -> None:
        pcd.chip_select(None, True)
        pcd.xfer(None, (reg << 1) & 0x7E)
        pcd.xfer(None, value)
        pcd.chip_select(None, False)

    def test_version_register(self):
        pcd = make_pcd()
        assert self._read(pcd, VersionReg) == 0x92, "drivers gate on VersionReg"

    def test_version_is_configurable(self):
        assert self._read(make_pcd(version=0x91), VersionReg) == 0x91

    def test_address_phase_returns_a_dummy_byte(self):
        pcd = make_pcd()
        pcd.chip_select(None, True)
        assert pcd.xfer(None, (VersionReg << 1) | 0x80) == 0x00
        assert pcd.xfer(None, (VersionReg << 1) | 0x80) == 0x92

    def test_write_then_read_roundtrip(self):
        pcd = make_pcd()
        self._write(pcd, TxControlReg, 0x83)
        assert self._read(pcd, TxControlReg) == 0x83

    def test_chip_select_resets_the_phase(self):
        pcd = make_pcd()
        pcd.chip_select(None, True)
        pcd.xfer(None, (TxControlReg << 1))       # start a write, abandon it
        pcd.chip_select(None, False)
        assert self._read(pcd, VersionReg) == 0x92

    def test_fifo_burst_write_and_read(self):
        pcd = make_pcd()
        pcd.chip_select(None, True)
        pcd.xfer(None, (FIFODataReg << 1) & 0x7E)
        for b in b"\x11\x22\x33":
            pcd.xfer(None, b)
        pcd.chip_select(None, False)
        assert self._read(pcd, FIFOLevelReg) == 3

        pcd.chip_select(None, True)
        addr = ((FIFODataReg << 1) & 0x7E) | 0x80
        pcd.xfer(None, addr)
        got = bytes(pcd.xfer(None, addr) for _ in range(3))
        pcd.chip_select(None, False)
        assert got == b"\x11\x22\x33"

    def test_flush_buffer(self):
        pcd = make_pcd()
        pcd.fifo.extend(b"abc")
        self._write(pcd, FIFOLevelReg, 0x80)
        assert self._read(pcd, FIFOLevelReg) == 0

    def test_soft_reset_clears_state(self):
        pcd = make_pcd()
        self._write(pcd, TxControlReg, 0x83)
        pcd.fifo.extend(b"junk")
        self._write(pcd, CommandReg, CMD_SOFTRESET)
        assert pcd.regs[TxControlReg] == 0
        assert not pcd.fifo
        assert self._read(pcd, VersionReg) == 0x92, "version survives reset"

    def test_irq_register_is_set1_or_clear(self):
        pcd = make_pcd()
        self._write(pcd, ComIrqReg, 0x80 | IRQ_RX)     # Set1: set RxIRq
        assert pcd.regs[ComIrqReg] & IRQ_RX
        self._write(pcd, ComIrqReg, IRQ_RX)            # clear it
        assert not pcd.regs[ComIrqReg] & IRQ_RX

    def test_calc_crc(self):
        pcd = make_pcd()
        pcd.fifo.extend(b"\x93\x70")
        self._write(pcd, CommandReg, CMD_CALCCRC)
        expected = crc_a(b"\x93\x70")
        assert pcd.regs[CRCResultRegL] == expected[0]
        assert pcd.regs[CRCResultRegH] == expected[1]
        assert pcd.regs[DivIrqReg] & 0x04, "CRCIRq set"

    def test_power_down_pin(self):
        bus = GpioBus()
        pcd = Mfrc522(
            Mfrc522Config(peripheral="SPI2", name="PCD1", reset_pin="PB2"), bus
        )
        from stm32emu.util import parse_pin

        port, pin = parse_pin("PB2")
        bus.pin_driven(None, port, pin, False)         # NRSTPD low
        assert pcd.powered_down
        pcd.chip_select(None, True)
        assert pcd.xfer(None, (VersionReg << 1) | 0x80) == 0x00, "silent while down"
        bus.pin_driven(None, port, pin, True)
        assert not pcd.powered_down


class TestTransceive:
    """The sequence a real driver runs: flush, load, Transceive, StartSend."""

    def _run(self, pcd: Mfrc522, frame: bytes, tx_last_bits: int = 0) -> bytes:
        pcd.regs[TxControlReg] = 0x03                  # antenna on
        pcd.write_register(None, FIFOLevelReg, 0x80)   # flush
        for b in frame:
            pcd.write_register(None, FIFODataReg, b)
        pcd.write_register(None, CommandReg, CMD_TRANSCEIVE)
        pcd.write_register(None, BitFramingReg, 0x80 | tx_last_bits)
        return bytes(pcd.fifo)

    def test_reqa_returns_atqa(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        assert self._run(pcd, bytes([PICC_REQA]), tx_last_bits=7) == b"\x04\x00"
        assert pcd.regs[ComIrqReg] & IRQ_RX

    def test_no_card_times_out(self):
        pcd = make_pcd()                                # no uid configured
        assert self._run(pcd, bytes([PICC_REQA]), 7) == b""
        assert pcd.regs[ComIrqReg] & IRQ_TIMER, "driver sees a timer expiry"
        assert not pcd.regs[ComIrqReg] & IRQ_RX

    def test_antenna_off_means_no_answer(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        pcd.regs[TxControlReg] = 0x00
        pcd.write_register(None, FIFOLevelReg, 0x80)
        pcd.write_register(None, FIFODataReg, PICC_REQA)
        pcd.write_register(None, CommandReg, CMD_TRANSCEIVE)
        pcd.write_register(None, BitFramingReg, 0x87)
        assert pcd.regs[ComIrqReg] & IRQ_TIMER

    def test_removed_card_stops_answering(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        assert self._run(pcd, bytes([PICC_REQA]), 7) == b"\x04\x00"
        pcd.remove_card()
        assert self._run(pcd, bytes([PICC_REQA]), 7) == b""

    def test_full_anticollision_for_a_4_byte_uid(self):
        uid = b"\x04\xa1\xb2\xc3"
        pcd = make_pcd(uid=uid)

        assert self._run(pcd, bytes([PICC_REQA]), 7) == b"\x04\x00"

        bcc = uid[0] ^ uid[1] ^ uid[2] ^ uid[3]
        answer = self._run(pcd, bytes([PICC_SEL_CL1, 0x20]))
        assert answer == uid + bytes([bcc]), "anticollision hands out UID+BCC"

        select = bytes([PICC_SEL_CL1, 0x70]) + uid + bytes([bcc])
        answer = self._run(pcd, select + crc_a(select))
        assert answer[0] == 0x08, "SAK for Mifare Classic 1K"
        assert answer[1:3] == crc_a(answer[:1])
        assert pcd.card.selected

    def test_seven_byte_uid_cascades(self):
        uid = bytes([0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66])
        pcd = make_pcd(uid=uid, atqa=0x0044)

        assert self._run(pcd, bytes([PICC_REQA]), 7) == b"\x44\x00"

        # Level 1 presents the cascade tag plus the first three UID bytes.
        cl1 = self._run(pcd, bytes([PICC_SEL_CL1, 0x20]))
        assert cl1[:4] == bytes([0x88]) + uid[:3]

        select1 = bytes([PICC_SEL_CL1, 0x70]) + cl1
        sak1 = self._run(pcd, select1 + crc_a(select1))
        assert sak1[0] == 0x04, "cascade continues"

        # Level 2 presents the remaining four bytes.
        cl2 = self._run(pcd, bytes([0x95, 0x20]))
        assert cl2[:4] == uid[3:7]
        select2 = bytes([0x95, 0x70]) + cl2
        sak2 = self._run(pcd, select2 + crc_a(select2))
        assert sak2[0] == 0x08
        assert pcd.card.selected

    def test_halt_then_reqa_is_ignored_but_wupa_wakes(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        self._run(pcd, bytes([PICC_REQA]), 7)
        halt = bytes([PICC_HLTA, 0x00])
        assert self._run(pcd, halt + crc_a(halt)) == b"", "HLTA is answered with silence"
        assert self._run(pcd, bytes([PICC_REQA]), 7) == b"", "halted card ignores REQA"
        assert self._run(pcd, bytes([PICC_WUPA]), 7) == b"\x04\x00", "but WUPA wakes it"

    def test_rejects_a_select_for_a_different_uid(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        self._run(pcd, bytes([PICC_REQA]), 7)
        select = bytes([PICC_SEL_CL1, 0x70]) + b"\xde\xad\xbe\xef\x00"
        assert self._run(pcd, select + crc_a(select)) == b""


class TestTwoStageDriver:
    """Neither of these is visible to a driver that reads the FIFO immediately
    after StartSend."""

    def _send(self, pcd: Mfrc522, frame: bytes, tx_last_bits: int = 0) -> None:
        pcd.regs[TxControlReg] = 0x03
        pcd.write_register(None, FIFOLevelReg, 0x80)
        for b in frame:
            pcd.write_register(None, FIFODataReg, b)
        pcd.write_register(None, CommandReg, CMD_TRANSCEIVE)
        pcd.write_register(None, BitFramingReg, 0x80 | tx_last_bits)

    def test_idle_edge_survives_the_drivers_acknowledgement(self):
        """A transceive raises Rx then, a moment later, Idle.

        A driver may acknowledge the first edge by clearing ComIrq and then
        wait for the second before draining the FIFO. Raising both flags at one instant
        means the driver's own clear destroys the edge it is about to wait for,
        and it spins until its retry count runs out.
        """
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        self._send(pcd, bytes([PICC_REQA]), tx_last_bits=7)
        assert pcd.regs[ComIrqReg] & IRQ_RX, "first edge: data is in the FIFO"

        pcd.write_register(None, ComIrqReg, 0x7F)      # clear, Set1 low
        assert pcd.regs[ComIrqReg] & IRQ_IDLE, "second edge: command finished"

    def test_no_idle_edge_when_nothing_answered(self):
        """The deferred edge must not fabricate a completion out of a timeout."""
        pcd = make_pcd()                                # no card
        self._send(pcd, bytes([PICC_REQA]), tx_last_bits=7)
        pcd.write_register(None, ComIrqReg, 0x7F)
        assert pcd.regs[ComIrqReg] == 0

    def test_no_idle_edge_once_the_command_is_idle(self):
        """A driver that parks CommandReg at Idle has ended the transaction."""
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        self._send(pcd, bytes([PICC_REQA]), tx_last_bits=7)
        pcd.write_register(None, CommandReg, 0x00)
        pcd.write_register(None, ComIrqReg, 0x7F)
        assert pcd.regs[ComIrqReg] == 0

    def test_rx_crc_en_keeps_the_crc_out_of_the_fifo(self):
        """RxModeReg bit 7: the reader checks CRC_A and does not store it.

        With it set, a SELECT's reply is the one SAK byte. Leaving the two CRC
        bytes in makes every length check off by two, and a driver that
        requires an exact length rejects a perfectly good exchange.
        """
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        select = bytes([PICC_SEL_CL1, 0x70]) + b"\x04\xa1\xb2\xc3\x66"

        pcd.regs[RxModeReg] = 0x00
        self._send(pcd, select + crc_a(select))
        assert len(pcd.fifo) == 3, "CRC off: SAK plus the two CRC bytes"

        pcd.regs[RxModeReg] = 0x80
        self._send(pcd, select + crc_a(select))
        assert bytes(pcd.fifo) == b"\x08", "CRC on: the SAK alone"
        assert pcd.regs[FIFOLevelReg] == 1, "FIFOLevel tracks the stripped FIFO"


class TestPiccModel:
    def test_uid_length_is_validated(self):
        with pytest.raises(ValueError, match="4 or 7 bytes"):
            Picc(b"\x01\x02\x03")

    def test_present_card_swaps_the_uid(self):
        pcd = make_pcd(uid=b"\x04\xa1\xb2\xc3")
        pcd.present_card(b"\xaa\xbb\xcc\xdd")
        assert pcd.card.uid == b"\xaa\xbb\xcc\xdd"
        assert pcd.card.present


class TestOnTheBoard:
    """Both readers share SPI2 and must be told apart by chip select."""

    def test_two_pcds_on_one_bus(self, make_target):
        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            devices={
                "mfrc522": [
                    {"peripheral": "SPI2", "name": "PCD1", "cs_pin": "PB10",
                     "uid": "04a1b2c3"},
                    {"peripheral": "SPI2", "name": "PCD2", "cs_pin": "PA2",
                     "uid": "de305d54", "version": 0x91},
                ]
            },
        )
        spi = target.peripheral("SPI2")
        sysm = target.system
        bus = target.machine.gpio
        from stm32emu.util import parse_pin

        def select(pin: str, on: bool) -> None:
            port, num = parse_pin(pin)
            bus.pin_driven(sysm, port, num, not on)

        def read_version() -> int:
            addr = (0x37 << 1) | 0x80
            spi.write(sysm, 0x0C, addr)
            spi.read(sysm, 0x0C)
            spi.write(sysm, 0x0C, addr)
            return spi.read(sysm, 0x0C)

        select("PB10", True)
        assert read_version() == 0x92, "PCD1 answered"
        select("PB10", False)
        select("PA2", True)
        assert read_version() == 0x91, "PCD2 answered"

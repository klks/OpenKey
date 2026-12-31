# SPDX-License-Identifier: GPL-3.0-or-later
"""The emulated Mifare card must STORE blocks, not just keys.

THE BRACKET IS THE POINT.  Every case here asserts BOTH outcomes - the allowed
one and the refused one - because a driver that ignores the signal passes a
one-sided test.  A read after auth must return the block; a read WITHOUT auth
must be refused, and refused with SILENCE rather than a NAK, because that is
what a real card does when the reader is not in Crypto1 sync.
"""
from __future__ import annotations

from stm32emu.config import Mfrc522Config
from stm32emu.devices.mfrc522 import (
    CMD_TRANSCEIVE,
    PICC_ACK,
    PICC_READ,
    PICC_WRITE,
    BitFramingReg,
    CommandReg,
    ControlReg,
    Mfrc522,
    Picc,
    TxControlReg,
    crc_a,
)
from stm32emu.peripherals.gpio import GpioBus

BLOCK4 = bytes(range(16))


def _card():
    p = Picc(b"\xDE\xAD\xBE\xEF")
    p.present = True
    p.set_block(4, BLOCK4)
    return p


def test_read_after_auth_returns_the_block():
    p = _card()
    p.authenticated_sector = p.sector_of(4)
    got = p.transceive(bytes((PICC_READ, 4)), 0)
    assert got is not None, "an authenticated read must be answered"
    assert got[:16] == BLOCK4
    assert got[16:] == crc_a(BLOCK4), "the reply must carry a valid CRC_A"


def test_read_without_auth_is_SILENCE_not_a_nak():
    """The other half of the bracket, and the shape matters.

    A NAK would let firmware that mishandles a TIMEOUT still pass, because it
    would get *an answer*.  A real card out of Crypto1 sync says nothing.
    """
    p = _card()
    p.authenticated_sector = None
    assert p.transceive(bytes((PICC_READ, 4)), 0) is None


def test_auth_for_a_DIFFERENT_sector_does_not_open_this_one():
    p = _card()
    p.authenticated_sector = p.sector_of(4) + 1
    assert p.transceive(bytes((PICC_READ, 4)), 0) is None


def test_write_round_trip_two_phase():
    """WRITE is two frames on a real card, and both are modelled."""
    p = _card()
    p.authenticated_sector = p.sector_of(5)
    assert p.transceive(bytes((PICC_WRITE, 5)), 0) == bytes((PICC_ACK,))
    payload = bytes(range(0x10, 0x20))
    assert p.transceive(payload, 0) == bytes((PICC_ACK,))
    # read it back through the SAME path a reader would use
    got = p.transceive(bytes((PICC_READ, 5)), 0)
    assert got is not None and got[:16] == payload, (
        "a write that is acknowledged must actually land - checking only the "
        "ACK would pass a card that never stored it"
    )


def test_write_without_auth_is_refused():
    p = _card()
    p.authenticated_sector = None
    assert p.transceive(bytes((PICC_WRITE, 5)), 0) is None
    assert p.block(5) == p.block_default, "nothing may have been stored"


def test_a_data_frame_is_never_reinterpreted_as_a_command():
    """THE TRAP THIS MODEL COULD EASILY HAVE HAD.

    Phase two of a WRITE carries 16 arbitrary bytes whose first byte can be
    0x30 (READ) or 0x50 (HLTA).  If the dispatcher checked frame[0] before the
    pending write, card DATA would be executed as a command - silently.
    """
    p = _card()
    p.authenticated_sector = p.sector_of(8)
    assert p.transceive(bytes((PICC_WRITE, 8)), 0) == bytes((PICC_ACK,))
    hostile = bytes((PICC_READ,)) + bytes(15)      # starts with a READ opcode
    assert p.transceive(hostile, 0) == bytes((PICC_ACK,))
    assert p.block(8) == hostile, "the frame is DATA, not a command"
    assert not p.halted, "and it must not have been taken for an HLTA either"


def test_sector_trailer_never_returns_key_material():
    """A trailer read must not hand back the keys a test seeded."""
    p = _card()
    trailer = bytes(range(0xA0, 0xB0))             # both key fields non-zero
    p.set_block(7, trailer)
    p.authenticated_sector = p.sector_of(7)
    got = p.transceive(bytes((PICC_READ, 7)), 0)
    assert got is not None
    assert got[0:6] == b"\x00" * 6, "key A must never leave the card"
    assert got[10:16] == b"\x00" * 6, "key B is withheld too"
    assert got[6:10] == trailer[6:10], "the ACL bytes ARE readable"


def test_trailer_addresses_differ_between_1K_and_4K_geometry():
    """Sectors 0-31 are 4 blocks; 32-39 are SIXTEEN.

    Getting this wrong would let a 4K data block be treated as a trailer and
    silently zero six bytes of a caller's data.
    """
    p = _card()
    assert p.is_trailer(3) and p.is_trailer(63)
    assert not p.is_trailer(4) and not p.is_trailer(62)
    assert p.is_trailer(143) and p.is_trailer(255)
    assert not p.is_trailer(128) and not p.is_trailer(142)


def test_an_unseeded_block_reads_as_a_blank_card():
    p = _card()
    p.authenticated_sector = p.sector_of(9)
    got = p.transceive(bytes((PICC_READ, 9)), 0)
    assert got is not None and got[:16] == bytes(16)


# ---------------------------------------------------------------------------
# The write path as a driver sees it: ACK frame length and the two phases.
# ---------------------------------------------------------------------------


def _armed_for_write(addr: int = 4) -> Picc:
    """A card that has ACKed `A0 addr` and is waiting for the data frame."""
    p = _card()
    p.authenticated_sector = p.sector_of(addr)
    assert p.transceive(bytes((PICC_WRITE, addr)), 0) == bytes((PICC_ACK,))
    return p


def test_ack_is_a_FOUR_BIT_frame_and_a_block_read_is_not():
    """`reply_last_bits` -> ControlReg.RxLastBits, which a write driver may check.

    An ACK is complete only with `(reg & 7) == 4`, before the 0x0A nibble counts.

    The bracket is the READ: a 16-byte block reply is byte-aligned, so its
    last-bits must be 0.  A model that answered 4 to everything would pass the
    write half of this and be just as wrong.
    """
    p = _armed_for_write()
    assert p.reply_last_bits == 4, "the phase-one ACK is 4 bits"
    assert p.transceive(BLOCK4, 0) == bytes((PICC_ACK,))
    assert p.reply_last_bits == 4, "the phase-two ACK is 4 bits too"

    p.authenticated_sector = p.sector_of(4)
    assert p.transceive(bytes((PICC_READ, 4)), 0) is not None
    assert p.reply_last_bits == 0, "a 16-byte block reply is whole bytes"


def test_write_data_frame_beginning_50_00_is_not_decoded_as_HLTA():
    """The pending-write frame must be dispatched first.

    Its first byte can be 0x30 (READ) or 0x50 (HLTA); checked below the HLTA
    arm, `50 00 ...` would halt the card and store nothing.
    """
    p = _armed_for_write()
    data = bytes((0x50, 0x00)) + bytes(range(14))
    assert p.transceive(data, 0) == bytes((PICC_ACK,))
    assert p.block(4) == data, "the data frame must be STORED, not obeyed"
    assert not p.halted, "a data frame must not halt the card"


def test_write_data_frame_beginning_93_20_is_not_decoded_as_ANTICOLLISION():
    """The same hazard through the SELECT arm.

    Left unfixed this returns the UID + BCC - so the reader sees an answer of
    the wrong length instead of an ACK, and the block is silently not written.
    """
    p = _armed_for_write()
    data = bytes((0x93, 0x20)) + bytes(range(14))
    assert p.transceive(data, 0) == bytes((PICC_ACK,))
    assert p.block(4) == data


def test_a_data_frame_is_only_consumed_once():
    """After the data frame the card is back to normal command decode.

    Otherwise a following READ would be swallowed as more write data.
    """
    p = _armed_for_write()
    p.transceive(BLOCK4, 0)
    got = p.transceive(bytes((PICC_READ, 4)), 0)
    assert got is not None and got[:16] == BLOCK4


def _reader() -> Mfrc522:
    pcd = Mfrc522(
        Mfrc522Config(peripheral="SPI2", name="PCD1", uid="deadbeef"), GpioBus()
    )
    pcd.regs[TxControlReg] = 0x83          # antenna on, or nothing is answered
    pcd.card.set_block(4, BLOCK4)
    pcd.card.authenticated_sector = pcd.card.sector_of(4)
    return pcd


def _transceive(pcd: Mfrc522, frame: bytes) -> bytes:
    pcd.fifo.clear()
    pcd.fifo.extend(frame)
    pcd.regs[CommandReg] = CMD_TRANSCEIVE
    pcd.write_register(None, BitFramingReg, 0x80)      # StartSend
    return bytes(pcd.fifo)


def test_reader_publishes_RxLastBits_in_ControlReg():
    """The card's `reply_last_bits` has to reach the register the firmware reads.

    Asserting it on the Picc alone would pass while ControlReg stayed hardcoded
    to 0, which is exactly the state this fixes.
    """
    pcd = _reader()
    assert _transceive(pcd, bytes((PICC_READ, 4))) [:16] == BLOCK4
    assert pcd.regs[ControlReg] & 7 == 0, "a 16-byte block reply is whole bytes"

    assert _transceive(pcd, bytes((PICC_WRITE, 4))) == bytes((PICC_ACK,))
    assert pcd.regs[ControlReg] & 7 == 4, "the ACK is a 4-bit frame"

    assert _transceive(pcd, bytes(range(16))) == bytes((PICC_ACK,))
    assert pcd.regs[ControlReg] & 7 == 4
    assert pcd.card.block(4) == bytes(range(16))


def test_a_timed_out_reply_leaves_ControlReg_clear():
    """The refusal half: no answer, no stale last-bits from the reply before it."""
    pcd = _reader()
    assert _transceive(pcd, bytes((PICC_WRITE, 4))) == bytes((PICC_ACK,))
    assert pcd.regs[ControlReg] & 7 == 4
    pcd.card._write_addr = None
    pcd.card.authenticated_sector = None
    assert _transceive(pcd, bytes((PICC_READ, 4))) == b""
    assert pcd.regs[ControlReg] & 7 == 0

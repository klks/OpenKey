# SPDX-License-Identifier: GPL-3.0-or-later
"""MFAuthent reports an ACCESS DECISION, and both outcomes must be reachable.

**Crypto1 is deliberately NOT implemented, and this file is not evidence about
it.** On real hardware the MFRC522 runs the whole three-pass handshake itself:
firmware writes `[0x60|0x61, block, key0..5, uid0..3]` into the FIFO, issues
MFAuthent, and learns the outcome from one bit -- Status2.MFCrypto1On. The
cipher is invisible to the firmware under test.

What the firmware DOES depend on is that bit being honest: a driver fails
when it is clear, so a model that
always leaves it clear can only ever exercise the refusal path, and a model that
always sets it would accept any key at all -- a test that passes whether or not
the firmware checks anything.

So: set on the right key, clear on a wrong one.
"""

from __future__ import annotations

from stm32emu.devices.mfrc522 import (
    CMD_MFAUTHENT,
    STATUS2_MFCRYPTO1ON,
    Picc,
    Status2Reg,
)

FACTORY = bytes([0xFF]) * 6
CUSTOM = bytes.fromhex("a0a1a2a3a4a5")


class _Rc522:
    """Just enough of the reader to drive _on_command, without a bus."""

    def __init__(self, card):
        self.card = card
        self.name = "PCD_TEST"
        self.fifo = bytearray()
        self.regs = bytearray(64)

    # just what _on_command's MFAuthent arm touches
    def _authent(self, frame: bytes):
        from stm32emu.devices.mfrc522 import Mfrc522

        self.fifo[:] = frame
        Mfrc522._on_command(self, CMD_MFAUTHENT)
        return bool(self.regs[Status2Reg] & STATUS2_MFCRYPTO1ON)


def _frame(block: int, key: bytes, key_b: bool = False) -> bytes:
    return bytes([0x61 if key_b else 0x60, block]) + key + b"\x04\xa1\xb2\xc3"


def _pcd(**kw):
    card = Picc(bytes.fromhex("04a1b2c3"))
    for k, v in kw.items():
        setattr(card, k, v)
    return _Rc522(card)


def test_the_factory_key_is_accepted():
    assert _pcd()._authent(_frame(4, FACTORY)) is True


def test_a_wrong_key_is_REFUSED():
    """The half that a permanently-clear model could already do -- kept so the
    accept fix cannot regress into accept-everything."""
    assert _pcd()._authent(_frame(4, CUSTOM)) is False


def test_a_per_sector_key_is_honoured_on_its_own_sector():
    pcd = _pcd(keys_a={1: CUSTOM})
    assert pcd._authent(_frame(4, CUSTOM)) is True      # block 4 -> sector 1
    assert pcd._authent(_frame(4, FACTORY)) is False


def test_a_per_sector_key_does_not_leak_to_other_sectors():
    pcd = _pcd(keys_a={1: CUSTOM})
    assert pcd._authent(_frame(8, CUSTOM)) is False     # block 8 -> sector 2
    assert pcd._authent(_frame(8, FACTORY)) is True


def test_key_A_and_key_B_are_separate():
    pcd = _pcd(keys_a={1: FACTORY}, keys_b={1: CUSTOM})
    assert pcd._authent(_frame(4, FACTORY, key_b=False)) is True
    assert pcd._authent(_frame(4, CUSTOM, key_b=True)) is True
    assert pcd._authent(_frame(4, CUSTOM, key_b=False)) is False


def test_the_bit_is_CLEARED_by_a_later_failure():
    """A stale set bit would make one good auth authorise everything after it."""
    pcd = _pcd()
    assert pcd._authent(_frame(4, FACTORY)) is True
    assert pcd._authent(_frame(4, CUSTOM)) is False


def test_sector_arithmetic_matches_mifare_classic_4K():
    """Four blocks per sector to 31, sixteen after -- the 4K layout."""
    assert Picc.sector_of(0) == 0
    assert Picc.sector_of(3) == 0
    assert Picc.sector_of(4) == 1
    assert Picc.sector_of(127) == 31
    assert Picc.sector_of(128) == 32
    assert Picc.sector_of(143) == 32
    assert Picc.sector_of(144) == 33


def test_no_card_in_the_field_refuses():
    pcd = _pcd()
    pcd.card.present = False
    assert pcd._authent(_frame(4, FACTORY)) is False

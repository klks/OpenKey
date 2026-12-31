# SPDX-License-Identifier: GPL-3.0-or-later
"""The card catalogue the GUI offers, for both readers on the OpenKey board.

Kept out of gui.py so it can be tested without pygame, and so adding a card is
a data change.

  * The two MFRC522s (PCD1, PCD2) are 13.56 MHz ISO14443-A.  Card types differ
    on the wire by ATQA, SAK and UID length, which is what `Picc` takes.
  * The 125 kHz front end is TIM4 driving a carrier on PB8 and a demodulated
    level on PB5, read by timing pulse widths.  Its card types differ by bit
    rate and frame layout, and a tag answers only its own carrier band.

An entry with `implemented = False` is a format the emulator cannot produce;
the GUI greys it out.
"""

from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class HfCard:
    """An ISO14443-A card type.

    ATQA/SAK are the published values from ISO14443-3 and NXP's type identification
    note.
    """

    name: str
    atqa: int
    sak: int
    uid_len: int
    note: str = ""


#: SAK bit 5 (0x20) means ISO14443-4 compliant; bit 3 (0x08) means the card has
#: a Mifare Classic-style memory.  UID length 7 shows up in ATQA as bits 7:6 of
#: the first byte, which is why the Ultralight family reads 0x0044.
HF_CARDS: list[HfCard] = [
    HfCard("Mifare Classic 1K", 0x0004, 0x08, 4, "4 byte UID"),
    HfCard("Mifare Classic 4K", 0x0002, 0x18, 4, "SAK 0x18 = 4K"),
    HfCard("Mifare Mini",       0x0004, 0x09, 4, "320 byte"),
    HfCard("Mifare Classic 1K (7B UID)", 0x0044, 0x08, 7, "double-size UID cascade"),
    HfCard("Mifare Ultralight", 0x0044, 0x00, 7, "no crypto, no sectors"),
    HfCard("NTAG21x",           0x0044, 0x00, 7, "Ultralight-compatible"),
    HfCard("DESFire / ISO14443-4", 0x0344, 0x20, 7, "SAK 0x20 = ISO14443-4"),
    HfCard("Gen1a magic",       0x0004, 0x08, 4, "UID-writable clone card"),
]


@dataclass(frozen=True)
class LfFormat:
    """A 125 kHz card format.

    `code` is this catalogue's number for it: 0x10 ID, 0x20 HID, 0x30..0x33
    SID64/50/40/32, 0x40..0x43 GID64/50/40/32.

    `bit_rate_div` is the "RF/N" divisor and is meaningful only where `implemented`
    is true.
    """

    name: str
    code: int
    bit_rate_div: int
    implemented: bool
    note: str = ""
    #: "manchester" carries the bit in a transition on a fixed half-bit
    #: grid, so it HAS an RF/N rate.  "fsk" carries it in the PERIOD -
    #: HID alternates RF/8 and RF/10 - so a single divisor is meaningless
    #: and bit_rate_div stays 0.  They are different waveform shapes, and
    #: conflating them is what would make a divisor look mandatory.
    modulation: str = "manchester"


LF_FORMATS: list[LfFormat] = [
    LfFormat("EM4100 (ID)", 0x10, 64, True, "Manchester, 64-bit frame"),
    LfFormat("HID", 0x20, 0, True,
             "FSK RF/8 vs RF/10; run-length of a 96-bit NRZ stream", "fsk"),
    LfFormat("SID64", 0x30, 64, True,
             "arm-dependent 1T/2T cells, 3T sync", "sid"),
    LfFormat("SID50", 0x31, 50, True,
             "arm-dependent 1T/2T cells, 3T sync", "sid"),
    LfFormat("SID40", 0x32, 40, True,
             "arm-dependent 1T/2T cells, 3T sync", "sid"),
    LfFormat("SID32", 0x33, 32, True,
             "arm-dependent 1T/2T cells, 3T sync", "sid"),
    LfFormat("GID64", 0x40, 64, True,
             "arm-dependent 1T/2T cells, repeating period", "gid"),
    LfFormat("GID50", 0x41, 50, True,
             "arm-dependent 1T/2T cells, repeating period", "gid"),
    LfFormat("GID40", 0x42, 40, True,
             "arm-dependent 1T/2T cells, repeating period", "gid"),
    LfFormat("GID32", 0x43, 32, True,
             "arm-dependent 1T/2T cells, repeating period", "gid"),
]


#: Reader carrier bands in kHz.  A tag answers only its own - see Lf125.in_band.
LF_BANDS: list[float] = [125.0, 175.0, 250.0, 300.0, 375.0, 500.0]


def lf_format_by_name(name: str) -> LfFormat | None:
    for f in LF_FORMATS:
        if f.name == name:
            return f
    return None


def hf_card_by_name(name: str) -> HfCard | None:
    for c in HF_CARDS:
        if c.name == name:
            return c
    return None

# SPDX-License-Identifier: GPL-3.0-or-later
"""The card catalogue the GUI offers.

These check the DATA, not the GUI: that the HF entries are self-consistent with
the ISO14443-3 rules they claim to follow, and that the LF entries match the ten
LF format codes the catalogue covers.  A wrong ATQA
here would be handed to `Picc` and answered on the wire, so it is worth an
assertion rather than a review.
"""

from stm32emu.cards import (
    HF_CARDS,
    LF_BANDS,
    LF_FORMATS,
    hf_card_by_name,
    lf_format_by_name,
)

# ---- HF -------------------------------------------------------------------


def test_every_hf_card_has_a_uid_length_Picc_accepts():
    """Picc raises on anything but 4 or 7, so a bad entry here is a crash at
    the moment someone selects it in the GUI."""
    for c in HF_CARDS:
        assert c.uid_len in (4, 7), f"{c.name}: UID length {c.uid_len}"


def test_a_7_byte_uid_is_declared_in_ATQA():
    """ISO14443-3: bits 7:6 of ATQA byte 0 carry the UID size, 01 = double.
    A 7-byte card advertising a single-size ATQA would fail anticollision on
    real hardware, so the two fields cannot be set independently."""
    for c in HF_CARDS:
        double = (c.atqa & 0x00C0) == 0x0040
        assert double == (c.uid_len == 7), f"{c.name}: ATQA {c.atqa:#06x} vs UID {c.uid_len}"


def test_iso14443_4_cards_set_SAK_bit_5():
    for c in HF_CARDS:
        if "ISO14443-4" in c.name or "DESFire" in c.name:
            assert c.sak & 0x20, f"{c.name}: SAK {c.sak:#04x} lacks bit 5"


def test_ultralight_family_has_no_mifare_memory_bit():
    """SAK bit 3 says 'Mifare Classic style memory'.  Ultralight/NTAG have
    none, and a reader firmware may choose its read path by this."""
    for c in HF_CARDS:
        if "Ultralight" in c.name or "NTAG" in c.name:
            assert not (c.sak & 0x08), f"{c.name}: SAK {c.sak:#04x} claims sectors"


def test_hf_names_are_unique_and_findable():
    names = [c.name for c in HF_CARDS]
    assert len(names) == len(set(names))
    for n in names:
        assert hf_card_by_name(n) is not None
    assert hf_card_by_name("no such card") is None


# ---- LF -------------------------------------------------------------------


def test_the_ten_format_codes_are_exactly_what_the_firmware_dispatches():
    """An eleventh entry here would be a format the device can never name."""
    assert sorted(f.code for f in LF_FORMATS) == [
        0x10, 0x20, 0x30, 0x31, 0x32, 0x33, 0x40, 0x41, 0x42, 0x43
    ]


def test_a_declared_rate_is_one_the_setters_actually_programme():
    """Any rate present is one of the four RF/N divisors, implemented or not."""
    for f in LF_FORMATS:
        if f.bit_rate_div:
            assert f.bit_rate_div in (64, 50, 40, 32),                 f"{f.name} declares RF/{f.bit_rate_div}, which is not a known rate"


def test_an_implemented_format_declares_a_usable_rate():
    """The other half: whatever IS implemented must have a rate the model can
    actually clock, or the tag would produce nothing."""
    for f in LF_FORMATS:
        if f.implemented and f.modulation != "fsk":
            assert f.bit_rate_div > 0, f"{f.name} is implemented with no rate"
        if f.modulation == "fsk":
            # FSK has no single rate - HID alternates RF/8 and RF/10 - so a
            # divisor here would be a number the waveform does not honour.
            assert f.bit_rate_div == 0, f"{f.name} is FSK and cannot have one rate"


def test_the_implemented_set_is_stated_exactly():
    """Meant to fail whenever the set changes: offering an unimplemented format
    returns 'no card' and reads like a firmware defect, so the list is asserted.
    """
    done = [f.name for f in LF_FORMATS if f.implemented]
    assert done == [
        "EM4100 (ID)", "HID",
        "SID64", "SID50", "SID40", "SID32",
        "GID64", "GID50", "GID40", "GID32",
    ], (
        "Naming them is the point: comparing against LF_FORMATS "
        "itself would pass vacuously, and would then fail for the wrong "
        "reason the moment an eleventh format is added."
    )


def test_em4100_is_RF_64():
    f = lf_format_by_name("EM4100 (ID)")
    assert f is not None and f.bit_rate_div == 64


def test_lf_bands_are_the_ones_the_firmware_probes():
    """The six carrier bands a reader sweeps."""
    assert LF_BANDS == [125.0, 175.0, 250.0, 300.0, 375.0, 500.0]


def test_no_two_bands_overlap_at_the_default_bandwidth():
    """8% is the Lf125 default, and it is only defensible if it separates the
    reader bands.  The tightest pair is 300/375, 22% apart."""
    for i in range(len(LF_BANDS) - 1):
        lo, hi = LF_BANDS[i], LF_BANDS[i + 1]
        assert lo * 1.08 < hi * 0.92, f"{lo} and {hi} overlap at +/-8%"


# ---- the catalogue must actually be presentable ---------------------------


def test_every_hf_entry_can_be_built_as_a_Picc():
    """The entries are handed straight to Picc when the dropdown is used, and
    Picc RAISES on a UID length it does not accept.  Without this, a bad row
    is a crash at click time rather than a failing test."""
    from stm32emu.devices.mfrc522 import Picc

    for c in HF_CARDS:
        uid = bytes(range(0xA0, 0xA0 + c.uid_len))
        picc = Picc(uid, atqa=c.atqa, sak=c.sak)
        assert picc.uid == uid
        assert picc.atqa == c.atqa and picc.sak == c.sak


def test_every_implemented_lf_format_can_drive_the_model():
    """Same for the LF side: an implemented format must produce a tag whose
    waveform actually changes with the rate."""
    from stm32emu.devices.lf125 import Lf125

    class _Cfg:
        fmt = "em4100"
        pin = "PB5"
        tag_id = "0x0102030405"
        present = True
        half_bit_cycles = 0
        name = "LF"
        carrier_khz = 125.0
        bandwidth_pct = 8.0
        bit_rate_div = 64

    class _Bus:
        def add_read_callback(self, port, pin, cb, pure=True):
            pass

    for f in LF_FORMATS:
        if not f.implemented:
            continue
        cfg = _Cfg()
        cfg.fmt = {"fsk": "hid"}.get(f.modulation) or (f.name if f.modulation in ("sid", "gid") else "em4100")
        if f.bit_rate_div:
            cfg.bit_rate_div = f.bit_rate_div
        tag = Lf125(cfg, _Bus(), 84_000_000)
        if f.modulation in ("fsk", "sid", "gid"):
            # An FSK tag drives a SEGMENT waveform, not a half-bit grid; the
            # check is that it has one at all, since an empty segment list
            # would silently fall back to the EM4100 path.
            assert tag._segments, f"{f.name} produced no waveform"
            assert tag._segment_total > 0
        else:
            assert tag.bit_rate_div == f.bit_rate_div
            assert len(tag.frame_bits()) == 64


def test_every_catalogue_name_round_trips_through_set_format():
    """The integration the GUI depends on: the dropdown passes a catalogue
    NAME to Lf125.set_format, so every implemented name must produce a
    waveform.  A name the setter does not recognise falls through to EM4100
    silently - the tag still transmits, just not what the label says, which is
    the worst failure mode available here.
    """
    from stm32emu.devices.lf125 import Lf125

    class _Cfg:
        fmt = "em4100"
        pin = "PB5"
        tag_id = "0x0102030405"
        present = True
        half_bit_cycles = 0
        name = "LF"
        carrier_khz = 125.0
        bandwidth_pct = 8.0
        bit_rate_div = 64

    class _Bus:
        def add_read_callback(self, port, pin, cb, pure=True):
            pass

    for f in LF_FORMATS:
        if not f.implemented:
            continue
        tag = Lf125(_Cfg(), _Bus(), 84_000_000)
        tag.set_format(f.name)
        if f.modulation == "manchester":
            assert not tag._segments, f"{f.name} should use the half-bit grid"
            assert len(tag._half_bits) == 128
        else:
            assert tag._segments, f"{f.name} produced no waveform"
            widths = {w for _, w in tag._segments}
            if f.bit_rate_div:
                # The intervals must be built from THIS variant's rate, not a
                # default - which is what catches a name whose digits were
                # dropped on the way through set_format.
                assert widths <= {f.bit_rate_div // 2, f.bit_rate_div,
                                  (3 * f.bit_rate_div) // 2}, \
                    f"{f.name}: widths {sorted(widths)} are not RF/{f.bit_rate_div}"

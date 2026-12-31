# SPDX-License-Identifier: GPL-3.0-or-later
"""The 125 kHz LF tag model.

These tests check the model itself: the frame is a real frame and the pin
follows the carrier.  A model checked only by "some firmware decoded it" can be
wrong in a way that firmware happens to tolerate.
"""
from __future__ import annotations

from stm32emu.devices.lf125 import (
    EM4100_CYCLES_PER_BIT,
    HID_LONG_CYCLES,
    HID_SHORT_CYCLES,
    Lf125,
    em4100_frame,
    gid_frame,
    hid_frame,
    hid_payload_bits,
    manchester,
    sid_frame,
    sid_widths,
)


class _Clock:
    def __init__(self, cycles: int = 0):
        self.cycles = cycles


class _Peripherals:
    def __init__(self, tim4=None):
        self._tim4 = tim4

    def get(self, name):
        return self._tim4 if name == "TIM4" else None


class _Tim4:
    def __init__(self, arr: int, running: bool = True):
        self.arr = arr
        self.cr1 = 1 if running else 0


class _Sys:
    def __init__(self, cycles=0, tim4=None):
        self.clock = _Clock(cycles)
        self.peripherals = _Peripherals(tim4)


class _Bus:
    def __init__(self):
        self.cbs = {}

    def add_read_callback(self, port, pin, cb, pure=True):
        self.cbs[(port, pin)] = cb


class _Cfg:
    fmt = "em4100"
    pin = "PB5"
    tag_id = "0x0102030405"
    present = True
    half_bit_cycles = 0
    name = "LF"


def _dev(**kw):
    cfg = _Cfg()
    for k, v in kw.items():
        setattr(cfg, k, v)
    return Lf125(cfg, _Bus(), 84_000_000)


# ---- the frame ------------------------------------------------------------


def test_frame_is_64_bits_with_the_standard_layout():
    bits = em4100_frame(0x0102030405)
    assert len(bits) == 64
    assert bits[:9] == [1] * 9, "nine header ones"
    assert bits[-1] == 0, "stop bit is 0"


def test_row_parity_is_EVEN_over_each_nibble():
    bits = em4100_frame(0xA5A5A5A5A5)
    for row in range(10):
        group = bits[9 + 5 * row: 14 + 5 * row]
        assert sum(group) % 2 == 0, f"row {row} parity is not even: {group}"


def test_column_parity_is_EVEN_down_each_column():
    bits = em4100_frame(0x0123456789)
    cols = bits[59:63]
    for c in range(4):
        column = [bits[9 + 5 * row + c] for row in range(10)] + [cols[c]]
        assert sum(column) % 2 == 0, f"column {c} parity is not even"


def test_the_id_can_be_read_back_out_of_the_frame():
    """The bracket for the encoder: the bits must CARRY the id, not merely
    have the right shape. A frame of all zeros would pass every parity test
    above."""
    tag = 0xDEADBEEF01
    bits = em4100_frame(tag)
    recovered = 0
    for row in range(10):
        nibble = bits[9 + 5 * row: 13 + 5 * row]
        recovered = (recovered << 4) | int("".join(str(b) for b in nibble), 2)
    assert recovered == tag


def test_manchester_gives_every_bit_a_mid_cell_transition():
    hb = manchester(em4100_frame(0x0102030405))
    assert len(hb) == 128
    assert all(hb[2 * i] != hb[2 * i + 1] for i in range(64))


# ---- the pin --------------------------------------------------------------


def test_the_pin_follows_the_half_bit_schedule():
    d = _dev()
    sys = _Sys(tim4=_Tim4(671))                     # 125 kHz
    half = EM4100_CYCLES_PER_BIT * 672 // 2
    expect = manchester(em4100_frame(0x0102030405))
    for i in range(8):
        sys.clock.cycles = i * half
        assert d._level(sys) is bool(expect[i]), f"half-bit {i}"


def test_the_bit_rate_FOLLOWS_THE_CARRIER_band():
    """The whole point of deriving it from TIM4 instead of tabulating it.

    671 -> 125 kHz and 167 -> 500 kHz are two of the six LF bands at 84 MHz;
    the 500 kHz half-bit must be exactly (167+1)/(671+1) of the 125 kHz one.
    """
    d = _dev()
    slow = d._half_bit(_Sys(tim4=_Tim4(671)))
    fast = d._half_bit(_Sys(tim4=_Tim4(167)))
    assert slow == EM4100_CYCLES_PER_BIT * 672 // 2
    assert fast == EM4100_CYCLES_PER_BIT * 168 // 2
    assert slow == fast * 4, "125 kHz cells are 4x the 500 kHz ones"


def test_a_STOPPED_carrier_means_no_field_and_the_default_rate():
    """CEN clear is an unpowered reader.  A tag that answered one would be a
    model that cannot fail the 'reader is off' case."""
    d = _dev()
    running = d._half_bit(_Sys(tim4=_Tim4(167, running=True)))
    stopped = d._half_bit(_Sys(tim4=_Tim4(167, running=False)))
    assert running != stopped
    assert stopped == EM4100_CYCLES_PER_BIT * 672 // 2, "falls back to 125 kHz"


def test_an_absent_card_leaves_the_pin_idle():
    """The other half of the bracket - and the case a read test must assert,
    because a model that always answers cannot report 'no card'."""
    d = _dev(present=False)
    half = EM4100_CYCLES_PER_BIT * 672 // 2
    assert not any(d._level(_Sys(i * half, _Tim4(671))) for i in range(128))


def test_half_bit_override_wins_over_the_carrier():
    d = _dev(half_bit_cycles=99)
    assert d._half_bit(_Sys(tim4=_Tim4(671))) == 99


def test_the_device_registers_a_read_callback_on_its_pin():
    bus = _Bus()
    cfg = _Cfg()
    Lf125(cfg, bus, 84_000_000)
    assert len(bus.cbs) == 1, "exactly one pin is driven"
    (port, pin), cb = next(iter(bus.cbs.items()))
    assert (port, pin) == (1, 5), "PB5 - port B is 1"


def test_reads_are_counted_so_a_runner_can_prove_the_firmware_LOOKED():
    d = _dev()
    sys = _Sys(tim4=_Tim4(671))
    assert d.reads == 0
    d._level(sys)
    d._level(sys)
    assert d.reads == 2


def test_set_tag_changes_the_waveform():
    d = _dev()
    before = list(d._half_bits)
    d.set_tag(0x5555555555)
    assert d._half_bits != before
    assert d.frame_bits() == em4100_frame(0x5555555555)


def test_an_id_wider_than_40_bits_is_refused():
    try:
        em4100_frame(1 << 40)
    except ValueError:
        return
    raise AssertionError("a 41-bit id must be refused, not silently truncated")


# A tag answers its own carrier band only: a reader sweeps the bands and takes
# the first answer, so a tag that answered all of them would be misreported.


def test_reader_khz_is_read_off_TIM4():
    d = _dev()
    assert d.reader_khz(_Sys(tim4=_Tim4(671))) == 125.0     # 84 MHz / 672
    assert d.reader_khz(_Sys(tim4=_Tim4(167))) == 500.0     # 84 MHz / 168
    assert d.reader_khz(_Sys(tim4=_Tim4(671, running=False))) == 0.0


def test_a_125kHz_tag_is_SILENT_at_500kHz():
    """The regression this axis exists for."""
    d = _dev(carrier_khz=125.0)
    half = EM4100_CYCLES_PER_BIT * 168 // 2
    assert not d.in_band(_Sys(tim4=_Tim4(167)))
    assert not any(d._level(_Sys(i * half, _Tim4(167))) for i in range(128))


def test_a_125kHz_tag_ANSWERS_at_125kHz():
    """The other half of the bracket - silence everywhere would also 'pass'
    the test above."""
    d = _dev(carrier_khz=125.0)
    half = EM4100_CYCLES_PER_BIT * 672 // 2
    assert d.in_band(_Sys(tim4=_Tim4(671)))
    assert any(d._level(_Sys(i * half, _Tim4(671))) for i in range(128))


def test_a_500kHz_tag_answers_500_and_not_125():
    d = _dev(carrier_khz=500.0)
    assert d.in_band(_Sys(tim4=_Tim4(167)))
    assert not d.in_band(_Sys(tim4=_Tim4(671)))


def test_the_band_edge_is_the_configured_bandwidth():
    """125 kHz +/- 8% is 115..135, so 375 and 300 - the closest pair a
    reader probes, 22% apart - can never both match one tag."""
    d = _dev(carrier_khz=125.0, bandwidth_pct=8.0)
    assert d.in_band(_Sys(tim4=_Tim4(int(84_000_000 / 130_000) - 1)))    # 130 kHz, inside
    assert not d.in_band(_Sys(tim4=_Tim4(int(84_000_000 / 140_000) - 1)))  # 140 kHz, outside


def test_carrier_off_is_not_a_band():
    d = _dev(carrier_khz=125.0)
    assert not d.in_band(_Sys(tim4=_Tim4(671, running=False)))


def test_carrier_khz_zero_means_unconstrained():
    """The escape hatch, and it must be explicit: a tag with no declared band
    answers anything, which is the OLD behaviour and is still wanted for a
    decoder test that does not care about the sweep."""
    d = _dev(carrier_khz=0.0)
    assert d.in_band(_Sys(tim4=_Tim4(167)))
    assert d.in_band(_Sys(tim4=_Tim4(671)))


def test_bit_rate_divisor_sets_the_half_bit():
    """SID/GID come in RF/64, RF/50, RF/40 and RF/32; the rate, not the carrier,
    tells them apart."""
    slow = _dev(bit_rate_div=64)._half_bit(_Sys(tim4=_Tim4(671)))
    fast = _dev(bit_rate_div=32)._half_bit(_Sys(tim4=_Tim4(671)))
    assert slow == 64 * 672 // 2
    assert fast == 32 * 672 // 2
    assert slow == fast * 2


# ---- HID (FSK) ------------------------------------------------------------
#
# Reader rules: sync run >= 3, exactly 96 cells, a run > 2 only as the last,
# and each period in [81,136] or [138,199] ticks.


def test_hid_period_windows_are_centred_on_RF8_and_RF10():
    """The reading that says the units are right.  At 125 kHz a carrier cycle
    is 8 us = 16 ticks of 0.5 us, so RF/8 is 128 ticks and RF/10 is 160 - and
    the decoder's two windows bracket exactly those."""
    ticks_per_cycle = 16                        # 8 us at 0.5 us per tick
    assert 81 <= HID_SHORT_CYCLES * ticks_per_cycle <= 136
    assert 138 <= HID_LONG_CYCLES * ticks_per_cycle <= 199


def _hid_symbols(schedule):
    """Decode a schedule as a reader does: runs of like periods, each a symbol of 1..4 bits."""
    runs, cur, n = [], schedule[0], 0
    for v in schedule:
        if v == cur:
            n += 1
        else:
            runs.append((cur, n))
            cur, n = v, 1
    runs.append((cur, n))
    out = []
    for v, k in runs:
        if v == HID_LONG_CYCLES:
            out.append(1 if 3 <= k <= 7 else 2 if k <= 12 else 3 if k <= 17 else None)
        else:
            out.append(1 if k < 10 else 2 if k <= 15 else 3 if k <= 21 else 4 if k <= 26 else None)
    return out


def test_hid_symbol_values_sum_to_exactly_96():
    """A decoder adds symbol values, not run lengths, and needs exactly 96."""
    for tag in (0x8BADF00D17, 0x0000000000, 0xFFFFFFFFFF):
        syms = _hid_symbols(hid_frame(hid_payload_bits(tag)))
        assert None not in syms, f"{tag:010X}: a run outside every window"
        assert sum(syms) == 96, f"{tag:010X}: symbols sum to {sum(syms)}"


def test_the_hid_header_is_a_symbol_worth_THREE():
    """On the long side a symbol of 3 is a run of 13..17 periods."""
    for tag in (0x8BADF00D17, 0x0000000000, 0xFFFFFFFFFF):
        sched = hid_frame(hid_payload_bits(tag))
        assert sched[0] == HID_LONG_CYCLES
        assert _hid_symbols(sched)[0] == 3


def test_an_unencodable_run_is_refused():
    """There is no symbol worth 4 on the LONG side, so a run of four 1 bits
    cannot be expressed.  Refused here rather than transmitted and rejected."""
    all_ones = (1 << 93) - 1
    try:
        hid_frame(all_ones)
    except ValueError:
        return
    raise AssertionError("a run of four ones must be refused")


def test_the_hid_payload_never_starts_with_a_one():
    """The header is three 1 bits; a payload opening with a 1 makes it four,
    which no long-side symbol can express.  Same header/payload merge that bit
    the SID sync - a boundary between a fixed prefix and variable data is where
    runs join."""
    for tag in (0x8BADF00D17, 0xFFFFFFFFFF, 0x0102030405):
        assert (hid_payload_bits(tag) >> 92) & 1 == 0


def test_every_hid_period_is_one_of_the_two_sub_carriers():
    for v in hid_frame(hid_payload_bits(0x0102030405)):
        assert v in (HID_SHORT_CYCLES, HID_LONG_CYCLES)


def test_the_HID_pin_produces_periods_the_FIRMWARE_would_accept():
    """Sample the pin and measure a full period, high then low.  Every one must land
    in [81,136] or [138,199] ticks.
    """
    d = _dev(fmt="hid", carrier_khz=125.0)
    sys = _Sys(tim4=_Tim4(671))
    TICK = 42
    levels = []
    for i in range(0, 672 * 16 * 40, 21):
        sys.clock.cycles = i
        levels.append((i, d._level(sys)))
    rises = [t for (t, v), (_, pv) in zip(levels[1:], levels[:-1]) if v and not pv]
    assert len(rises) >= 8, f"only {len(rises)} edges - the pin is not toggling"
    periods = [(b - a) / TICK for a, b in zip(rises[:-1], rises[1:])]
    for p in periods:
        assert p >= 80, f"period {p:.1f} is below the 0x50 tick floor"
        assert (81 <= p <= 136) or (138 <= p <= 199), f"period {p:.1f} in neither window"


def test_an_HID_tag_is_still_silent_out_of_band():
    d = _dev(fmt="hid", carrier_khz=125.0)
    assert not d.in_band(_Sys(tim4=_Tim4(167)))
    assert not any(d._level(_Sys(i * 500, _Tim4(167))) for i in range(400))


# ---- SID (arm-dependent 1T/2T cells) --------------------------------------
#
# Reader windows per RF/N, in ticks: 3T lo/hi, 1T lo/hi, 2T lo/hi.

SID_WINDOWS = {                      # N: (3T lo, 3T hi, 1T lo, 1T hi, 2T lo, 2T hi)
    64: (1336, 1736, 300, 800, 800, 1200),
    50: (1000, 1400, 200, 600, 600, 1000),
    40: ( 800, 1120, 160, 480, 480,  800),
    32: ( 650,  900, 156, 356, 412,  612),
}
TICKS_PER_CYCLE = 16                 # 8 us at 125 kHz, 0.5 us per tick


def test_every_SID_interval_lands_in_the_FIRMWARE_window():
    """The whole point: 1T = 8N, 2T = 16N and 3T = 24N ticks must each fall
    inside that variant's window.  RF/32 and RF/64 do not follow the same
    tolerance rule as the other two."""
    for n, (t3lo, t3hi, t1lo, t1hi, t2lo, t2hi) in SID_WINDOWS.items():
        segs = sid_frame(0x0123456789ABCDEF, 64, n)
        widths = {w * TICKS_PER_CYCLE for w in sid_widths(segs)}
        one, two, three = n * 8, n * 16, n * 24
        assert widths == {one, two, three}, f"SID{n}: unexpected widths {sorted(widths)}"
        assert t1lo <= one <= t1hi, f"SID{n}: 1T {one} outside [{t1lo},{t1hi}]"
        assert t2lo <= two <= t2hi, f"SID{n}: 2T {two} outside [{t2lo},{t2hi}]"
        assert t3lo <= three <= t3hi, f"SID{n}: 3T {three} outside [{t3lo},{t3hi}]"


def test_short_intervals_decode_as_ONE():
    """The 0/1 threshold is the 1T window's upper bound: 1T must be at or below it and
    2T strictly above, or the bits invert.
    """
    for n, w in SID_WINDOWS.items():
        threshold = w[3]                      # 1T hi == word_200036B8
        assert n * 8 <= threshold, f"SID{n}: a 1 would not read short"
        assert n * 16 > threshold, f"SID{n}: a 0 would read short"


def test_a_SID_frame_opens_with_3T_then_1T():
    """A reader hunts a long interval followed by one in the 1T window."""
    for n in SID_WINDOWS:
        w = sid_widths(sid_frame(0, 32, n))
        assert w[0] == (3 * n) // 2, f"SID{n}: first interval is not 3T"
        assert w[1] == n // 2, f"SID{n}: second interval is not 1T"


def test_sid_levels_alternate_at_every_interval():
    """Biphase is a level-toggle code; two consecutive segments at the same
    level would merge into one longer interval and change the bit."""
    segs = sid_frame(0xDEADBEEF, 32, 50)
    for (a, _), (b, _) in zip(segs, segs[1:]):
        assert a != b


def test_a_bit_count_the_decoder_would_reject_is_refused():
    """The recovered count must have its low bits clear before the decoder
    reports `bits >> 3`, and it caps at 0xA4.  Both are refused here rather
    than emitted and rejected on the wire."""
    for bad in (33, 40, 200):
        try:
            sid_frame(0, bad, 50)
        except ValueError:
            continue
        raise AssertionError(f"{bad} bits should be refused")


# ---- GID (arm-dependent 1T/2T cells) --------------------------------------
#
# Per variant: 1T lo/hi, 2T lo/hi, each 8kN +/- 100 ticks.

GID_WINDOWS = {                      # N: (1T lo, 1T hi, 2T lo, 2T hi)
    64: (412, 612, 924, 1124),
    50: (300, 500, 700,  900),
    40: (220, 420, 540,  740),
    32: (156, 356, 412,  612),
}


def test_every_GID_interval_lands_in_the_FIRMWARE_window():
    for n, (t1lo, t1hi, t2lo, t2hi) in GID_WINDOWS.items():
        # 0xA5A5A5A4, not 0xA5A5A5A5: a GID period must end with a 0 so the
        # arm returns HIGH and the wrap presents the header's long high.
        widths = {w * TICKS_PER_CYCLE for w in sid_widths(gid_frame(0xA5A5A5A4, 32, n))}
        one, two = n * 8, n * 16
        assert widths == {one, two}, f"GID{n}: unexpected widths {sorted(widths)}"
        assert t1lo <= one <= t1hi, f"GID{n}: 1T {one} outside [{t1lo},{t1hi}]"
        assert t2lo <= two <= t2hi, f"GID{n}: 2T {two} outside [{t2lo},{t2hi}]"


def test_the_GID_windows_follow_a_FIXED_hundred_tick_tolerance():
    """SID's tolerance is proportional (+/-4N for two of its four); GID's is a
    flat +/-100 for all sixteen cells.  Asserting the RULE, not the numbers,
    is what would catch a mistyped constant."""
    for n, (t1lo, t1hi, t2lo, t2hi) in GID_WINDOWS.items():
        assert (t1lo, t1hi) == (n * 8 - 100, n * 8 + 100)
        assert (t2lo, t2hi) == (n * 16 - 100, n * 16 + 100)


def test_GID64_1T_window_equals_GID32_2T_window():
    """Looks like a cross-wired constant and is not: 8*64 == 16*32."""
    assert GID_WINDOWS[64][0:2] == GID_WINDOWS[32][2:4]


#: RF/64 GID profile: min, timeout, threshold, in ticks.  The long window is
#: narrow (924..1124), so 2T is 1024.
GID64_PROFILE = (412, 1124, 924)


def _gid_decode(segs, nbits=0x140, profile=GID64_PROFILE):
    """A second reader, written apart from gid_frame so that agreement means
    something.

    Returns (period_bytes, buffer) or (reason, None).  GID carries no length: it is
    recovered by comparing the decoded buffer with itself at 4/8/12/16/20 bytes.
    """
    low, timeout, thr = profile
    s = [(lv, w * TICKS_PER_CYCLE) for lv, w in segs]
    s = s * (2 + (nbits * 4) // max(1, len(s)))
    out = [0] * 64
    i = 0
    while i + 1 < len(s):                 # hunt: a LOW, then a LONG HIGH
        if s[i][0] == 0 and s[i + 1][0] == 1 and s[i + 1][1] > thr:
            i += 2
            break
        i += 1
    else:
        return ("no header", None)
    out[0] = 1
    bit, byte_idx, done = 1, 0, 0
    while done < nbits:
        out[byte_idx] = (out[byte_idx] * 2) & 0xFF
        lvl, w = s[i]
        i += 1
        if not (low <= w <= timeout):
            return ("width out of range", None)
        if lvl == 1:
            if w > thr:                   # long high -> 1
                out[byte_idx] |= 1
            else:                         # short high -> 0, and eats a low
                nxt = s[i][1]
                i += 1
                if not (low <= nxt <= timeout):
                    return ("closing low out of range", None)
        else:
            if w <= thr:                  # short low -> 1, and eats a high
                out[byte_idx] |= 1
                nxt = s[i][1]
                i += 1
                if not (low <= nxt <= timeout):
                    return ("closing high out of range", None)
        bit = (bit + 1) & 0xFF
        if bit == 8:
            bit = 0
            byte_idx += 1
            out[byte_idx] = 0
        done += 1
    for period in (4, 8, 12, 16, 20):
        if out[0:period] == out[period:2 * period]:
            return (period, bytes(out[:period]))
    return ("no period", None)


def test_an_independent_decoder_recovers_a_period_from_every_gid_frame():
    """Long-on-HIGH is 1, long-on-LOW is 0, and a short interval costs two."""
    from stm32emu.devices.lf125 import Lf125, gid_frame

    for tag in (0x8BADF00D17, 0x0102030405, 0xFFFFFFFFFF, 0x1):
        segs = gid_frame(Lf125.gid_period(tag, 64), 64, 64)
        period, buf = _gid_decode(segs)
        assert period == 8, f"tag {tag:010x}: {period}"
        assert buf is not None and len(buf) == 8


def test_the_gid_model_rejects_a_stream_built_one_interval_per_bit():
    """One interval per bit is the wrong shape.  A model that accepted it would
    prove nothing above.
    """
    n, nbits = 64, 64
    payload = 0x8BADF00D178BADF0
    widths = [n if (payload >> (nbits - 1 - i)) & 1 else n // 2
              for i in range(nbits)]
    level, segs = 1, []
    for w in widths:
        segs.append((level, w))
        level ^= 1
    assert _gid_decode(segs)[0] != 8, \
        "the model accepts one-interval-per-bit - it is not a check"


def test_a_gid_period_must_open_with_a_1_and_close_with_a_0():
    """The header is a long high, and bit 1 leaves the pin LOW: a period ending in 1
    opens its repetition on the wrong arm and presents no header.
    """
    from stm32emu.devices.lf125 import gid_frame

    for bad in (0x7FFFFFFE, 0x80000001):
        try:
            gid_frame(bad, 32, 64)
        except ValueError:
            pass
        else:
            raise AssertionError(f"gid_frame accepted {bad:#x}")


def test_gid_period_fits_an_id_and_reports_what_it_changed():
    """Lf125.gid_period spends exactly two bits of the id on those constraints
    and is the only place that happens, so a caller can see it."""
    from stm32emu.devices.lf125 import Lf125

    got = Lf125.gid_period(0x8BADF00D17, 64)
    assert got >> 63 == 1 and got & 1 == 0
    assert got.bit_length() == 64


def test_gid_levels_alternate_and_open_high():
    from stm32emu.devices.lf125 import Lf125, gid_frame

    segs = gid_frame(Lf125.gid_period(0x8BADF00D17, 64), 64, 64)
    assert segs[0][0] == 1 and segs[0][1] == 64, "the header must be a long HIGH"
    assert segs[-1][0] == 0, "the period must end LOW so the wrap presents it"
    for a, b in zip(segs, segs[1:]):
        assert a[0] != b[0]


def test_a_length_the_decoder_cannot_express_is_refused():
    for bad in (16, 48, 200):
        try:
            gid_frame(0, bad, 50)
        except ValueError:
            continue
        raise AssertionError(f"{bad} bits should be refused")
# ---- SID: the decoder, modelled independently -----------------------------


#: One 125 kHz carrier cycle is 8 us, 16 ticks.  sid_frame speaks carrier cycles
#: and the windows are ticks.
TICKS_PER_CYCLE = 16


def _sid_decode(segs, profile=(1736, 1336, 800, 300, 1200, 800)):
    """A second SID reader, written apart from sid_frame so that agreement means
    something.

    Returns (ok, bits).  `bits` matters as much as `ok`: a count that is not a
    multiple of 32 is refused, however well every interval fits its window.
    """
    ae, b0, b2, b4, b6, b8 = profile
    s = [(lvl, w * TICKS_PER_CYCLE) for lvl, w in segs] * 3   # it loops
    i, bits, guard = 2, 0, 0          # past the sync: 3T high + 1T low
    _, w = s[i]               # width_first, a HIGH
    i += 1
    if not (b8 < w < ae):
        return ("reject width_first", bits)
    if b0 >= w:
        _, lo = s[i]
        i += 1
        if b6 < lo:
            return ("reject low0", bits)
    while guard < 4096:
        guard += 1
        if s[i][0] == 1:                          # ---- HIGH arm
            _, h = s[i]
            i += 1
            if ae < h:
                return ("reject h2", bits)
            if b0 < h < ae:                       # 3T -> end of frame
                _, lo = s[i]
                i += 1
                return (b4 < lo < b2 or "reject eof low", bits)
            if b8 >= h:                           # short high -> 0, eats a low
                _, lo = s[i]
                i += 1
                if b6 < lo:
                    return ("reject l2", bits)
        else:                                     # ---- LOW arm
            _, lo = s[i]
            i += 1
            if b6 < lo:
                return ("reject width_l", bits)
            if b8 >= lo:                          # short low -> 1, eats a high
                _, h = s[i]
                i += 1
                if ae < h:
                    return ("reject width_h", bits)
                if b0 < h < ae:
                    _, lo2 = s[i]
                    i += 1
                    return (b4 < lo2 < b2 or "reject eof low", bits)
        bits += 1
        if bits >= 0xA4:
            return ("bit cap", bits)
    return ("no end of frame", bits)


def test_an_independent_decoder_accepts_every_sid_frame():
    """Encode, then decode with the model above.  The payloads are chosen to
    exercise the arm state machine's four transitions and its two extremes -
    all-zeroes never leaves one arm, all-ones never leaves the other."""
    from stm32emu.devices.lf125 import sid_frame

    for payload in (0x8BADF00D17BEEF01, 0, (1 << 64) - 1,
                    0xAAAAAAAAAAAAAAAA, 0x5555555555555555):
        segs = sid_frame(payload, 64, 64)
        ok, bits = _sid_decode(segs)
        assert ok is True, f"payload {payload:016x}: {ok}"
        assert bits == 64, f"payload {payload:016x} decoded {bits} bits"
        assert bits % 32 == 0


def test_the_model_rejects_a_stream_built_one_interval_per_bit():
    """One interval per bit is the wrong shape; the model must reject it."""
    one_t, two_t, three_t = 32, 64, 96
    widths = [three_t, one_t, two_t]
    # A 40-bit id repeated to fill 64 bits, as set_sid does.
    payload = 0
    while payload.bit_length() <= 64:
        payload = (payload << 40) | 0x8BADF00D17
    payload &= (1 << 64) - 1
    for i in range(62):
        widths.append(one_t if (payload >> (61 - i)) & 1 else two_t)
    if len(widths) % 2:
        widths.append(one_t)
    level, segs = 1, []
    for w in widths:
        segs.append((level, w))
        level ^= 1
    ok, bits = _sid_decode(segs)
    assert not (ok is True and bits == 64),         "the model accepts one interval per bit - not a check"
    # 43 bits, not a multiple of 32: a stronger check than "rejects".
    assert (ok, bits) == (True, 43),         f"expected the observed (True, 43), got ({ok}, {bits})"


def test_sid_levels_alternate_across_the_loop_seam():
    """An odd segment count merges the last interval into the opening 3T and
    destroys the sync the hunt looks for.  The arm state machine makes this
    structural rather than a parity fix-up, so it is asserted for payloads
    that end on each arm."""
    from stm32emu.devices.lf125 import sid_frame

    for payload in (0, (1 << 64) - 1, 0x8BADF00D17BEEF01, 0xAAAAAAAAAAAAAAAA):
        segs = sid_frame(payload, 64, 64)
        assert len(segs) % 2 == 0, f"payload {payload:016x}: {len(segs)} segments"
        for a, b in zip(segs, segs[1:]):
            assert a[0] != b[0], f"payload {payload:016x}: adjacent segments at one level"
        assert segs[0][0] == 1 and segs[-1][0] == 0
# ---- T5577: the tag ACTS on the downlink -----------------------------------


def _tag():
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

    return Lf125(_Cfg(), _Bus(), 84_000_000)


def _feed(tag, frames):
    """Synthesise the carrier gating of a reader writing frames.

    Each frame opens with the lead-in gap and then emits one cell per bit:
    carrier ON for the bit's width, then the fixed inter-cell gap.  Built from
    the tag's OWN constants so the test cannot drift from the decoder, and fed
    as edges rather than through a timer so it needs no emulator.
    """
    t = 0
    edges = []
    for bits in frames:
        edges.append((t, False))
        t += tag.DL_LEADIN_TICKS * tag.TICK_CYCLES
        for b in bits:
            edges.append((t, True))
            t += (tag.DL_BIT1_TICKS if b else tag.DL_BIT0_TICKS) * tag.TICK_CYCLES
            edges.append((t, False))
            t += tag.DL_GAP_TICKS * tag.TICK_CYCLES
        # A 20 ms tail follows every frame, not just the last.
        edges.append((t, True))
        t += 40_000 * tag.TICK_CYCLES
    tag._dl_edges = edges


def _write_frame(block, data_bits, password_bits=None):
    """One T5577 write frame."""
    opcode = [1, 0]
    lock = [0]
    addr = [(block >> (2 - i)) & 1 for i in range(3)]
    if password_bits is None:
        return opcode + lock + data_bits + addr
    return opcode + password_bits + lock + data_bits + addr


def test_a_written_tag_replays_the_id_that_was_written():
    """The round trip the whole downlink model exists for.

    Blocks 1 and 2 ARE the 64-bit EM4100 frame, in that order, so a tag that stored them must replay exactly the frame
    the id encodes.  Checked against em4100_frame, which is the same function
    the READ side is built on, so agreement here means a read of this
    tag returns the id that was written.
    """
    from stm32emu.devices.lf125 import em4100_frame, manchester

    tag = _tag()
    new_id = 0x8BADF00D17
    frame = em4100_frame(new_id)
    assert len(frame) == 64
    pwd = [0] * 32
    _feed(tag, [
        _write_frame(1, frame[:32], pwd),
        _write_frame(2, frame[32:], pwd),
    ])
    decoded = tag.t5577_apply()

    assert [d["block"] for d in decoded] == [1, 2]
    assert all(d["bits"] == tag.T5577_WRITE_PWD_BITS for d in decoded)
    assert tag.t5577_frame_bits() == frame
    # ...and the tag now REPLAYS it, which is what a firmware read would see.
    assert tag._half_bits == manchester(frame)


def test_an_unpassworded_write_is_decoded_too():
    """The password and config blocks carry no password and are 38 bits.  A model
    that only understood the 70-bit form would store neither block 7 nor 0."""
    tag = _tag()
    cfg = [(0x50801400 >> (31 - i)) & 1 for i in range(32)]
    _feed(tag, [_write_frame(0, cfg)])
    decoded = tag.t5577_apply()
    assert len(decoded) == 1
    assert decoded[0]["bits"] == tag.T5577_WRITE_BITS
    assert decoded[0]["block"] == 0
    assert decoded[0]["password"] is None
    assert tag.t5577_blocks[0] == 0x50801400


def test_a_half_written_tag_does_not_start_replaying():
    """Block 1 alone is half a frame.  Replaying it would put a stream on the
    pin whose parity fails, and 'the read broke after a partial write' is far
    worse to debug than a tag that has not started yet."""
    tag = _tag()
    before = list(tag._half_bits)
    _feed(tag, [_write_frame(1, [1] * 32, [0] * 32)])
    tag.t5577_apply()
    assert tag.t5577_blocks[1] == (1 << 32) - 1
    assert tag.t5577_frame_bits() is None
    assert tag._half_bits == before


def test_a_frame_of_an_unknown_length_is_reported_not_guessed():
    """The reader sending something this model does not understand is a
    finding.  Rounding it to the nearer layout would turn one into a pass."""
    tag = _tag()
    _feed(tag, [[1, 0, 1, 1, 0]])
    decoded = tag.t5577_apply()
    assert len(decoded) == 1
    assert decoded[0]["block"] is None
    assert decoded[0]["bits"] == 5
    assert not tag.t5577_blocks


def test_frames_are_split_on_the_LEAD_IN_gap_not_a_bit_count():
    """The boundary is in the signal: a sender opens every frame with
    a 560 tick gap where the between-cell gap is 288."""
    tag = _tag()
    _feed(tag, [[1, 0, 1], [0, 1], [1, 1, 1, 0]])
    assert [len(f) for f in tag.downlink_frames()] == [3, 2, 4]
def test_a_foreign_dialect_does_not_destroy_the_T5577_frames_before_it():
    """A sender may try several programming dialects.  Cells that are not T5577
    must not throw away the T5577 frames that came first - which are the ones
    under test.
    """
    from stm32emu.devices.lf125 import em4100_frame

    tag = _tag()
    frame = em4100_frame(0x8BADF00D17)
    pwd = [0] * 32
    _feed(tag, [
        _write_frame(1, frame[:32], pwd),
        _write_frame(2, frame[32:], pwd),
    ])
    # ...then a later dialect's cells, at a width no T5577 setter programmes.
    t = tag._dl_edges[-1][0] + 40_000 * tag.TICK_CYCLES
    for _ in range(6):
        tag._dl_edges.append((t, True))
        t += 90 * tag.TICK_CYCLES          # between 0 and a tail: foreign
        tag._dl_edges.append((t, False))
        t += tag.DL_GAP_TICKS * tag.TICK_CYCLES
    tag._dl_edges.append((t, True))

    tag.t5577_apply()
    assert tag.dl_foreign == 6, f"counted {tag.dl_foreign} foreign run(s)"
    assert tag.t5577_frame_bits() == frame, "the T5577 frames were lost"


def test_the_strict_single_frame_api_still_refuses_what_it_cannot_read():
    """downlink_bits keeps RAISING.  It exists for the single-frame
    sender test, where an unreadable cell IS the finding - only the
    block decoder needs to tolerate a stream of mixed dialects."""
    tag = _tag()
    t = 0
    tag._dl_edges = [(t, False), (t + 100, True), (t + 100 + 90 * tag.TICK_CYCLES, False)]
    try:
        tag.downlink_bits()
    except ValueError:
        return
    raise AssertionError("downlink_bits accepted a cell it cannot classify")

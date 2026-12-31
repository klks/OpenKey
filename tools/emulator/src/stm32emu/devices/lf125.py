# SPDX-License-Identifier: GPL-3.0-or-later
"""A 125 kHz LF tag in the reader's field, as one GPIO pin.

The reader's front end demodulates in analogue and the MCU sees one digital pin,
so no carrier, antenna or coil is modelled: this device drives that pin with the
bit stream a tag would modulate onto the field.

* The demodulated input is PB5 on the OpenKey board.
* Widths are given in 0.5 us ticks (2 MHz).  An EM4100 half-bit at 125 kHz is
  256 us, 512 ticks.
* The bit period follows the carrier: one carrier cycle is ``TIM4.ARR + 1``, so
  EM4100's 64 cycles per bit cover every band.  A board can pin
  ``half_bit_cycles`` instead.
* It is a pull model: ``GpioBus`` calls a read callback on every IDR read and
  the level is computed from the emulated clock, so nothing can drift.

Carrier-gated writes from the reader are decoded as T5577 commands.  The tag's
load modulation depth is not modelled.
"""

from __future__ import annotations

import atexit
import json
import logging
import os
from typing import TYPE_CHECKING

from ..config import Lf125Config
from ..util import parse_pin
from .base import ExtDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

#: EM4100 modulates one bit per 64 carrier cycles ("RF/64").
EM4100_CYCLES_PER_BIT = 64

#: HID Prox is FSK: the bit is carried by the period of the demodulated square
#: wave, on two sub-carriers, RF/8 and RF/10.
HID_SHORT_CYCLES = 8
HID_LONG_CYCLES = 10

#: Frame rules: a sync run of >= 3 like periods, then exactly 96 cells.
HID_SYNC_RUN = 4
HID_CELLS = 96

#: Capture tick rate: one captured width is 0.5 us.
TIM10_HZ = 2_000_000


def load_capture(path: str, run: int = 0) -> list[int]:
    """Envelope widths out of a capture file, in 0.5 us ticks.

    Accepts a single capture with a `widths` list, and a repeat capture with
    `runs: [{widths: ...}, ...]`.
    """
    with open(path, encoding="utf-8") as fh:
        doc = json.load(fh)
    widths = doc.get("widths")
    if widths is None:
        runs = doc.get("runs") or []
        if not runs:
            raise ValueError(f"{path}: no `widths` and no `runs`")
        widths = runs[run]["widths"]
    if len(widths) < 2:
        raise ValueError(f"{path}: {len(widths)} widths is not a waveform")
    if any(int(w) <= 0 for w in widths):
        raise ValueError(f"{path}: a width of 0 ticks cannot be replayed")
    return [int(w) for w in widths]


#: A blank field reads low, so a gap longer than a half-bit can be expressed.
IDLE_LEVEL = False


def em4100_frame(tag_id: int) -> list[int]:
    """The 64-bit EM4100 frame for a 40-bit id, as a list of 0/1.

    Nine 1s of header, ten rows of <4 data bits><even row parity>, four column
    parity bits, then a 0 stop bit.  9 + 50 + 4 + 1 = 64.
    """
    if not 0 <= tag_id < (1 << 40):
        raise ValueError(f"an EM4100 id is 40 bits, got {tag_id:#x}")
    bits = [1] * 9
    columns = [0, 0, 0, 0]
    for row in range(10):
        nibble = (tag_id >> (36 - 4 * row)) & 0xF
        row_bits = [(nibble >> (3 - i)) & 1 for i in range(4)]
        for i, b in enumerate(row_bits):
            columns[i] ^= b
        bits += row_bits + [sum(row_bits) & 1]
    bits += columns
    bits.append(0)
    assert len(bits) == 64, len(bits)
    return bits


def manchester(bits: list[int]) -> list[int]:
    """One bit -> two half-bits.  1 = high then low, 0 = low then high.

    The polarity is a convention.  Try inverting it first if a seeded id reads back
    complemented.
    """
    out: list[int] = []
    for b in bits:
        out += [1, 0] if b else [0, 1]
    return out


def hid_payload_bits(tag_id: int) -> int:
    """Carry a 40-bit id in a 93-bit payload whose runs are always encodable.

    `hid_frame` refuses a run of more than three 1s or four 0s, so each id bit is
    sent as a pair (1 -> "10", 0 -> "01"), which bounds every run at 2 and is
    reversible.  This is not the wire format of a real HID credential.
    """
    # Leading zero: the 3-bit header of ones would otherwise join a leading 1 into
    # a run of 4, which cannot be encoded.
    bits = [0]
    for i in range(40):
        bits += [1, 0] if (tag_id >> (39 - i)) & 1 else [0, 1]
    while len(bits) < 93:
        bits.append(len(bits) % 2)
    value = 0
    for b in bits[:93]:
        value = (value << 1) | b
    return value


def hid_frame(payload: int, cells: int = HID_CELLS) -> list[int]:
    """HID as a list of sub-carrier periods, in carrier cycles.

    The waveform is the run-length encoding of a 96-bit NRZ stream, not a per-bit
    schedule.  A k-bit run lasts 5k long periods (RF/10, bit 1) or about 6.25k
    short ones (RF/8, bit 0), since both must take the same time.  At most 3 ones
    and 4 zeros in a row can be expressed.  The frame opens with three 1 bits.
    """
    if cells != HID_CELLS:
        raise ValueError("the decoder sums symbol values to exactly 96")
    bits = [1, 1, 1] + [(payload >> (cells - 4 - i)) & 1 for i in range(cells - 3)]

    runs: list[tuple[int, int]] = []
    for b in bits:
        if runs and runs[-1][0] == b:
            runs[-1] = (b, runs[-1][1] + 1)
        else:
            runs.append((b, 1))

    out: list[int] = []
    for value, k in runs:
        if value == 1:
            if k > 3:
                raise ValueError(f"a run of {k} ones cannot be encoded (max 3)")
            out += [HID_LONG_CYCLES] * (5 * k)
        else:
            if k > 4:
                raise ValueError(f"a run of {k} zeros cannot be encoded (max 4)")
            out += [HID_SHORT_CYCLES] * round(6.25 * k)
    return out


def hid_runs(schedule: list[int]) -> list[int]:
    """Run lengths of equal periods, which is what the firmware actually sees.

    Exposed so a test can assert the decoder's rules directly instead of
    trusting the generator.
    """
    runs, n = [], 0
    for i, v in enumerate(schedule):
        if i and v != schedule[i - 1]:
            runs.append(n)
            n = 0
        n += 1
    runs.append(n)
    return runs


def gid_frame(payload: int, nbits: int, n: int) -> list[tuple[int, int]]:
    """GID as (level, carrier-cycle) segments.

    The coding depends on the pin level at the start of each bit (the "arm"):

        pin HIGH:  long high          -> 1, 1 interval
                   short high + low   -> 0, 2 intervals
        pin LOW:   long low           -> 0, 1 interval
                   short low + high   -> 1, 2 intervals

    Bit 0 always leaves the pin HIGH and bit 1 LOW.  So the first bit must be 1
    (the header is a long high) and the last 0 (so the next repetition opens with
    one).

    A reader recovers the length by comparing the buffer with itself at 4, 8, 12,
    16 and 20 byte offsets, so `nbits` is limited to those five periods.
    """
    if n <= 0:
        raise ValueError("RF/N divisor must be positive")
    if nbits not in (32, 64, 96, 128, 160):
        raise ValueError("GID length must be one of the 4/8/12/16/20-byte offsets")
    if not (payload >> (nbits - 1)) & 1:
        raise ValueError("a GID period must start with a 1 - the header is a "
                         "LONG HIGH, which is read as a 1 bit")
    if payload & 1:
        raise ValueError("a GID period must end with a 0, or the arm is left "
                         "LOW and the next repetition opens with no long high")
    one_t, two_t = n // 2, n

    segs: list[tuple[int, int]] = []
    arm = 1
    for i in range(nbits):
        bit = (payload >> (nbits - 1 - i)) & 1
        if arm:
            if bit:
                segs.append((1, two_t))
                arm = 0
            else:
                segs += [(1, one_t), (0, one_t)]
        else:
            if bit:
                segs += [(0, one_t), (1, one_t)]
            else:
                segs.append((0, two_t))
                arm = 1
    return segs


def sid_frame(payload: int, nbits: int, n: int) -> list[tuple[int, int]]:
    """SID as (level, carrier-cycle) segments.

    The coding depends on the pin level at the start of each bit (the "arm"):

        pin LOW:   2T low             -> 0, 1 interval
                   1T low + high      -> 1, 2 intervals
        pin HIGH:  2T high            -> 1, 1 interval
                   1T high + low      -> 0, 2 intervals

    Frame layout:

      * `[3T high][1T low]` - sync, which is also the end of the previous frame.
      * `[2T high][1T low]` - a leading 0 that is not counted in `nbits`.
      * `nbits` bits through the state machine above; a multiple of 32.
      * one extra 1T low if the last bit leaves the arm LOW.

    Every emission leaves the pin at the level the next starts from, so levels
    alternate across the loop seam.
    """
    if n <= 0:
        raise ValueError("RF/N divisor must be positive")
    if nbits % 32:
        raise ValueError("SID bit count must be a multiple of 32")
    if nbits > 0xA4:
        raise ValueError("the decoder caps at 0xA4 bits")
    one_t, two_t, three_t = n // 2, n, (3 * n) // 2

    segs = [(1, three_t), (0, one_t)]        # sync / end-of-frame
    segs += [(1, two_t), (0, one_t)]         # width_first, and the low it eats
    arm = 1                                   # the loop starts on the HIGH arm
    for i in range(nbits):
        bit = (payload >> (nbits - 1 - i)) & 1
        if arm:
            if bit:
                segs.append((1, two_t))
                arm = 0
            else:
                segs += [(1, one_t), (0, one_t)]
        else:
            if bit:
                segs += [(0, one_t), (1, one_t)]
            else:
                segs.append((0, two_t))
                arm = 1
    if not arm:
        segs.append((0, one_t))
    return segs


def sid_widths(segs: list[tuple[int, int]]) -> list[int]:
    """Just the interval widths - what a reader's stopwatch returns."""
    return [w for _, w in segs]


class Lf125(ExtDevice):
    """An EM4100 tag answering on one GPIO pin."""

    def __init__(self, config: Lf125Config, gpio_bus, hclk: int, paths=None):
        self.config = config
        self.name = config.name or "LF125"
        self.peripheral = ""            # not on a bus; it drives a pin
        self.bus = gpio_bus
        self.hclk = hclk or 84_000_000
        self.TICK_CYCLES = max(1, self.hclk // TIM10_HZ)
        self.port, self.pin = parse_pin(config.pin)

        self.present = bool(config.present)
        self.tag_id = int(config.tag_id, 0) if isinstance(config.tag_id, str) else int(config.tag_id)
        self.half_bit_cycles = config.half_bit_cycles or 0
        #: The tag's resonant band and how far off it still answers.  0.0 means
        #: "answer any carrier", so this cannot use `or` for the default.
        _ck = getattr(config, "carrier_khz", None)
        self.carrier_khz = 125.0 if _ck is None else float(_ck)
        _bw = getattr(config, "bandwidth_pct", None)
        self.bandwidth_pct = 8.0 if _bw is None else float(_bw)
        #: RF/N.  EM4100 is RF/64; SID/GID come in 64/50/40/32.
        self.bit_rate_div = int(getattr(config, "bit_rate_div", 0) or EM4100_CYCLES_PER_BIT)

        self._half_bits = manchester(em4100_frame(self.tag_id))
        #: Non-empty only for formats whose cells differ in length (FSK).  Each
        #: entry is (level, duration in CARRIER CYCLES).
        self._segments: list[tuple[int, int]] = []
        #: The stream the tag was SEEDED with, taken the first time a replay
        #: would overwrite it, so a tag can come back from read mode or from a
        #: partial write to what the board file declared.  None until needed.
        self._seed: tuple[list[int], list[tuple[int, int]]] | None = None
        self._segment_ends: list[int] = []
        self._segment_total = 0
        self.fmt = str(getattr(config, "fmt", "em4100") or "em4100")
        # One entry point, so a board and the GUI agree on what a format name means.
        self.set_format(self.fmt)
        #: Block a T5577 regular read last addressed, or None.  The tag then shifts out
        #: that block instead of its EM4100 frame.
        self.t5577_read_addr = None
        #: Count of IDR reads that reached us, proof that the pin was actually read.
        self.reads = 0

        #: Set LF125_TRACE=<path> to record every level change this tag presents, with
        #: the cycle and TIM4 ARR in force.
        self._trace_path = os.environ.get("LF125_TRACE") or ""
        self._trace: list[tuple[int, int, int]] = []
        self._trace_last: bool | None = None
        if self._trace_path:
            atexit.register(self._dump_trace)

        #: DOWNLINK - what the READER sends to the tag.  A list of
        #: (cpu_cycle, carrier_on) transitions, appended by _on_carrier.
        #: Empty until armed; arming is lazy, see arm_downlink.
        self._dl_edges: list[tuple[int, bool]] = []
        self._dl_seq = 0
        self._dl_applied_seq = 0
        self.dl_live_log: list[tuple[int, int | None]] = []
        self._dl_armed = False
        self._dl_on: bool | None = None
        self._dl_cache_clear()

        #: T5577 block store, block number -> 32-bit word, filled by
        #: t5577_apply from the decoded downlink.  Empty means "never
        #: written", which is a different state from "written with zeroes".
        self.t5577_blocks: dict[int, int] = {}

        #: Carrier-ON runs that are not T5577 cells (another programming dialect).  All
        #: foreign means no T5577 frame was sent.
        self.dl_foreign = 0

        #: REPLAY.  Cumulative segment ends in CPU CYCLES, so the lookup is the
        #: same binary search the segment path uses - but against the CPU clock
        #: rather than against carrier cycles, because a capture is real time.
        self._replay: list[int] = []
        self._replay_ends: list[int] = []
        self._replay_total = 0
        self._replay_path = str(getattr(config, "widths_file", "") or "")
        self._replay_level0 = bool(getattr(config, "widths_first_level", True))
        if self._replay_path:
            src = paths.resolve(self._replay_path) if paths is not None else self._replay_path
            self._replay = load_capture(str(src), int(getattr(config, "widths_run", 0) or 0))
            per_tick = self.hclk // TIM10_HZ
            if per_tick <= 0:
                raise ValueError(f"hclk {self.hclk} is below TIM10's 2 MHz")
            acc = 0
            for w in self._replay:
                acc += w * per_tick
                self._replay_ends.append(acc)
            self._replay_total = acc
            log.info("%s: replaying %d captured widths (%.1f us) from %s",
                     self.name, len(self._replay), sum(self._replay) / 2.0,
                     self._replay_path)

        # Not pure: reading it counts, arms the downlink and digests commands.
        # The panel drawing its GPIO list used to do all three every frame.
        gpio_bus.add_read_callback(self.port, self.pin, self._level, pure=False)

    # The reader talks to the tag by gating its own carrier: a bit is how long the
    # carrier stays on before a fixed gap, so the downlink is visible as TIM4 CEN
    # transitions.
    #
    # It is observed edge by edge through the timer's channel listener.  Sampling
    # would alias: devices are only pumped every `interrupt_period` instructions.

    #: TIM4_CH3 is PB8, the LF carrier.  Channel 3, not 1.
    CARRIER_CHANNEL = 3

    def arm_downlink(self, sys: "System") -> bool:
        """Subscribe to the carrier gate.  Idempotent; True once listening.

        Lazy because a device is built before any peripheral exists - there is
        no `sys` in __init__ - and because DeviceRegistry has no reset fan-out,
        so ExtDevice.reset is never called for a GPIO-attached device at all.
        A runner that wants to watch a write with no intervening PB5 read can
        call this directly.
        """
        if self._dl_armed:
            return True
        tim4 = sys.peripherals.get("TIM4")
        if tim4 is None or not hasattr(tim4, "add_channel_listener"):
            return False
        tim4.add_channel_listener(self.CARRIER_CHANNEL, self._on_carrier)
        self._dl_armed = True
        return True

    def _on_carrier(self, sys: "System", channel: int, state) -> None:
        """The carrier started or stopped driving.

        `state` is channel_pwm's (frequency, duty) or None, and None covers
        every way the field can be off - CEN clear, the channel disabled, or
        the mode not PWM - which is exactly the distinction a tag cares about.
        """
        on = state is not None
        if on == self._dl_on:
            return
        self._dl_on = on
        clock = getattr(sys, "clock", None)
        now = getattr(clock, "cycles", None) if clock is not None else None
        if now is None:
            return
        self._dl_edges.append((now, on))
        self._dl_seq += 1

    def downlink_runs(self) -> list[tuple[bool, int]]:
        """The observed carrier as (on, duration_in_cycles) runs.

        The final run is open-ended and is dropped: its duration is not known
        until the level changes again, and a half-measured cell classified as
        a bit would be an invented one.
        """
        out = []
        for (t0, on), (t1, _) in zip(self._dl_edges, self._dl_edges[1:]):
            out.append((on, t1 - t0))
        return out

    #: T5577 cell widths in 0.5 us ticks: lead-in gap 560, cell gap 288, '0' carrier
    #: 320, '1' carrier 800.  A tick is 42 CPU cycles at 84 MHz; __init__ derives it
    #: from the board's `hclk`.
    TICK_CYCLES = 42
    DL_BIT0_TICKS = 320
    DL_BIT1_TICKS = 800
    DL_GAP_TICKS = 288
    DL_LEADIN_TICKS = 560

    #: A carrier-ON run at least this many times a '1' cell is the tail after a
    #: frame, not a bit.
    DL_TAIL_FACTOR = 2.0

    def _dl_classify(self, ticks: float, tolerance: float = 0.25,
                     strict: bool = True):
        """A carrier-ON run: 0, 1, "tail", or "foreign" (when not `strict`).

        A sender of several frames leaves a long carrier-ON tail between each pair, so
        tails are expected in the middle of a capture, not only at its end.
        """
        for value, want in ((0, self.DL_BIT0_TICKS), (1, self.DL_BIT1_TICKS)):
            if abs(ticks - want) <= tolerance * want:
                return value
        if ticks >= self.DL_TAIL_FACTOR * self.DL_BIT1_TICKS:
            return "tail"
        if not strict:
            # A sender may try several programming dialects in turn.  Skip and count
            # the cells that are not T5577 rather than lose the frames that were.
            return "foreign"
        raise ValueError(
            f"carrier held for {ticks:.0f} TIM10 ticks, which is neither a '0' "
            f"({self.DL_BIT0_TICKS}) nor a '1' ({self.DL_BIT1_TICKS}) nor long "
            f"enough to be the inter-frame tail; the reader is not sending the "
            f"frame this model decodes"
        )

    def downlink_bits(self, tolerance: float = 0.25) -> list[int]:
        """Decode the carrier-on runs into bits, MSB-first as sent.

        A '0' is a short carrier burst and a '1' a long one - NOT the gap,
        which is the same 288 ticks for both.  Anything that matches neither
        width within `tolerance` raises, rather than being rounded to the
        nearer: a stream this model cannot explain is a finding, and silently
        classifying it would turn one into a pass.
        """
        bits: list[int] = []
        for on, cycles in self.downlink_runs():
            if not on:
                continue
            value = self._dl_classify(cycles / self.TICK_CYCLES, tolerance)
            if value != "tail":
                bits.append(value)
        return bits

    def downlink_reset(self) -> None:
        """Forget what has been seen, so one run can watch several frames."""
        self._dl_edges.clear()
        self._dl_on = None
        self._dl_seq += 1
        self._dl_cache_clear()

    # t5577_apply runs on every new carrier edge, so frames that have closed are
    # framed and applied once and only the open tail is looked at again.  The public
    # accessors still see the whole capture.

    #: The framing t5577_apply uses, and so the only one worth caching.
    _DL_APPLY_TOLERANCE = 0.25

    def _dl_cache_clear(self) -> None:
        self._dl_cache_list = self._dl_edges
        self._dl_runs_done = 0              # runs (edge pairs) already framed
        self._dl_closed: list[list[int]] = []
        self._dl_cur: list[int] = []        # the frame still open
        self._dl_foreign_total = 0
        self._dl_applied_frames = 0         # closed frames already applied
        self._dl_decoded: list[dict] = []
        #: Net effect of the closed frames: last write per block, and the last
        #: read-address change as (changed?, value). See t5577_apply.
        self._dl_net_blocks: dict[int, int] = {}
        self._dl_net_read: tuple[bool, int | None] = (False, None)

    def _dl_advance(self) -> None:
        """Frame the runs completed since the last call."""
        edges = self._dl_edges
        if edges is not self._dl_cache_list or len(edges) - 1 < self._dl_runs_done:
            self._dl_cache_clear()          # the list was replaced or shrank
            edges = self._dl_edges
        tolerance = self._DL_APPLY_TOLERANCE
        for i in range(self._dl_runs_done, len(edges) - 1):
            (t0, on), (t1, _) = edges[i], edges[i + 1]
            ticks = (t1 - t0) / self.TICK_CYCLES
            if not on:
                if abs(ticks - self.DL_LEADIN_TICKS) <= tolerance * self.DL_LEADIN_TICKS:
                    self._dl_close()
                continue
            value = self._dl_classify(ticks, tolerance, strict=False)
            if value == "foreign":
                self._dl_foreign_total += 1
                self._dl_close()
            elif value == "tail":
                self._dl_close()
            else:
                self._dl_cur.append(value)
        self._dl_runs_done = max(self._dl_runs_done, len(edges) - 1)

    def _dl_close(self) -> None:
        if self._dl_cur:
            self._dl_closed.append(self._dl_cur)
            self._dl_cur = []

    # The tag decodes the frames, keeps the blocks and replays what was written, so a
    # write can be read back.  Frame layouts:
    #
    #   38 bits: opcode(2)              lock(1) data(32) address(3)
    #   70 bits: opcode(2) password(32) lock(1) data(32) address(3)

    T5577_WRITE_BITS = 38
    T5577_WRITE_PWD_BITS = 70
    #: A regular read is the write frame without its data:
    #:     opcode(2) [password(32)] lock(1) address(3)
    #: 38 bits is also a password-less write.  As on a real T5577, the tag's password
    #: configuration decides: a 38-bit frame is a write unless a password was set.
    T5577_READ_BITS = 6
    T5577_READ_PWD_BITS = 38

    def downlink_frames(self, tolerance: float = 0.25,
                        strict: bool = True) -> list[list[int]]:
        """Split the observed cells into frames on the lead-in gap.

        Every frame opens with a gap longer than the one between cells, so the boundary
        is in the signal and a bad frame cannot run into the next.
        """
        if tolerance == self._DL_APPLY_TOLERANCE and not strict:
            self._dl_advance()
            self.dl_foreign = self._dl_foreign_total
            frames = [list(f) for f in self._dl_closed]
            if self._dl_cur:
                frames.append(list(self._dl_cur))
            return frames
        frames: list[list[int]] = []
        cur: list[int] = []
        for on, cycles in self.downlink_runs():
            ticks = cycles / self.TICK_CYCLES
            if not on:
                if abs(ticks - self.DL_LEADIN_TICKS) <= tolerance * self.DL_LEADIN_TICKS:
                    if cur:
                        frames.append(cur)
                        cur = []
                continue
            value = self._dl_classify(ticks, tolerance, strict)
            if value == "foreign":
                # Not a cell this model understands: it ends any T5577 frame in
                # progress, exactly as a tail does.
                self.dl_foreign += 1
                if cur:
                    frames.append(cur)
                    cur = []
                continue
            if value == "tail":
                # The long carrier after a frame ends it, even if no lead-in follows.
                if cur:
                    frames.append(cur)
                    cur = []
                continue
            cur.append(value)
        if cur:
            frames.append(cur)
        return frames

    @staticmethod
    def _bits_to_int(bits: list[int]) -> int:
        value = 0
        for b in bits:
            value = (value << 1) | b
        return value

    def t5577_apply(self) -> list[dict]:
        """Decode every observed frame and store the blocks it writes.

        Returns one dict per frame so a runner can assert on the DECODED
        fields - block number, data, whether a password was carried - rather
        than on a bit string, which is what makes a failure legible.

        A frame whose length is neither layout is recorded with its length and
        skipped rather than guessed at: the reader sending something this model
        does not understand is a finding.
        """
        # Closed frames are decoded once, as they close; the open one on every call.
        # Their net effect (last write per block, last read-address change) is laid over
        # the current state, which equals re-applying the whole history.
        self._dl_advance()
        self.dl_foreign = self._dl_foreign_total
        for bits in self._dl_closed[self._dl_applied_frames:]:
            rec = self._t5577_decode(bits)
            self._dl_decoded.append(rec)
            if rec.get("op") == "write":
                self._dl_net_blocks[rec["block"]] = rec["data"]
                self._dl_net_read = (True, None)
            elif rec.get("op") == "read":
                self._dl_net_read = (True, rec["block"])
        self._dl_applied_frames = len(self._dl_closed)
        self.t5577_blocks.update(self._dl_net_blocks)
        if self._dl_net_read[0]:
            self.t5577_read_addr = self._dl_net_read[1]
        decoded = list(self._dl_decoded)
        if self._dl_cur:
            decoded.append(self._t5577_frame(list(self._dl_cur)))
        self._t5577_replay()
        return decoded

    def _t5577_frame(self, bits: list[int]) -> dict:
        """Decode one frame and act on it: store a written block, or latch a
        regular read's address."""
        rec = self._t5577_decode(bits)
        if rec.get("op") == "read":
            self.t5577_read_addr = rec["block"]
        elif rec.get("op") == "write":
            # A write leaves regular-read mode.
            self.t5577_read_addr = None
            self.t5577_blocks[rec["block"]] = rec["data"]
        return rec

    def _t5577_decode(self, bits: list[int]) -> dict:
        """One frame's fields, with no effect on the tag."""
        if len(bits) == self.T5577_WRITE_BITS:
            rec = {
                "bits": len(bits),
                "opcode": self._bits_to_int(bits[0:2]),
                "password": None,
                "lock": bits[2],
                "data": self._bits_to_int(bits[3:35]),
                "block": self._bits_to_int(bits[35:38]),
            }
        elif len(bits) == self.T5577_WRITE_PWD_BITS:
            rec = {
                "bits": len(bits),
                "opcode": self._bits_to_int(bits[0:2]),
                "password": self._bits_to_int(bits[2:34]),
                "lock": bits[34],
                "data": self._bits_to_int(bits[35:67]),
                "block": self._bits_to_int(bits[67:70]),
            }
        elif len(bits) == self.T5577_READ_BITS:
            rec = {
                "bits": len(bits),
                "op": "read",
                "opcode": self._bits_to_int(bits[0:2]),
                "password": None,
                "lock": bits[2],
                "data": None,
                "block": self._bits_to_int(bits[3:6]),
            }
            return rec
        else:
            return {"bits": len(bits), "block": None,
                    "why": "neither a 6-bit read nor a 38/70-bit write"}
        rec["op"] = "write"
        return rec

    def _t5577_replay(self) -> None:
        """Replay what was written, if the tag now holds a complete frame.

        A T5577 emulating EM4100 shifts out its raw data blocks, so blocks 1 and 2 are
        the 64-bit frame.  Nothing changes until both are present: half a frame would
        only fail parity.
        """
        # A regular read overrides the EM4100 stream: the addressed block, 32 bits,
        # until reset.
        if self.t5577_read_addr is not None:
            self._seed_snapshot()
            # An unwritten block shifts out zeros.  Block 0's factory default is not
            # modelled.
            word = self.t5577_blocks.get(self.t5577_read_addr, 0)
            bits = [(word >> (31 - i)) & 1 for i in range(32)]
            self._segments = []
            self._half_bits = manchester(bits)
            return
        if 1 not in self.t5577_blocks or 2 not in self.t5577_blocks:
            # Restore, not just return: an earlier block read replaced the seeded stream.
            self._seed_restore()
            return
        self._seed_snapshot()
        bits: list[int] = []
        for block in (1, 2):
            word = self.t5577_blocks[block]
            bits += [(word >> (31 - i)) & 1 for i in range(32)]
        self._segments = []          # a written tag replays the grid, not FSK
        self._half_bits = manchester(bits)

    def _seed_snapshot(self) -> None:
        if self._seed is None:
            self._seed = (list(self._half_bits), list(self._segments))

    def _seed_restore(self) -> None:
        if self._seed is not None:
            self._half_bits = list(self._seed[0])
            self._segments = list(self._seed[1])

    def t5577_frame_bits(self) -> list[int] | None:
        """The 64 bits the tag would now replay, or None if not written."""
        if 1 not in self.t5577_blocks or 2 not in self.t5577_blocks:
            return None
        out: list[int] = []
        for block in (1, 2):
            word = self.t5577_blocks[block]
            out += [(word >> (31 - i)) & 1 for i in range(32)]
        return out

    def _dump_trace(self) -> None:
        """Write the transitions as periods in 0.5 us ticks, with a histogram.

        Assumes an 84 MHz core: 42 CPU cycles per tick.
        """
        if not self._trace:
            return
        tick = 42
        rises = [c for c, lvl, _ in self._trace if lvl]
        periods = [round((b - a) / tick) for a, b in zip(rises[:-1], rises[1:])]
        hist: dict[int, int] = {}
        for v in periods:
            hist[v] = hist.get(v, 0) + 1
        arrs = sorted({a for _, _, a in self._trace})
        lines = [
            f"transitions: {len(self._trace)}, full periods: {len(periods)}",
            f"TIM4 ARR values seen: {arrs}",
            "period histogram (TIM10 ticks -> count):",
        ]
        lines += [f"  {k:5d}  x{hist[k]}" for k in sorted(hist)]
        lines.append(f"first 40 periods: {periods[:40]}")
        # Intervals too: SID and GID are interval-coded, and a period sums two.
        ivs = [(lvl, round((b - a) / tick))
               for (a, lvl, _), (b, _, _) in zip(self._trace[:-1], self._trace[1:])]
        lines.append(f"first 24 intervals (level, ticks): {ivs[:24]}")
        ihist: dict[tuple[int, int], int] = {}
        for k in ivs:
            ihist[k] = ihist.get(k, 0) + 1
        lines.append("interval histogram ((level, ticks) -> count):")
        lines += [f"  {k}  x{ihist[k]}" for k in sorted(ihist)]
        with open(self._trace_path, "w", encoding="utf-8") as fh:
            fh.write(chr(10).join(lines) + chr(10))

    # -- timing -------------------------------------------------------------

    def _half_bit(self, sys: "System") -> int:
        """Half-bit length in emulated cycles.

        TIM4's period is ``ARR + 1`` and EM4100 is 64 carrier cycles per bit, so this
        follows the programmed band.  Falls back to the configured override, then to
        125 kHz when TIM4 is not running.
        """
        if self.half_bit_cycles:
            return self.half_bit_cycles
        arr = self._tim4_arr(sys)
        if arr:
            return self.bit_rate_div * (arr + 1) // 2
        # 125 kHz: 84 MHz / 672, ARR = 671.
        return self.bit_rate_div * 672 // 2

    def _tim4_arr(self, sys: "System") -> int:
        tim4 = sys.peripherals.get("TIM4")
        if tim4 is None:                        # no TIM4 on this board
            return 0
        arr = getattr(tim4, "arr", 0) or 0
        # CEN clear means no carrier, so no field and no answer.
        cr1 = getattr(tim4, "cr1", 0) or 0
        return arr if (cr1 & 1) else 0

    # -- the pin ------------------------------------------------------------

    def reader_khz(self, sys: "System") -> float:
        """The programmed carrier in kHz: HCLK / (ARR + 1).

        0.0 when the carrier is off, which is an unpowered reader, not a band.
        """
        arr = self._tim4_arr(sys)
        if not arr:
            return 0.0
        return self.hclk / (arr + 1) / 1000.0

    def in_band(self, sys: "System") -> bool:
        """Is the reader driving a carrier this tag answers?

        A real tag is a tuned circuit.  Without this a tag answers every probe of a
        reader's carrier sweep, and is reported on the wrong band.
        """
        if self.carrier_khz <= 0:
            return True                     # unconstrained tag: answer anything
        khz = self.reader_khz(sys)
        if khz <= 0:
            return False                    # carrier off - no field, no answer
        return abs(khz - self.carrier_khz) <= self.carrier_khz * self.bandwidth_pct / 100.0

    def _level(self, sys: "System") -> bool:
        self.reads += 1
        # First pin read: every peripheral exists by now, so arm the downlink observer.
        if not self._dl_armed:
            self.arm_downlink(sys)
        # Digest the downlink on pin reads too: a reader sends a command and measures
        # the answer at once.  Keyed on a sequence number, not the edge count, which
        # repeats after downlink_reset().
        if self._dl_seq != self._dl_applied_seq:
            self._dl_applied_seq = self._dl_seq
            self.t5577_apply()
            # (sequence number, read address after) per live decode.
            self.dl_live_log.append((self._dl_seq, self.t5577_read_addr))
        if not self.present:
            return IDLE_LEVEL
        if not self.in_band(sys):
            return IDLE_LEVEL
        if self._replay_total:
            clock = getattr(sys, "clock", None)
            now = getattr(clock, "cycles", None) if clock is not None else None
            if now is None:
                return IDLE_LEVEL
            lvl = self._replay_level(now)
            if self._trace_path and lvl != self._trace_last:
                self._trace_last = lvl
                self._trace.append((now, int(lvl), self._tim4_arr(sys)))
            return lvl
        half = self._half_bit(sys)
        if half <= 0:
            return IDLE_LEVEL
        clock = getattr(sys, "clock", None)
        now = getattr(clock, "cycles", None) if clock is not None else None
        if now is None:
            return IDLE_LEVEL
        if self._segments:
            lvl = self._segment_level(sys, now)
            if self._trace_path and lvl != self._trace_last:
                self._trace_last = lvl
                self._trace.append((now, int(lvl), self._tim4_arr(sys)))
            return lvl
        idx = (now // half) % len(self._half_bits)
        return bool(self._half_bits[idx])

    def _replay_level(self, now: int) -> bool:
        """Level from a captured width list, looping as a tag does."""
        pos = now % self._replay_total
        lo, hi = 0, len(self._replay_ends) - 1
        while lo < hi:
            mid = (lo + hi) // 2
            if self._replay_ends[mid] <= pos:
                lo = mid + 1
            else:
                hi = mid
        return self._replay_level0 if lo % 2 == 0 else not self._replay_level0

    def _segment_level(self, sys: "System", now: int) -> bool:
        """Level from a (level, carrier-cycle) segment list.

        For formats whose cells differ in length.  Positions are in carrier cycles of
        (ARR + 1) CPU cycles.  EM4100 keeps its own half-bit path.
        """
        arr = self._tim4_arr(sys)
        period = (arr + 1) if arr else 672      # CPU cycles per carrier cycle
        pos = (now // period) % self._segment_total
        lo, hi = 0, len(self._segment_ends) - 1
        while lo < hi:                          # first end strictly above pos
            mid = (lo + hi) // 2
            if self._segment_ends[mid] <= pos:
                lo = mid + 1
            else:
                hi = mid
        return bool(self._segments[lo][0])

    # -- introspection for tests and runners --------------------------------

    def frame_bits(self) -> list[int]:
        """The 64 frame bits, so a test can check the model on its own."""
        return em4100_frame(self.tag_id)

    def set_hid(self, payload: int) -> None:
        """Drive an HID Prox FSK waveform instead of the EM4100 schedule.

        Each cell is one period of the demodulated square wave, so it becomes
        two segments - high then low - of half the period each.  RF/8 and RF/10
        are both even, so the halves are exact and no cell drifts.
        """
        segs: list[tuple[int, int]] = []
        for cycles in hid_frame(hid_payload_bits(payload)):
            segs.append((1, cycles // 2))
            segs.append((0, cycles - cycles // 2))
        self._install_segments(segs)

    def set_sid(self, payload: int, n: int, nbits: int = 64) -> None:
        """Drive a SID waveform at RF/N carrying `payload` in the low bits.

        The id is repeated to fill the frame: zero padding gives a long run of equal
        intervals, unlike a real tag.
        """
        span = max(payload.bit_length(), 8)
        filled, bits = 0, 0
        while bits < nbits:
            filled = (filled << span) | payload
            bits += span
        self._install_segments(sid_frame(filled & ((1 << nbits) - 1), nbits, n))

    @staticmethod
    def gid_period(payload: int, nbits: int) -> int:
        """Fit an id into a GID period that gid_frame accepts.

        The first bit is forced to 1 and the last to 0, here where a caller can see it.
        The id is repeated to fill the period first.
        """
        if nbits < 2:
            raise ValueError("a GID period needs at least two bits")
        span = max(payload.bit_length(), 8)
        filled = 0
        while filled.bit_length() <= nbits:
            filled = (filled << span) | payload
        filled &= (1 << nbits) - 1
        return (filled | (1 << (nbits - 1))) & ~1

    def set_gid(self, payload: int, n: int, nbits: int = 64) -> None:
        """Drive a GID waveform at RF/N.

        64 bits by default: a reader reports the first period that matches, and 8 bytes
        carry the whole 40-bit id.
        """
        self._install_segments(gid_frame(self.gid_period(payload, nbits), nbits, n))

    def _install_segments(self, segs: list[tuple[int, int]]) -> None:
        """Adopt a (level, carrier-cycle) waveform and index it for lookup."""
        self._segments = segs
        ends, run = [], 0
        for _, d in segs:
            run += d
            ends.append(run)
        self._segment_ends = ends
        self._segment_total = run

    def set_format(self, name: str) -> None:
        """Switch waveform.  One place, so the GUI cannot half-switch a tag.

        Clearing `_segments` returns EM4100 to its own path.
        """
        key = (name or "em4100").strip().lower()
        if key.startswith("hid"):
            self.set_hid(self.tag_id)
        elif key.startswith("gid"):
            digits = "".join(c for c in key if c.isdigit())
            self.set_gid(self.tag_id, int(digits) if digits else 64)
        elif key.startswith("sid"):
            # The digits are the RF/N divisor.
            digits = "".join(c for c in key if c.isdigit())
            self.set_sid(self.tag_id, int(digits) if digits else 64)
        else:
            self._segments = []
            self._segment_ends = []
            self._segment_total = 0
            self._half_bits = manchester(em4100_frame(self.tag_id))

    def set_tag(self, tag_id: int) -> None:
        self.tag_id = tag_id
        self._half_bits = manchester(em4100_frame(tag_id))
        self._seed = None

    def reset(self, sys: "System") -> None:
        self.reads = 0

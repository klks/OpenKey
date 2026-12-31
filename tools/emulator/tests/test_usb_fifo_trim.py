# SPDX-License-Identifier: GPL-3.0-or-later
"""The IN-FIFO trim must scope to the CURRENT transfer, not the whole buffer.

DIEPTSIZ.XFRSIZ says how many bytes the transfer now in flight will send. The
FIFO is word-addressed, so the last word carries padding the device must not
transmit, and `_write_fifo` trims to XFRSIZ to drop it.

**The bug this file exists for:** that trim ran against the whole of `ep.tx`,
which can still hold an earlier reply the host has not drained yet. Trimming
from 0 kept the OLD bytes and threw the NEW ones away. It produced two symptoms
that looked unrelated and were both blamed on firmware:

  * "the first reply of a sequence is never delivered"
  * "replies are truncated after about 12 bytes"

Both appear with firmware that is sending the right data.

These are white-box tests on purpose. The invariant is internal (`ep.tx_base`),
the failure is invisible from the host's point of view until a *second*
undrained transfer exists, and no chapter-9 enumeration sequence produces one.
"""

from __future__ import annotations

from stm32emu.peripherals.usb import EPCTL_EPENA, OtgFs


class _Nvic:
    """Minimal stand-in: the FIFO path only ever pends an IRQ."""

    def __init__(self):
        self.pended = []

    def pend(self, irq):
        self.pended.append(irq)


def _otg():
    return OtgFs("OTG_FS_TEST", 0x50000000, 0x40000, _Nvic())


def _arm(otg, epnum, nbytes):
    """Arm IN endpoint `epnum` for a transfer of `nbytes`, as firmware does."""
    ep = otg.endpoints[epnum]
    ep.dieptsiz = nbytes
    ep.tx_base = len(ep.tx)
    ep.diepctl |= EPCTL_EPENA


def _push(otg, epnum, payload):
    """Write `payload` through the endpoint's FIFO window, word at a time."""
    off = OtgFs.OFF_FIFO0 + epnum * OtgFs.FIFO_STRIDE
    padded = payload + b"\xAA" * (-len(payload) % 4)
    for i in range(0, len(padded), 4):
        otg._write_fifo(off, int.from_bytes(padded[i:i + 4], "little"))


def test_padding_is_still_trimmed_from_a_single_transfer():
    """The original purpose of the trim must survive the fix."""
    otg = _otg()
    _arm(otg, 1, 6)
    _push(otg, 1, b"ABCDEF")          # 6 bytes -> 2 words, 2 bytes of padding
    assert bytes(otg.endpoints[1].tx) == b"ABCDEF"


def test_a_second_transfer_does_not_destroy_an_undrained_first():
    """THE REGRESSION. Before the fix this returned 4 bytes, not 12."""
    otg = _otg()

    _arm(otg, 1, 8)
    _push(otg, 1, b"FIRSTMSG")        # 8 bytes, exactly two words

    # The host has NOT read yet -- this is the whole point.
    _arm(otg, 1, 4)
    _push(otg, 1, b"SCND")

    got = otg.take_in(1)
    assert got == b"FIRSTMSGSCND", (
        f"the earlier reply must survive a later transfer being staged; got {got!r}"
    )


def test_the_second_transfer_is_still_trimmed_to_its_own_size():
    """Scoping the trim must not disable it for the second transfer."""
    otg = _otg()

    _arm(otg, 1, 8)
    _push(otg, 1, b"FIRSTMSG")

    _arm(otg, 1, 2)
    _push(otg, 1, b"XY")              # 2 bytes -> one word, 2 bytes padding

    assert otg.take_in(1) == b"FIRSTMSGXY"


def test_draining_resets_the_base():
    """After take_in, `tx` is empty, so the next transfer starts at 0."""
    otg = _otg()
    _arm(otg, 1, 4)
    _push(otg, 1, b"ONE!")
    assert otg.take_in(1) == b"ONE!"
    assert otg.endpoints[1].tx_base == 0

    _arm(otg, 1, 4)
    _push(otg, 1, b"TWO!")
    assert otg.take_in(1) == b"TWO!"


def test_a_bus_reset_clears_the_base():
    """A reset that empties `tx` must not leave a stale base behind it."""
    otg = _otg()
    _arm(otg, 1, 8)
    _push(otg, 1, b"FIRSTMSG")
    _arm(otg, 1, 4)                   # base now 8

    otg.bus_reset()
    assert otg.endpoints[1].tx_base == 0

    _arm(otg, 1, 4)
    _push(otg, 1, b"AFTR")
    assert otg.take_in(1) == b"AFTR"

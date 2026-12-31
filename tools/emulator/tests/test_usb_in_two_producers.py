# SPDX-License-Identifier: GPL-3.0-or-later
"""One IN endpoint, two producers: a periodic report and a command reply.

A HID device can put both on EP1 IN: the idle loop queues a report, and a host
command's answer goes out the same endpoint.

These are white-box tests on purpose. The question is not "does an IN transfer
work" -- test_usb_fifo_trim.py already covers that -- but what happens when
firmware ARMS a second transfer while the host has not yet drained the first.
On hardware the two are independent: the FIFO holds the first packet, the host
takes it on the next IN token, and the newly armed transfer is filled when the
driver next gets TXFE. Nothing about arming destroys queued bytes, and nothing
about a host read completes a transfer that has not been filled.
"""

from __future__ import annotations

from stm32emu.peripherals.usb import EPCTL_EPENA, OtgFs


class _Nvic:
    def __init__(self):
        self.pended = []

    def pend(self, irq):
        self.pended.append(irq)


def _otg():
    o = OtgFs("OTG_FS_TEST", 0x50000000, 0x40000, _Nvic())
    # max_packet is DERIVED from DIEPCTL's low bits, not settable.
    o.endpoints[1].diepctl = 64
    return o


def _arm(otg, epnum, nbytes):
    ep = otg.endpoints[epnum]
    ep.dieptsiz = nbytes
    ep.tx_base = len(ep.tx)
    ep.diepctl |= EPCTL_EPENA


def _push(otg, epnum, payload):
    off = OtgFs.OFF_FIFO0 + epnum * OtgFs.FIFO_STRIDE
    padded = payload + b"\xAA" * (-len(payload) % 4)
    for i in range(0, len(padded), 4):
        otg._write_fifo(off, int.from_bytes(padded[i:i + 4], "little"))


def test_an_undrained_report_does_not_block_a_later_reply():
    """THE CASE THAT MATTERS: report queued, reply armed, both must survive."""
    otg = _otg()
    _arm(otg, 1, 8)
    _push(otg, 1, b"REPORT01")          # the idle loop's HID report

    _arm(otg, 1, 12)                    # a command reply is armed on top
    _push(otg, 1, b"REPLYFRAME12")

    got = otg.take_in(1)
    assert got == b"REPORT01REPLYFRAME12", (
        f"both producers' bytes must reach the host; got {got!r}")


def test_a_host_read_does_not_complete_an_unfilled_transfer():
    """A read while a transfer is armed-but-empty is a NAK, not a completion.

    If `take_in` clears EPENA here, the reply the firmware is about to write is
    destroyed and the host waits for ever.
    """
    otg = _otg()
    _arm(otg, 1, 8)
    _push(otg, 1, b"REPORT01")
    assert otg.take_in(1) == b"REPORT01"

    _arm(otg, 1, 64)                    # firmware arms the reply...
    got = otg.take_in(1)                # ...host polls before it is filled
    assert got == b"", "an unfilled transfer has no bytes to give"
    assert otg.endpoints[1].diepctl & EPCTL_EPENA, (
        "polling an armed-but-unfilled IN endpoint is a NAK on hardware; "
        "clearing EPENA here destroys the reply the driver is about to write")


def test_a_zero_length_transfer_still_completes_on_a_read():
    """The ZLP case must not regress: XFRSIZ 0 IS a complete packet."""
    otg = _otg()
    _arm(otg, 1, 0)
    assert otg.in_packet_ready(1) is True
    assert otg.take_in(1) == b""
    assert not (otg.endpoints[1].diepctl & EPCTL_EPENA), (
        "a zero-length transfer is finished the moment it is armed")


def test_one_in_token_yields_ONE_packet_not_the_whole_buffer():
    """A host read is ONE IN token, so it takes at most max_packet bytes.

    The two-producer case again: `ep.tx` can hold an undrained report and a
    reply.  Handing back the whole buffer would glue two packets together.

    Hardware cannot do this: an IN token puts ONE packet on the bus.
    """
    otg = _otg()
    _arm(otg, 1, 64)
    _push(otg, 1, bytes(range(64)))            # producer 1: idle HID report
    _arm(otg, 1, 64)
    _push(otg, 1, bytes([0x7A] + [1] * 62 + [0x0D]))   # producer 2: the reply
    assert len(otg.endpoints[1].tx) == 128

    first = otg.take_in(1)
    assert len(first) == 64, f"one IN token must yield one packet, got {len(first)}"
    assert first == bytes(range(64)), "packets must come out in order"

    second = otg.take_in(1)
    assert len(second) == 64, f"the second packet must still be there, got {len(second)}"
    assert second[0] == 0x7A and second[63] == 0x0D, "the reply must survive intact"

    assert otg.take_in(1) == b"", "nothing left after both packets"

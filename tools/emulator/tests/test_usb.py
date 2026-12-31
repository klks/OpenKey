# SPDX-License-Identifier: GPL-3.0-or-later
"""USB OTG FS device mode, enumerated by the host model.

**The premise this file is written under.** The firmware these tests run is
built by `tools/make_usb_firmware.py`. So both halves of this are ours, and a test that asks the device what
it sent and asserts the host received it would prove nothing at all.

Everything here is therefore checked against **USB 2.0 chapter 9** rather than
against the firmware's intent: descriptor lengths and type codes, the rule
that a host may assume only eight bytes of the device descriptor before it
knows bMaxPacketSize0, that wTotalLength accounts for exactly the descriptors
returned, and that SET_ADDRESS does not take effect until its status stage.
That last one is the sharpest of them, because getting it wrong is invisible
to any test written from the device's point of view.
"""

from __future__ import annotations

import pytest
from conftest import BOARDS

from stm32emu.harness import Target
from stm32emu.peripherals.usb import (
    DESC_CONFIGURATION,
    DESC_DEVICE,
    EPCTL_EPENA,
    GRSTCTL_AHBIDL,
    GRSTCTL_CSRST,
    REQ_SET_ADDRESS,
    UsbHost,
)

BOARD = BOARDS / "f4discovery" / "usbdev.yaml"


@pytest.fixture(scope="module")
def enumerated():
    """Boot the device firmware and run a full enumeration once."""
    if not (BOARD.parent / "usbdev.bin").is_file():
        pytest.skip("USB firmware not built; run tools/make_usb_firmware.py")
    target = Target.from_config(BOARD)
    target.reset()
    otg = target.peripheral("OTG_FS_GLOBAL")

    def advance(n: int) -> None:
        target.run(max_instructions=target.stats.instructions + n,
                   interrupt_period=2000)

    advance(200_000)                       # let usb_init() finish
    host = UsbHost(otg, advance)
    result = host.enumerate(address=5)
    yield target, otg, host, result
    target.finish()


class TestDeviceBringUp:
    """The register handshake a DWC2 driver opens with, before any packet."""

    def test_the_core_reset_completes(self, enumerated):
        target, otg, _, _ = enumerated
        grstctl = otg.read(target.system, otg.OFF_GRSTCTL)
        assert grstctl & GRSTCTL_AHBIDL, "AHBIDL must read set or init spins"
        assert not grstctl & GRSTCTL_CSRST, "CSRST must read back done"

    def test_the_firmware_attached_the_pull_up(self, enumerated):
        _, otg, _, _ = enumerated
        assert otg.connected, "DCTL.SDIS never cleared: the device is invisible"

    def test_the_bus_reset_was_seen(self, enumerated):
        _, otg, _, _ = enumerated
        assert otg.resets >= 1, "the firmware never handled USBRST"


class TestEnumeration:
    """USB 2.0 section 9.1.2, in the order a host actually performs it."""

    def test_the_device_descriptor_conforms(self, enumerated):
        _, _, _, result = enumerated
        d = result["device"]
        assert len(d) == 18
        assert d[0] == 18, "bLength"
        assert d[1] == DESC_DEVICE, "bDescriptorType"
        assert int.from_bytes(d[2:4], "little") >= 0x0200, "bcdUSB"
        assert d[7] in (8, 16, 32, 64), f"bMaxPacketSize0 {d[7]} is not legal"
        assert d[17] >= 1, "bNumConfigurations"

    def test_the_first_eight_bytes_stand_alone(self, enumerated):
        """A host may read only eight bytes before it knows bMaxPacketSize0,
        and must get the same bytes again in the full descriptor."""
        _, _, _, result = enumerated
        assert len(result["device_head"]) == 8
        assert result["device_head"] == result["device"][:8]
        assert result["max_packet0"] == result["device"][7]

    def test_the_address_was_accepted(self, enumerated):
        _, otg, host, result = enumerated
        assert result["addressed"], "SET_ADDRESS was never answered"
        assert otg.address == 5, "the device did not adopt the address"
        assert host.address == 5

    def test_the_configuration_descriptor_conforms(self, enumerated):
        _, _, _, result = enumerated
        head = result["config_head"]
        assert head[0] == 9 and head[1] == DESC_CONFIGURATION
        total = int.from_bytes(head[2:4], "little")
        assert len(result["config"]) == total, (
            "wTotalLength does not match what the device returned"
        )
        assert head[5] >= 1, "bConfigurationValue must be non-zero"

    def test_the_descriptor_collection_parses(self, enumerated):
        """Walk it as a host does: each descriptor's bLength must step
        exactly to the next, and the last must land on wTotalLength."""
        _, _, _, result = enumerated
        blob = result["config"]
        offset, seen = 0, []
        while offset < len(blob):
            length, kind = blob[offset], blob[offset + 1]
            assert length >= 2, f"zero-length descriptor at {offset}"
            assert offset + length <= len(blob), "descriptor runs off the end"
            seen.append(kind)
            offset += length
        assert offset == len(blob), "descriptors do not tile wTotalLength"
        assert seen[0] == DESC_CONFIGURATION
        assert 4 in seen, "no interface descriptor"
        assert 5 in seen, "no endpoint descriptor"

    def test_the_endpoints_are_legal(self, enumerated):
        """Endpoint descriptors are 7 bytes with a plausible packet size."""
        _, _, _, result = enumerated
        blob = result["config"]
        offset = 0
        endpoints = []
        while offset < len(blob):
            length, kind = blob[offset], blob[offset + 1]
            if kind == 5:
                endpoints.append(blob[offset:offset + length])
            offset += length
        assert endpoints, "the interface declared none"
        for ep in endpoints:
            assert len(ep) == 7, "bLength for an endpoint descriptor"
            assert ep[2] & 0x0F, "endpoint 0 cannot be declared here"
            assert int.from_bytes(ep[4:6], "little") in (8, 16, 32, 64), (
                "full-speed bulk endpoints are limited to 64 bytes"
            )

    def test_the_device_reached_the_configured_state(self, enumerated):
        target, _, _, result = enumerated
        assert result["configured"], "SET_CONFIGURATION was never answered"
        symbols = target.emulator.symbols
        addr = symbols.resolve("usb_configured")
        assert addr is not None, "the firmware image lost its symbols"
        assert target.read_u32(addr) == 1, (
            "the firmware did not record the configuration it was given"
        )

    def test_the_firmware_understood_every_request(self, enumerated):
        """A device that answers everything with a stall would still pass the
        transfers above; this says it recognised them."""
        target, _, _, _ = enumerated
        symbols = target.emulator.symbols
        assert target.read_u32(symbols.resolve("usb_setups")) >= 5
        assert target.read_u32(symbols.resolve("usb_unknown")) == 0


class TestAddressTiming:
    """USB 2.0 section 9.4.6: the address takes effect *after* the status
    stage, not when the SETUP is decoded.

    Getting this wrong is invisible from the device's side and breaks against
    a real host, which is exactly the kind of thing a self-written pair of
    models agrees to be wrong about. So it is checked by hand rather than
    through `enumerate`.
    """

    @pytest.fixture
    def fresh(self):
        if not (BOARD.parent / "usbdev.bin").is_file():
            pytest.skip("USB firmware not built")
        target = Target.from_config(BOARD)
        target.reset()
        otg = target.peripheral("OTG_FS_GLOBAL")

        def advance(n: int) -> None:
            target.run(max_instructions=target.stats.instructions + n,
                       interrupt_period=2000)

        advance(200_000)
        host = UsbHost(otg, advance)
        host.reset()
        yield target, otg, host, advance
        target.finish()

    def test_the_address_is_not_adopted_before_the_status_stage(self, fresh):
        import struct

        _, otg, _, advance = fresh
        otg.push_setup(struct.pack("<BBHHH", 0x00, REQ_SET_ADDRESS, 7, 0, 0))
        # Let the firmware decode the request and queue its status reply, but
        # do not collect it -- the status stage has not happened yet.
        advance(60_000)

        # First prove the firmware got that far, or the assertion below would
        # pass simply because nothing had happened yet. This session has
        # already produced two tests that were green for exactly that reason.
        assert otg.endpoints[0].diepctl & EPCTL_EPENA, (
            "the firmware has not queued its status reply, so this test would "
            "prove nothing about when the address is adopted"
        )
        assert otg.address == 0, (
            "the device moved to the new address before the host acknowledged "
            "the status stage; a real host would lose it"
        )

    def test_and_is_adopted_once_it_completes(self, fresh):
        import struct

        _, otg, _, advance = fresh
        otg.push_setup(struct.pack("<BBHHH", 0x00, REQ_SET_ADDRESS, 7, 0, 0))
        advance(60_000)
        otg.take_in(0)                     # the host reads the status ZLP
        advance(60_000)
        assert otg.address == 7


class TestRepeatedRequests:
    """One transfer working proves less than the second one does: the
    endpoint has to be re-armed, and the receive FIFO drained, or a device
    answers once and then goes quiet."""

    def test_a_descriptor_can_be_read_twice(self, enumerated):
        _, _, host, _ = enumerated
        first = host.get_descriptor(DESC_DEVICE, length=18)
        second = host.get_descriptor(DESC_DEVICE, length=18)
        assert first == second
        assert len(second) == 18, "the device stopped answering after one go"

    def test_an_unknown_request_does_not_wedge_it(self, enumerated):
        """Firmware answers what it does not know, then carries on."""
        _, otg, host, _ = enumerated
        before = otg.setups
        host.control_in(0x80, 0x0C, 0, 0, 4)      # not a standard request
        after = host.get_descriptor(DESC_DEVICE, length=18)
        assert otg.setups > before
        assert len(after) == 18, "the device stopped answering"

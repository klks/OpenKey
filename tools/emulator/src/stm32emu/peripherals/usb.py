# SPDX-License-Identifier: GPL-3.0-or-later
"""USB OTG FS in device mode, and a host to talk to it.

The F4 part carries a Synopsys DWC2 core. Nothing about it is STM32-specific
except where ST put it, so the register semantics here come from RM0090's
"USB on-the-go full-speed" chapter and the DWC2 databook rather than from
guessing.

**Read this before extending it.** The tests here have no third-party driver to
judge this model against: the firmware they run is built by
``tools/make_usb_firmware.py``.

That makes self-agreement the standing risk: a device model and a host model
written by the same hand will happily agree with each other and prove nothing.
Two rules follow, and they are the whole reason this file can be trusted:

* **Device-side behaviour is taken from the reference manual**, not from what
  the host happens to need -- the GRSTCTL handshake, the packet-status FIFO
  encoding, DIEPTSIZ's packet-count arithmetic.
* **Host-side expectations are taken from USB 2.0**, not from what the device
  happens to send -- descriptor layouts, the enumeration order, and the rule
  that SET_ADDRESS takes effect only after the status stage.

If you add to this, keep deriving from those two documents. A test that asks
the device what it sent and then asserts the host received it is worthless.

The FIFO model is the part people get wrong, so it is worth stating. There is
one *receive* FIFO shared by every OUT endpoint, read through a status word:
firmware pops GRXSTSP to learn (endpoint, byte count, packet status), then
reads that many bytes out of the endpoint-0 FIFO window. There are separate
*transmit* FIFOs per IN endpoint, written through that endpoint's own window.
All of the windows alias the same 4 KB-spaced apertures at 0x50001000.
"""

from __future__ import annotations

import logging
from collections import deque
from typing import TYPE_CHECKING

from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

#: GINTSTS / GINTMSK bits, RM0090 table.
INT_MMIS = 1 << 1
INT_OTGINT = 1 << 2
INT_SOF = 1 << 3
INT_RXFLVL = 1 << 4
INT_NPTXFE = 1 << 5
INT_ESUSP = 1 << 10
INT_GINAKEFF = 1 << 6
INT_GONAKEFF = 1 << 7
INT_USBSUSP = 1 << 11
INT_USBRST = 1 << 12
INT_ENUMDNE = 1 << 13
INT_IEPINT = 1 << 18
INT_OEPINT = 1 << 19
INT_SRQINT = 1 << 30
INT_WKUINT = 1 << 31

#: GRXSTSP packet-status values. 6 and 4 are the two halves of a SETUP: the
#: data packet arrives first, then a separate entry says the transaction is
#: complete. Firmware that acts on 6 and ignores 4 still works; firmware that
#: waits for 4 hangs if it is never posted.
PKTSTS_GLOBAL_OUT_NAK = 1
PKTSTS_OUT_DATA = 2
PKTSTS_OUT_COMPLETE = 3
PKTSTS_SETUP_COMPLETE = 4
PKTSTS_SETUP_DATA = 6

#: DIEPINT / DOEPINT bits.
EP_XFRC = 1 << 0        # transfer completed
EP_EPDISD = 1 << 1      # endpoint disabled
EP_TOC = 1 << 3         # IN: timeout; OUT: SETUP phase done (STUP)
EP_STUP = 1 << 3
EP_ITTXFE = 1 << 4      # IN token received when TX FIFO empty
EP_TXFE = 1 << 7        # TX FIFO empty

#: DIEPCTL / DOEPCTL bits.
EPCTL_USBAEP = 1 << 15
EPCTL_STALL = 1 << 21
EPCTL_CNAK = 1 << 26
EPCTL_SNAK = 1 << 27
EPCTL_EPDIS = 1 << 30
EPCTL_EPENA = 1 << 31

#: GRSTCTL bits. The self-clearing ones are the reason `OtgFsGlobal` existed
#: before this file did: every driver opens by waiting for AHBIDL and then
#: for its own core reset to finish.
GRSTCTL_CSRST = 1 << 0
GRSTCTL_HSRST = 1 << 1
GRSTCTL_FCRST = 1 << 2
GRSTCTL_RXFFLSH = 1 << 4
GRSTCTL_TXFFLSH = 1 << 5
GRSTCTL_AHBIDL = 1 << 31

#: Number of bidirectional endpoints on the FS core.
NUM_ENDPOINTS = 4


class Endpoint:
    """One endpoint number, which is an IN endpoint and an OUT endpoint."""

    def __init__(self, num: int):
        self.num = num
        self.diepctl = 0
        self.diepint = 0
        self.dieptsiz = 0
        self.doepctl = 0
        self.doepint = 0
        self.doeptsiz = 0
        #: Bytes firmware has pushed into this endpoint's transmit FIFO and
        #: armed for transmission. The host drains it.
        self.tx = bytearray()
        #: Bytes staged but not yet armed (EPENA not written).
        self.staging = bytearray()
        #: How many bytes of `tx` belong to EARLIER, still-undrained transfers.
        #: DIEPTSIZ.XFRSIZ describes only the transfer now in flight, so the
        #: trim in _write_fifo has to start here and not at 0.
        self.tx_base = 0
        #: Progress of the transfer programmed into D{I,O}EPTSIZ, which the
        #: registers READ BACK as counting down (RM0090: the core decrements
        #: XFRSIZ and PKTCNT as packets move). `dieptsiz`/`doeptsiz` keep the
        #: programmed value, which is what the FIFO model works from.
        self.in_sent = 0
        self.in_packets = 0
        self.out_received = 0
        self.out_packets = 0
        self.setups_received = 0

    def dieptsiz_now(self) -> int:
        """DIEPTSIZ as the core reports it mid-transfer."""
        prog = self.dieptsiz
        xfr = max(0, (prog & 0x7FFFF) - self.in_sent)
        pkt = max(0, ((prog >> 19) & 0x3FF) - self.in_packets)
        return (prog & ~(0x7FFFF | (0x3FF << 19))) | xfr | (pkt << 19)

    def doeptsiz_now(self) -> int:
        """DOEPTSIZ as the core reports it: what is LEFT of the transfer,
        which is how a driver works out how much arrived."""
        prog = self.doeptsiz
        xfr = max(0, (prog & 0x7FFFF) - self.out_received)
        pkt = max(0, ((prog >> 19) & 0x3FF) - self.out_packets)
        value = (prog & ~(0x7FFFF | (0x3FF << 19))) | xfr | (pkt << 19)
        if self.num == 0:           # EP0 OUT also counts SETUPs down (STUPCNT)
            stup = max(0, ((prog >> 29) & 3) - self.setups_received)
            value = (value & ~(3 << 29)) | (stup << 29)
        return value

    @property
    def max_packet(self) -> int:
        if self.num == 0:
            # EP0's size is an enum: 0=64, 1=32, 2=16, 3=8.
            return (64, 32, 16, 8)[self.diepctl & 3]
        return self.diepctl & 0x7FF


class OtgFs(Peripheral):
    """The whole OTG_FS aperture: core, device, power/clock and the FIFOs.

    One object rather than the four the SVD declares (GLOBAL, HOST, DEVICE,
    PWRCLK), for the same reason `SystemControlSpace` owns the whole SCS: the
    FIFO windows are not in the SVD at all, and the device registers are
    meaningless without the core ones. The other three SVD entries are skipped
    by `machine.py`.
    """

    # -- core global --------------------------------------------------------
    OFF_GOTGCTL = 0x000
    OFF_GOTGINT = 0x004
    OFF_GAHBCFG = 0x008
    OFF_GUSBCFG = 0x00C
    OFF_GRSTCTL = 0x010
    OFF_GINTSTS = 0x014
    OFF_GINTMSK = 0x018
    OFF_GRXSTSR = 0x01C
    OFF_GRXSTSP = 0x020
    OFF_GRXFSIZ = 0x024
    OFF_DIEPTXF0 = 0x028
    OFF_GNPTXSTS = 0x02C
    OFF_GCCFG = 0x038
    OFF_CID = 0x03C
    OFF_DIEPTXF1 = 0x104

    # -- device -------------------------------------------------------------
    OFF_DCFG = 0x800
    OFF_DCTL = 0x804
    OFF_DSTS = 0x808
    OFF_DIEPMSK = 0x810
    OFF_DOEPMSK = 0x814
    OFF_DAINT = 0x818
    OFF_DAINTMSK = 0x81C
    OFF_DIEPEMPMSK = 0x834
    OFF_DIEPCTL0 = 0x900
    OFF_DOEPCTL0 = 0xB00
    EP_STRIDE = 0x20

    OFF_PCGCCTL = 0xE00
    OFF_FIFO0 = 0x1000
    FIFO_STRIDE = 0x1000

    #: GOTGCTL: B-session valid and current mode, so a driver that checks
    #: whether a cable is present sees one.
    GOTGCTL_BSVLD = 1 << 19

    def __init__(self, name, base, size, nvic, svd=None):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.irq = first_irq(svd)

        self.gotgctl = self.GOTGCTL_BSVLD
        self.gotgint = 0
        self.gahbcfg = 0
        self.gusbcfg = 0
        self.gintsts = 0
        self.gintmsk = 0
        #: GRSTCTL's storage bits. The self-clearing ones never live here.
        self.grstctl = 0
        self.grxfsiz = 0x200
        self.dieptxf = [0] * NUM_ENDPOINTS
        self.gccfg = 0
        self.dcfg = 0
        self.dctl = 0
        self.diepmsk = 0
        self.doepmsk = 0
        self.daintmsk = 0
        self.diepempmsk = 0
        self.pcgcctl = 0

        self.endpoints = [Endpoint(i) for i in range(NUM_ENDPOINTS)]

        #: Receive FIFO: (pktsts, epnum, data, dpid) entries, oldest first.
        self.rx: deque = deque()
        #: The entry GRXSTSP popped, whose bytes firmware is now reading.
        self._reading: bytearray = bytearray()

        #: DCTL's global IN/OUT NAK, set by SGINAK/SGONAK and cleared by
        #: CGINAK/CGONAK. GINTSTS.GINAKEFF/GONAKEFF report them -- TinyUSB
        #: spins on GONAKEFF with no timeout before disabling an OUT endpoint.
        self.global_in_nak = False
        self.global_out_nak = False

        #: Device address, which only takes effect when firmware writes DCFG.
        self.address = 0
        #: True once firmware has pulled up D+ (DCTL.SDIS cleared).
        self.connected = False
        #: Counters a test can assert on without reaching inside.
        self.resets = 0
        self.setups = 0

    # -- interrupts ---------------------------------------------------------

    def _daint(self) -> int:
        value = 0
        for ep in self.endpoints:
            pending = ep.diepint
            # TXFE is the one DIEPINT bit NOT masked by DIEPMSK: RM0090 gives
            # it a per-endpoint mask of its own, DIEPEMPMSK.  Honouring that is
            # what stops a level-sensitive TXFE from becoming an interrupt
            # storm -- ST's DCD_WriteEmptyTxFifo clears the mask bit once it
            # has written the last packet, and without this the still-true
            # level would hold DAINT high for ever.
            if not (self.diepempmsk >> ep.num) & 1:
                pending &= ~EP_TXFE
            if pending & self._diep_enabled_mask():
                value |= 1 << ep.num
            if ep.doepint & self._doep_enabled_mask():
                value |= 1 << (ep.num + 16)
        return value

    def _diep_enabled_mask(self) -> int:
        # DIEPMSK masks every DIEPINT source except TXFE, which has its own
        # per-endpoint mask (DIEPEMPMSK, applied in _daint). Both used to
        # pass everything, so a masked status still raised the IRQ and the
        # handler -- reading DAINT & DAINTMSK -- found nothing to clear.
        return self.diepmsk | EP_TXFE

    def _doep_enabled_mask(self) -> int:
        return self.doepmsk

    def _refresh(self, sys: "System" | None = None) -> None:
        """Recompute the level-sensitive GINTSTS bits and pend the IRQ."""
        if self.rx:
            self.gintsts |= INT_RXFLVL
        else:
            self.gintsts &= ~INT_RXFLVL

        # DIEPINT.TXFE IS A LEVEL: "the transmit FIFO has room".  It is not an
        # edge raised when the host takes a packet, and modelling it that way
        # deadlocks the ARM-THEN-FILL flow of ST's non-DMA driver: it writes
        # DIEPTSIZ, sets DIEPCTL.EPENA on an EMPTY fifo, unmasks DIEPEMPMSK bit n, and then
        # waits for TXFE to tell it to write the bytes.  With TXFE raised only
        # inside take_in, the interrupt could not arrive until a packet had
        # been taken, and no packet could exist until the interrupt arrived.
        #
        # *** THE LEVEL IS "THE FIFO IS EMPTY", NOT "THE TRANSFER IS
        # UNFINISHED". ***  TXFE is named for what it measures: DIEPINT bit 7
        # is TXFE, "transmit FIFO empty", and GAHBCFG.TXFELVL picks whether
        # that means completely empty (0) or half empty (1).  Modelling it as
        # `XFRSIZ > len(tx)` - room remains in the TRANSFER - re-asserts after
        # every word the driver writes, so the IRQ re-pends on exception return
        # and the fill loop is preempted before it can write its second word.
        # Measured: EP0 armed for 8 bytes stalled at tx=4 with DIEPINT=0x80 and
        # DIEPEMPMSK=1, executing 2,000 instructions in 60 seconds - not slow
        # emulation but an exception-entry loop, which is the same symptom that
        # got an earlier attempt at this reverted.
        #
        # `ep.tx` is drained only by the host, so empty is exactly len == 0.
        # Asserted, never cleared here: DIEPINT is rc_w1 and the firmware owns
        # the clear.  Choosing "empty" when TXFELVL asks for "half empty" only
        # delivers the interrupt later, never earlier, so it cannot invent one.
        for ep in self.endpoints:
            if (ep.diepctl & EPCTL_EPENA) and not ep.tx \
                    and (self.diepempmsk >> ep.num) & 1:
                ep.diepint |= EP_TXFE

        # IEPINT/OEPINT summarise DAINT *through DAINTMSK*.
        daint = self._daint() & self.daintmsk
        if daint & 0xFFFF:
            self.gintsts |= INT_IEPINT
        else:
            self.gintsts &= ~INT_IEPINT
        if daint >> 16:
            self.gintsts |= INT_OEPINT
        else:
            self.gintsts &= ~INT_OEPINT
        # Global NAK "effective" flags: levels that follow DCTL's requests.
        if self.global_in_nak:
            self.gintsts |= INT_GINAKEFF
        else:
            self.gintsts &= ~INT_GINAKEFF
        if self.global_out_nak:
            self.gintsts |= INT_GONAKEFF
        else:
            self.gintsts &= ~INT_GONAKEFF

        if (self.gintsts & self.gintmsk) and (self.gahbcfg & 1) and self.irq is not None:
            self.nvic.pend(EXC_IRQ0 + self.irq)

    # -- the host side pushes packets in through these -----------------------

    def bus_reset(self) -> None:
        """A USB reset seen by the device: address cleared, then ENUMDNE."""
        self.address = 0
        self.dcfg &= ~(0x7F << 4)
        self.rx.clear()
        self._reading.clear()
        for ep in self.endpoints:
            ep.tx.clear()
            ep.tx_base = 0
            ep.staging.clear()
        self.resets += 1
        self.gintsts |= INT_USBRST | INT_ENUMDNE
        self._refresh()

    def push_setup(self, packet: bytes) -> None:
        """Deliver an 8-byte SETUP to endpoint 0.

        Two receive-FIFO entries, as the core posts them: the data packet, then
        a separate "SETUP complete" entry. DOEPINT.STUP is what most drivers
        actually key on.
        """
        assert len(packet) == 8, "a SETUP packet is 8 bytes"
        self.setups += 1
        self.rx.append((PKTSTS_SETUP_DATA, 0, bytes(packet), 0))
        self.rx.append((PKTSTS_SETUP_COMPLETE, 0, b"", 0))
        # DOEPINT.STUP MARKS THE END OF THE SETUP PHASE, so it may not assert
        # until the driver has taken the SETUP-complete entry off the receive
        # queue -- see _rx_status, which raises it there.  Asserting it here,
        # at the moment the host puts the packet on the bus, made STUP visible
        # on the very first interrupt, before the driver had drained the FIFO.
        # A driver that services OEPINT before RXFLVL then dispatches a setup
        # packet it has not read yet, and that order is not a quirk to work
        # around: it is ST's own USBD_OTG_ISR_Handler (outepintr, inepint, ...
        # rxstsqlvl).  On hardware
        # it is safe precisely because STUP lags the FIFO.
        self._refresh()

    def push_out(self, epnum: int, data: bytes) -> bool:
        """Deliver an OUT data packet, followed by the transfer-complete entry.
        False if the endpoint NAKed it (see accepts_out).

        DOEPINT.XFRC lags the FIFO for the same reason DOEPINT.STUP does, so it
        is raised in _rx_status when the completion entry is popped.  Same
        hazard, same fix: a driver servicing OEPINT before RXFLVL would
        otherwise act on data it has not read.
        """
        if not self.accepts_out(epnum):
            return False
        self.rx.append((PKTSTS_OUT_DATA, epnum, bytes(data), 0))
        self.rx.append((PKTSTS_OUT_COMPLETE, epnum, b"", 0))
        self._refresh()
        return True

    def accepts_out(self, epnum: int) -> bool:
        """Would the core take an OUT packet on this endpoint now, or NAK it?

        A data endpoint takes one only while armed (DOEPCTL.EPENA, which a
        completed transfer clears) and while no global OUT NAK is in effect.
        It used to take anything, so back-to-back transfers landed in a
        buffer the driver had not set up again. EP0 is left permissive: its
        OUT pipe carries SETUPs and status stages the model does not gate.
        """
        if epnum == 0:
            return True
        return bool(self.endpoints[epnum].doepctl & EPCTL_EPENA) and not self.global_out_nak

    def push_out_transfer(self, epnum: int, data: bytes,
                          max_packet: int = 64) -> bool:
        """A MULTI-PACKET OUT transfer: N data packets, ONE completion entry.

        `push_out` models a transfer that fits in one packet, and appends a
        completion after it.  Calling it repeatedly to send a long transfer is
        NOT the same thing: it tells the device the transfer ended after every
        packet, so a driver that re-arms on XFRC re-arms in the middle of the
        data and the tail lands in the wrong place.

        Measured, which is why this exists: a 4096-byte USB mass-storage
        WRITE(10) sent as 64 packets of 64 bytes read back correct for exactly
        the FIRST 64 bytes and wrong from byte 64 on - the max-packet boundary.

        Real hardware raises XFRC when the prepared XFRSIZ is exhausted or a
        short packet arrives, which is once per TRANSFER, and that is what this
        queues.  BCNT in the receive-status word is 11 bits, so a long transfer
        cannot be expressed as one entry either.
        """
        if not self.accepts_out(epnum):
            return False
        mps = max(1, max_packet)
        for off in range(0, len(data), mps):
            self.rx.append((PKTSTS_OUT_DATA, epnum,
                            bytes(data[off:off + mps]), 0))
        if not data:
            self.rx.append((PKTSTS_OUT_DATA, epnum, b"", 0))
        self.rx.append((PKTSTS_OUT_COMPLETE, epnum, b"", 0))
        self._refresh()
        return True

    def in_packet_ready(self, epnum: int) -> bool:
        """Does this IN endpoint hold a WHOLE packet for the host to take?

        Hardware puts a packet on the bus when an IN token arrives and the
        FIFO holds one; the driver fills the FIFO a word at a time, and those
        words are not individually transmittable.  A host that takes bytes the
        moment the first word lands sees a 4-byte packet and a short-packet
        end-of-transfer, so an 18-byte device descriptor arrives as its first
        four bytes and the read looks like a firmware defect.  Measured
        exactly that way before this existed.

        `min(XFRSIZ, max_packet)` is the size of the packet now being built:
        the last packet of a transfer is short, and waiting for a full
        max_packet would hang on it.
        """
        ep = self.endpoints[epnum]
        want = ep.dieptsiz & 0x7FFFF
        # A ZERO-LENGTH PACKET IS A PACKET, and this could not express one.
        # An endpoint armed with XFRSIZ 0 has a complete zero-length reply
        # ready; there is nothing to put in `ep.tx`, so a readiness test keyed
        # on `ep.tx` being non-empty reads a ZLP as SILENCE.  That is not
        # academic: it is how a USB mass-storage device answering a
        # zero-length command looked like a device that had ignored it.
        if not want and (ep.diepctl & EPCTL_EPENA):
            return True
        if not ep.tx:
            return False
        packet = min(want, ep.max_packet) if want else ep.max_packet
        return len(ep.tx) >= packet

    def take_in(self, epnum: int) -> bytes:
        """Collect whatever firmware has armed on an IN endpoint.

        This is the host reading a packet the device had queued, so it also
        completes the transfer from the device's point of view.
        """
        ep = self.endpoints[epnum]

        # An armed but unfilled transfer is a NAK, not a completion.  A host can poll
        # between the driver arming the transfer and its TXFE interrupt filling it;
        # completing then would lose the reply.  It bites when one IN endpoint has two
        # producers, say a periodic report and a command reply.
        #
        # `in_packet_ready` is the test every caller gates on, and it treats XFRSIZ 0
        # as a complete zero-length packet.  See tests/test_usb_in_two_producers.py.
        if not self.in_packet_ready(epnum):
            return b""

        # One IN token yields one packet, never the whole buffer: `ep.tx` can
        # hold an undrained report followed by a reply.
        # MPSIZ 0 means the endpoint was never configured (DIEPCTL untouched),
        # not that its packets are zero bytes long.  Hardware has no such
        # state; several tests exercise the TRIM through an unconfigured
        # endpoint, and packetising there would hand them back nothing at
        # all.  Treat it as 'no limit', which is exactly the old behaviour.
        packet = min(ep.max_packet, len(ep.tx)) if ep.max_packet else len(ep.tx)
        data = bytes(ep.tx[:packet])
        del ep.tx[:packet]
        # Count what the CURRENT transfer has sent, for DIEPTSIZ's readback;
        # bytes in front of tx_base belong to earlier transfers.
        current = max(0, packet - ep.tx_base)
        if current or not packet:
            ep.in_packets += 1
        ep.in_sent += current
        # `tx_base` marks where the CURRENT transfer began; draining bytes
        # from the front moves that mark with them, and it can never go
        # negative because the drained bytes belong to earlier transfers.
        ep.tx_base = max(0, ep.tx_base - packet)
        # Complete only when nothing is left queued.  Clearing EPENA while
        # a second producer's bytes are still buffered would retire ITS
        # transfer too, which is the defect this whole function documents.
        if not ep.tx:
            ep.diepctl &= ~EPCTL_EPENA
            ep.diepint |= EP_XFRC | EP_TXFE
        self._refresh()
        return data

    # -- snapshots ----------------------------------------------------------

    #: Scalar registers, captured by name so adding one cannot be forgotten
    #: silently -- `TestSnapshotCompleteness` fails the moment a plain
    #: attribute appears that is not covered.
    _SNAPSHOT_SCALARS = (
        "gotgctl", "gotgint", "gahbcfg", "gusbcfg", "gintsts", "gintmsk",
        "grstctl", "grxfsiz", "gccfg", "dcfg", "dctl", "diepmsk", "doepmsk",
        "daintmsk", "diepempmsk", "pcgcctl", "address", "connected",
        "resets", "setups",
    )

    def snapshot_state(self) -> dict:
        """The full hatch rather than `SNAPSHOT_CHILDREN`, because the state
        lives in a *list* of endpoints and in a deque of received packets --
        neither of which the plain-data walk carries."""
        return {
            "scalars": {n: getattr(self, n) for n in self._SNAPSHOT_SCALARS},
            "dieptxf": list(self.dieptxf),
            "endpoints": [
                {
                    "diepctl": ep.diepctl, "diepint": ep.diepint,
                    "dieptsiz": ep.dieptsiz, "doepctl": ep.doepctl,
                    "doepint": ep.doepint, "doeptsiz": ep.doeptsiz,
                    "tx": bytes(ep.tx), "staging": bytes(ep.staging),
                    "tx_base": ep.tx_base,
                    "progress": [ep.in_sent, ep.in_packets, ep.out_received,
                                 ep.out_packets, ep.setups_received],
                }
                for ep in self.endpoints
            ],
            "rx": [(p, e, bytes(d), dp) for p, e, d, dp in self.rx],
            "reading": bytes(self._reading),
            "global_nak": [self.global_in_nak, self.global_out_nak],
        }

    def restore_state(self, data: dict) -> None:
        for name, value in data.get("scalars", {}).items():
            setattr(self, name, value)
        self.dieptxf = list(data.get("dieptxf", self.dieptxf))
        for ep, saved in zip(self.endpoints, data.get("endpoints", [])):
            ep.diepctl = saved["diepctl"]
            ep.diepint = saved["diepint"]
            ep.dieptsiz = saved["dieptsiz"]
            ep.doepctl = saved["doepctl"]
            ep.doepint = saved["doepint"]
            ep.doeptsiz = saved["doeptsiz"]
            ep.tx = bytearray(saved["tx"])
            ep.staging = bytearray(saved["staging"])
            ep.tx_base = saved.get("tx_base", 0)
            (ep.in_sent, ep.in_packets, ep.out_received, ep.out_packets,
             ep.setups_received) = saved.get("progress", [0, 0, 0, 0, 0])
        self.rx = deque(tuple(entry) for entry in data.get("rx", ()))
        self._reading = bytearray(data.get("reading", b""))
        self.global_in_nak, self.global_out_nak = data.get("global_nak", [False, False])

    # -- register access ----------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset >= self.OFF_FIFO0:
            return self._read_fifo()

        if offset == self.OFF_GRSTCTL:
            # AHBIDL always set (the master is idle), and every reset/flush
            # bit reads back done. A driver's opening move is
            # `while (!(GRSTCTL & AHBIDL));` then `GRSTCTL |= CSRST;
            # while (GRSTCTL & CSRST);` -- storage alone hangs on both.
            # Everything that is not self-clearing (TXFNUM, chiefly) is
            # ordinary read/write storage and has to read back.
            return self.grstctl | GRSTCTL_AHBIDL
        if offset == self.OFF_GINTSTS:
            # Bit 0 is CMOD: 0 means device mode, which is what we are.
            return self.gintsts
        if offset == self.OFF_GINTMSK:
            return self.gintmsk
        if offset == self.OFF_GOTGCTL:
            return self.gotgctl
        if offset == self.OFF_GOTGINT:
            return self.gotgint
        if offset == self.OFF_GAHBCFG:
            return self.gahbcfg
        if offset == self.OFF_GUSBCFG:
            return self.gusbcfg
        if offset in (self.OFF_GRXSTSR, self.OFF_GRXSTSP):
            return self._rx_status(pop=offset == self.OFF_GRXSTSP)
        if offset == self.OFF_GRXFSIZ:
            return self.grxfsiz
        if offset == self.OFF_DIEPTXF0:
            return self.dieptxf[0]
        if self.OFF_DIEPTXF1 <= offset < self.OFF_DIEPTXF1 + 4 * (NUM_ENDPOINTS - 1):
            return self.dieptxf[1 + (offset - self.OFF_DIEPTXF1) // 4]
        if offset == self.OFF_GNPTXSTS:
            # Non-periodic TX FIFO: always half empty, never queued. Firmware
            # polls this before writing a packet.
            return (self.grxfsiz & 0xFFFF) | (8 << 16)
        if offset == self.OFF_GCCFG:
            return self.gccfg
        if offset == self.OFF_CID:
            return 0x0000_2000          # the ID ST's HAL expects to see
        if offset == self.OFF_DCFG:
            return self.dcfg
        if offset == self.OFF_DCTL:
            # GINSTS (bit 2) / GONSTS (bit 3) report the global NAKs.
            return self.dctl | (4 if self.global_in_nak else 0) | (8 if self.global_out_nak else 0)
        if offset == self.OFF_DSTS:
            # SUSPSTS clear, ENUMSPD = 3 (full speed), frame number 0.
            return 3 << 1
        if offset == self.OFF_DIEPMSK:
            return self.diepmsk
        if offset == self.OFF_DOEPMSK:
            return self.doepmsk
        if offset == self.OFF_DAINT:
            return self._daint()
        if offset == self.OFF_DAINTMSK:
            return self.daintmsk
        if offset == self.OFF_DIEPEMPMSK:
            return self.diepempmsk
        if offset == self.OFF_PCGCCTL:
            return self.pcgcctl

        ep = self._endpoint_at(offset)
        if ep is not None:
            num, which = ep
            e = self.endpoints[num]
            if which == 0x00:
                return e.diepctl if offset < self.OFF_DOEPCTL0 else e.doepctl
            if which == 0x08:
                return e.diepint if offset < self.OFF_DOEPCTL0 else e.doepint
            if which == 0x10:
                return e.dieptsiz_now() if offset < self.OFF_DOEPCTL0 else e.doeptsiz_now()
            if which == 0x18:
                # DTXFSTS: words of space free in this endpoint's TX FIFO.
                return 0x200
        return 0

    def peek(self, sys: "System", offset: int) -> int:
        if offset >= self.OFF_FIFO0:
            chunk = bytes(self._reading[:4]).ljust(4, b"\0")
            return int.from_bytes(chunk, "little")
        if offset == self.OFF_GRXSTSP:
            return self._rx_status(pop=False)
        return self.read(sys, offset)

    def merge_narrow(self, sys: "System", offset: int, value: int, mask: int) -> int:
        # GINTSTS, GOTGINT, DIEPINTx and DOEPINTx are rc_w1: unwritten lanes
        # must be zero or a byte store clears the neighbouring flags.
        if offset in (self.OFF_GINTSTS, self.OFF_GOTGINT):
            return value & mask
        ep = self._endpoint_at(offset) if offset < self.OFF_FIFO0 else None
        if ep is not None and ep[1] == 0x08:
            return value & mask
        return super().merge_narrow(sys, offset, value, mask)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset >= self.OFF_FIFO0:
            self._write_fifo(offset, value, size)
            return

        if offset == self.OFF_GINTSTS:
            # rc_w1: writing 1 clears. The level-sensitive bits (RXFLVL,
            # IEPINT, OEPINT) are recomputed and cannot be cleared this way,
            # which is what the manual says and what stops a driver from
            # losing a packet it has not read yet.
            self.gintsts &= ~(value & ~(INT_RXFLVL | INT_IEPINT | INT_OEPINT
                                        | INT_GINAKEFF | INT_GONAKEFF))
            self._refresh()
            return
        if offset == self.OFF_GINTMSK:
            self.gintmsk = value
            self._refresh()
            return
        if offset == self.OFF_GAHBCFG:
            self.gahbcfg = value
            self._refresh()
            return
        if offset == self.OFF_GRSTCTL:
            self.grstctl = value & ~(
                GRSTCTL_CSRST | GRSTCTL_HSRST | GRSTCTL_FCRST
                | GRSTCTL_RXFFLSH | GRSTCTL_TXFFLSH | GRSTCTL_AHBIDL
            )
            if value & GRSTCTL_CSRST:
                self._core_reset()
                return
            if value & GRSTCTL_TXFFLSH:
                # TXFNUM (bits 10:6): one IN endpoint's FIFO, or 0x10 for all.
                # Stale bytes flushed on close/stall/class reset used to stay
                # queued and reach the host later.
                num = (value >> 6) & 0x1F
                flushed = self.endpoints if num == 0x10 else self.endpoints[num:num + 1]
                for ep in flushed:
                    ep.tx.clear()
                    ep.staging.clear()
                    ep.tx_base = 0
            if value & GRSTCTL_RXFFLSH:
                self.rx.clear()
                self._reading.clear()
            if value & (GRSTCTL_TXFFLSH | GRSTCTL_RXFFLSH):
                self._refresh()
            return
        if offset == self.OFF_GOTGCTL:
            self.gotgctl = (value & ~self.GOTGCTL_BSVLD) | self.GOTGCTL_BSVLD
            return
        if offset == self.OFF_GOTGINT:
            self.gotgint &= ~value
            return
        if offset == self.OFF_GUSBCFG:
            self.gusbcfg = value
            return
        if offset == self.OFF_GRXFSIZ:
            self.grxfsiz = value
            return
        if offset == self.OFF_DIEPTXF0:
            self.dieptxf[0] = value
            return
        if self.OFF_DIEPTXF1 <= offset < self.OFF_DIEPTXF1 + 4 * (NUM_ENDPOINTS - 1):
            self.dieptxf[1 + (offset - self.OFF_DIEPTXF1) // 4] = value
            return
        if offset == self.OFF_GCCFG:
            self.gccfg = value
            return
        if offset == self.OFF_DCFG:
            self.dcfg = value
            new = (value >> 4) & 0x7F
            if new != self.address:
                self.address = new
                log.debug("%s: device address set to %d", self.name, new)
            return
        if offset == self.OFF_DCTL:
            # SGINAK/CGINAK/SGONAK/CGONAK (bits 7-10) are write-only actions.
            if value & (1 << 7):
                self.global_in_nak = True
            if value & (1 << 8):
                self.global_in_nak = False
            if value & (1 << 9):
                self.global_out_nak = True
            if value & (1 << 10):
                self.global_out_nak = False
            self.dctl = value & ~(0xF << 7) & ~(3 << 2)
            self._refresh()
            connected = not (value & (1 << 1))      # SDIS: soft disconnect
            if connected != self.connected:
                self.connected = connected
                log.debug("%s: %s", self.name,
                          "pull-up enabled" if connected else "disconnected")
            return
        if offset == self.OFF_DIEPMSK:
            # Inputs to the IEPINT/OEPINT levels now, so recompute them.
            self.diepmsk = value
            self._refresh()
            return
        if offset == self.OFF_DOEPMSK:
            self.doepmsk = value
            self._refresh()
            return
        if offset == self.OFF_DAINTMSK:
            self.daintmsk = value
            self._refresh()
            return
        if offset == self.OFF_DIEPEMPMSK:
            self.diepempmsk = value
            # The other input to the TXFE level, and the other half of the
            # deadlock: ST's driver arms the endpoint and unmasks afterwards,
            # so whichever of the two comes second is the one that must
            # recompute.  Both do now.
            self._refresh()
            return
        if offset == self.OFF_PCGCCTL:
            self.pcgcctl = value
            return

        located = self._endpoint_at(offset)
        if located is not None:
            self._write_endpoint(located, offset, value)

    # -- endpoints ----------------------------------------------------------

    def _endpoint_at(self, offset: int) -> tuple[int, int] | None:
        for base in (self.OFF_DIEPCTL0, self.OFF_DOEPCTL0):
            if base <= offset < base + self.EP_STRIDE * NUM_ENDPOINTS:
                rel = offset - base
                return rel // self.EP_STRIDE, rel % self.EP_STRIDE
        return None

    def _write_endpoint(self, located: tuple[int, int], offset: int, value: int) -> None:
        num, which = located
        ep = self.endpoints[num]
        is_in = offset < self.OFF_DOEPCTL0

        if which == 0x00:
            if value & EPCTL_EPDIS:
                # Disable: the endpoint stops, EPENA and EPDIS read back
                # clear, and EPDISD tells the driver it happened. EPDIS used to
                # be stored and ignored, so a driver waiting on EPDISD (TinyUSB
                # does, with no timeout) waited for ever. The write carries
                # EPENA too when it is a read-modify-write, so this comes
                # BEFORE the arming below, which it must not trigger.
                ctl = value & ~(EPCTL_CNAK | EPCTL_SNAK | EPCTL_EPDIS | EPCTL_EPENA)
                if is_in:
                    ep.diepctl = ctl
                    ep.diepint |= EP_EPDISD
                else:
                    ep.doepctl = ctl
                    ep.doepint |= EP_EPDISD
                self._refresh()
                return
            if is_in:
                ep.diepctl = value & ~(EPCTL_CNAK | EPCTL_SNAK)
                if value & EPCTL_EPENA:
                    # Arming an IN endpoint hands whatever is staged to the
                    # host. Real hardware waits for an IN token; there is no
                    # token here, so the packet is simply available.
                    ep.tx_base = len(ep.tx)
                    ep.tx += ep.staging
                    ep.staging.clear()
                    ep.diepctl |= EPCTL_EPENA
            else:
                ep.doepctl = value & ~(EPCTL_CNAK | EPCTL_SNAK)
            # ARMING IS AN INPUT TO THE TXFE LEVEL, so the level has to be
            # recomputed here.  Without it an endpoint armed on an empty FIFO
            # sits with EPENA set, DIEPEMPMSK set and DIEPINT clear for ever:
            # the condition is TRUE and nothing ever evaluates it.  EP0 hid
            # this because a control transfer generates other bus events
            # (push_setup, push_out) that each call _refresh; a bulk IN
            # generates none, so the first MSC INQUIRY deadlocked exactly here.
            self._refresh()
            return
        if which == 0x08:
            # rc_w1 on both directions.
            if is_in:
                ep.diepint &= ~value
            else:
                ep.doepint &= ~value
            self._refresh()
            return
        if which == 0x10:
            # A new transfer size starts the countdown afresh.
            if is_in:
                ep.dieptsiz = value
                ep.in_sent = ep.in_packets = 0
            else:
                ep.doeptsiz = value
                ep.out_received = ep.out_packets = ep.setups_received = 0

    # -- FIFOs --------------------------------------------------------------

    def _rx_status(self, pop: bool) -> int:
        """GRXSTSR peeks the receive queue; GRXSTSP pops it.

        The word is EPNUM[3:0], BCNT[14:4], DPID[16:15], PKTSTS[20:17].
        """
        if not self.rx:
            return 0
        pktsts, epnum, data, dpid = self.rx[0]
        word = (epnum & 0xF) | ((len(data) & 0x7FF) << 4) | ((dpid & 3) << 15) \
            | ((pktsts & 0xF) << 17)
        if pop:
            self.rx.popleft()
            self._reading = bytearray(data)
            ep = self.endpoints[epnum]
            if pktsts == PKTSTS_OUT_DATA:
                ep.out_received += len(data)
                ep.out_packets += 1
            elif pktsts == PKTSTS_SETUP_DATA:
                ep.setups_received += 1
            # The phase is over once its completion entry has been taken off
            # the queue; only now may the endpoint's interrupt assert.  See
            # push_setup for why the timing matters.
            if pktsts == PKTSTS_SETUP_COMPLETE:
                ep.doepint |= EP_STUP
            elif pktsts == PKTSTS_OUT_COMPLETE:
                ep.doepint |= EP_XFRC
                # A completed OUT transfer disarms the endpoint: the core NAKs
                # until firmware re-arms it for the next one.
                ep.doepctl &= ~EPCTL_EPENA
            self._refresh()
        return word

    def _read_fifo(self) -> int:
        """Read one word out of the packet GRXSTSP handed us.

        The manual is explicit that the whole packet must be read as words,
        with the last one padded -- so a 5-byte packet is two reads, not one
        and a bit.
        """
        if not self._reading:
            return 0
        chunk = bytes(self._reading[:4]).ljust(4, b"\0")
        del self._reading[:4]
        return int.from_bytes(chunk, "little")

    def _write_fifo(self, offset: int, value: int, size: int = 4) -> None:
        index = (offset - self.OFF_FIFO0) // self.FIFO_STRIDE
        if index >= NUM_ENDPOINTS:
            return
        ep = self.endpoints[index]
        # AN ALREADY-ARMED ENDPOINT TAKES THE BYTES DIRECTLY.  `staging` exists
        # for the fill-then-arm order, where EPENA promotes what was written
        # first; but ST's non-DMA driver arms FIRST and writes the payload from
        # the TXFE interrupt afterwards, and for that order the promotion has
        # already happened, so everything written landed in `staging` and never
        # reached the host.  The FIFO is one FIFO on hardware either way.
        sink = ep.tx if ep.diepctl & EPCTL_EPENA else ep.staging
        # DIEPTSIZ.XFRSIZ is how many bytes this transfer is; the FIFO is
        # word-addressed, so the final word carries padding that must not be
        # transmitted. Trim to what the endpoint said it would send.
        #
        # *** TRIM THE CURRENT TRANSFER, NOT THE WHOLE BUFFER. *** `ep.tx` can
        # still hold a previous reply the host has not drained, and XFRSIZ
        # describes only the transfer in flight.  Trimming from 0 kept the OLD
        # bytes and discarded the new ones, which showed up as "the first reply
        # of a sequence is never delivered".
        #
        # Non-DMA drivers fill the FIFO from the TXFE interrupt.  A reply held on
        # the stack can be overwritten first if interrupt_period is large; 16-32
        # keeps such replies whole.
        sink += value.to_bytes(4, "little")[:4]
        want = ep.dieptsiz & 0x7FFFF
        base = ep.tx_base if sink is ep.tx else 0
        if want and len(sink) - base > want:
            del sink[base + want:]
        # The write may have satisfied the transfer, which clears TXFE's level.
        self._refresh()

    # -- reset --------------------------------------------------------------

    def _core_reset(self) -> None:
        self.rx.clear()
        self._reading.clear()
        for ep in self.endpoints:
            ep.tx.clear()
            ep.tx_base = 0
            ep.staging.clear()
            ep.diepint = ep.doepint = 0
        self.gintsts = 0
        log.debug("%s: core soft reset", self.name)
        self._refresh()

    def reset(self, sys: "System") -> None:
        self._core_reset()
        self.address = 0
        self.connected = False


#: Standard request codes, USB 2.0 table 9-4.
REQ_GET_STATUS = 0
REQ_CLEAR_FEATURE = 1
REQ_SET_FEATURE = 3
REQ_SET_ADDRESS = 5
REQ_GET_DESCRIPTOR = 6
REQ_SET_DESCRIPTOR = 7
REQ_GET_CONFIGURATION = 8
REQ_SET_CONFIGURATION = 9

#: Descriptor types, USB 2.0 table 9-5.
DESC_DEVICE = 1
DESC_CONFIGURATION = 2
DESC_STRING = 3
DESC_INTERFACE = 4
DESC_ENDPOINT = 5


class UsbHost:
    """Enough host to enumerate a device, driven from a test or the harness.

    It owns no timing of its own: `advance` runs the emulator for a while so
    the firmware can react, and every transfer is "push, let it run, collect".
    That keeps Unicorn on one thread, the same arrangement the GUI and the GDB
    stub use.

    The sequence in `enumerate` is USB 2.0 section 9.1.2 and is deliberately
    written from the spec rather than from what the device model makes easy:
    the host reads eight bytes of the device descriptor *first* (that is all
    it may assume before it knows bMaxPacketSize0), assigns an address, and
    only then reads the rest. Firmware that only works when the descriptor is
    read in one go is broken on real hardware, and this catches that.
    """

    #: Instructions to let the firmware run per step, and how many steps to
    #: wait before giving up on a response.
    STEP = 20_000
    STEPS = 40

    def __init__(self, otg: OtgFs, advance):
        self.otg = otg
        self.advance = advance
        self.address = 0

    # -- primitives ---------------------------------------------------------

    def _wait(self, ready) -> bool:
        for _ in range(self.STEPS):
            if ready():
                return True
            self.advance(self.STEP)
        return ready()

    def reset(self) -> None:
        """Drive a bus reset and let the device finish enumeration speed."""
        self.otg.bus_reset()
        self.address = 0
        self.advance(self.STEP)

    def control_in(self, request_type: int, request: int, value: int,
                   index: int, length: int) -> bytes:
        """A control transfer with a device-to-host data stage."""
        import struct

        self.otg.push_setup(
            struct.pack("<BBHHH", request_type, request, value, index, length)
        )
        collected = bytearray()
        mps = self.otg.endpoints[0].max_packet
        while len(collected) < length:
            if not self._wait(lambda: self.otg.in_packet_ready(0)):
                break
            packet = self.otg.take_in(0)
            collected += packet
            if len(packet) < mps:
                break               # a short packet ends the data stage
        # Status stage: the host acknowledges with a zero-length OUT.
        self.otg.push_out(0, b"")
        self.advance(self.STEP)
        return bytes(collected[:length])

    def control_out(self, request_type: int, request: int, value: int,
                    index: int, data: bytes = b"") -> bool:
        """A control transfer with no data stage, or a host-to-device one.

        Returns whether the device answered the status stage, which is how the
        host learns the request was accepted.
        """
        import struct

        self.otg.push_setup(
            struct.pack("<BBHHH", request_type, request, value, index, len(data))
        )
        if data:
            self.advance(self.STEP)
            self.otg.push_out(0, data)
        # The device acknowledges with a zero-length IN.
        # A status stage is a zero-length IN, so there is no packet to wait
        # for: an armed endpoint IS the acknowledgement.  Keep both arms.
        answered = self._wait(
            lambda: self.otg.in_packet_ready(0)
            or bool(self.otg.endpoints[0].diepctl & EPCTL_EPENA)
        )
        self.otg.take_in(0)
        return answered

    # -- standard requests --------------------------------------------------

    def get_descriptor(self, kind: int, index: int = 0, length: int = 64) -> bytes:
        return self.control_in(0x80, REQ_GET_DESCRIPTOR,
                               (kind << 8) | index, 0, length)

    def set_address(self, address: int) -> bool:
        ok = self.control_out(0x00, REQ_SET_ADDRESS, address, 0)
        if ok:
            self.address = address
        return ok

    def set_configuration(self, value: int) -> bool:
        return self.control_out(0x00, REQ_SET_CONFIGURATION, value, 0)

    # -- bulk endpoints ------------------------------------------------------
    #
    # Control transfers are only half of what a device does.  A mass-storage
    # device does its real work over two bulk endpoints, and nothing above can
    # reach them: `control_in`/`control_out` are hard-wired to endpoint 0 and
    # bracket every transfer with a SETUP and a status stage, neither of which
    # exists on a bulk pipe.  These two are the whole bulk primitive - a bulk
    # transfer IS just "push a packet" and "take packets until a short one".

    def bulk_out(self, epnum: int, data: bytes) -> bool:
        """Host -> device on a bulk OUT endpoint. False if it never took it.

        Packetised at the endpoint's max packet size with ONE completion at the
        end, because that is what a transfer is - see push_out_transfer for what
        goes wrong when each packet claims to end the transfer.

        A NAKed OUT is retried, as a host does: the device only takes data
        while the endpoint is armed, and firmware re-arms it after each
        transfer, so the host waits for that rather than sending into it.
        """
        ep = self.otg.endpoints[epnum]
        mps = (ep.doepctl & 0x7FF) or (ep.diepctl & 0x7FF) or 64
        if not self._wait(lambda: self.otg.accepts_out(epnum)):
            return False
        self.otg.push_out_transfer(epnum, data, mps)
        self.advance(self.STEP)
        return True

    def bulk_in(self, epnum: int, length: int) -> bytes:
        """Device -> host on a bulk IN endpoint, up to `length` bytes.

        A short packet ends the transfer, which is the USB rule and not a
        convenience: it is how the device signals "that is all", and a host
        that instead waited for `length` would hang on every reply shorter
        than it asked for.
        """
        collected = bytearray()
        mps = self.otg.endpoints[epnum].max_packet
        while len(collected) < length:
            if not self._wait(lambda: self.otg.in_packet_ready(epnum)):
                break
            packet = self.otg.take_in(epnum)
            collected += packet
            if len(packet) < mps:
                break
        return bytes(collected[:length])

    def enumerate(self, address: int = 5) -> dict:
        """The USB 2.0 section 9.1.2 sequence. Returns what it learned."""
        self.reset()
        head = self.get_descriptor(DESC_DEVICE, length=8)
        result: dict = {"device_head": head}
        if len(head) >= 8:
            result["max_packet0"] = head[7]
        result["addressed"] = self.set_address(address)
        result["device"] = self.get_descriptor(DESC_DEVICE, length=18)
        config = self.get_descriptor(DESC_CONFIGURATION, length=9)
        result["config_head"] = config
        if len(config) >= 4:
            total = int.from_bytes(config[2:4], "little")
            result["config"] = self.get_descriptor(DESC_CONFIGURATION, length=total)
        result["configured"] = self.set_configuration(1)
        return result


def build_usb(ctx) -> Peripheral | None:
    if ctx.name not in ("OTG_FS_GLOBAL", "USB_OTG_FS_GLOBAL"):
        return None
    # One object for the whole aperture: core, device, power/clock and the
    # FIFO windows, which the SVD does not describe at all.
    otg = OtgFs(ctx.name, 0x5000_0000, 0x0004_0000, ctx.machine.nvic, ctx.svd)

    # THE OTG PERIPHERAL ELEMENTS DECLARE NO INTERRUPT, so `first_irq` returns
    # None and `_update_irq` silently never pends anything: GINTSTS accumulates
    # for ever and the device answers nothing, however well the driver set up the
    # core and NVIC (IRQ 67).
    #
    # It is an SVD quirk, not a missing number: STM32F401.svd declares
    # `<interrupt><name>OTG_FS</name><value>67</value>` under **USART1**, and
    # none of OTG_FS_GLOBAL / _DEVICE / _HOST / _PWRCLK carries it. So the value
    # is still TAKEN FROM THE SVD - looked up device-wide by name rather than
    # per-peripheral - and no per-family interrupt table is hardcoded here,
    # which is the property `first_irq`'s docstring exists to preserve.
    if otg.irq is None:
        svd = getattr(ctx.machine, "svd", None)
        names = svd.irq_names() if svd is not None else {}
        # The FULL-SPEED core's vector only. OTG_HS used to be accepted too,
        # and since this took the first match in vector order, an SVD with no
        # OTG_FS entry could hand the FS core the HS core's interrupt.
        for wanted in ("OTG_FS", "USB_OTG_FS"):
            otg.irq = next((v for v, n in names.items() if n == wanted), None)
            if otg.irq is not None:
                break
    return otg

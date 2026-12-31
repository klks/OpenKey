# SPDX-License-Identifier: GPL-3.0-or-later
"""SPI controller.

SPI is full duplex: every byte the firmware clocks out simultaneously clocks
one in. Attached devices see that as :meth:`SerialDevice.xfer`, which returns
the byte presented on MISO during the same frame -- the reason SPI flash
emulation works as a streaming state machine rather than request/response.

The frame size matters: firmware drives some devices in 16-bit mode (CR1.DFF),
which clocks two bytes per DR access.
"""

from __future__ import annotations

import logging
from collections import deque
from typing import TYPE_CHECKING

from ..devices.base import SerialDevice
from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Spi(Peripheral):
    OFF_CR1 = 0x00
    OFF_CR2 = 0x04
    OFF_SR = 0x08
    OFF_DR = 0x0C
    OFF_CRCPR = 0x10
    OFF_RXCRCR = 0x14
    OFF_TXCRCR = 0x18
    OFF_I2SCFGR = 0x1C
    OFF_I2SPR = 0x20

    SR_RXNE = 1 << 0
    SR_TXE = 1 << 1
    SR_OVR = 1 << 6
    SR_BSY = 1 << 7

    CR1_SPE = 1 << 6
    CR1_RXONLY = 1 << 10
    CR1_DFF = 1 << 11
    CR2_RXDMAEN = 1 << 0
    CR2_TXDMAEN = 1 << 1
    CR2_RXNEIE = 1 << 6
    CR2_TXEIE = 1 << 7

    def __init__(
        self,
        name,
        base,
        size,
        nvic,
        irq: int | None,
        device: SerialDevice | None,
        svd=None,
        selectable: list[SerialDevice] | None = None,
    ):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.irq = irq
        #: Fallback device, used when no chip select is modelled.
        self.device = device
        #: Devices distinguished by chip select; the one whose CS is asserted
        #: wins. Populated by :func:`build_spi` via GPIO write callbacks.
        self.selectable = selectable or []
        self.selected: SerialDevice | None = None
        self.cr1 = 0
        self.cr2 = 0
        self.crcpr = 0x0007
        self.i2scfgr = 0
        self.i2spr = 2
        #: The receive register: at most one unread frame, unless a receive
        #: DMA stream is draining it (RXDMAEN), when it is a queue the DMA
        #: engine empties as fast as frames arrive.
        self.rx: deque[int] = deque()
        #: Overrun: a frame arrived while RXNE was still set.
        self.ovr = False
        #: DR read since the last SR read -- the second half of OVR's clear.
        self._dr_read = False
        self.frames = 0
        #: Passive listeners. Empty for every board that does not ask for
        #: one, so the check in `_xfer` costs a list truth test.
        self.spies: list = []
        if irq is not None:
            nvic.add_level_source(EXC_IRQ0 + irq, lambda sys: self._irq_line())

    def _irq_line(self) -> bool:
        # TXE is always set (transmission is instantaneous), so TXEIE alone
        # holds the line up -- which is what HAL_SPI_Transmit_IT relies on to
        # send its first byte from inside the handler.
        if self.cr2 & self.CR2_TXEIE:
            return True
        return bool(self.cr2 & self.CR2_RXNEIE and self.rx)

    def _update_irq(self) -> None:
        if self.irq is not None and self._irq_line():
            self.nvic.pend(EXC_IRQ0 + self.irq)

    @property
    def frame_bits(self) -> int:
        return 16 if (self.cr1 & self.CR1_DFF) else 8

    def on_chip_select(self, sys: "System", device: SerialDevice, level: bool) -> None:
        """A CS pin moved. Chip select is active low."""
        if not level:
            self.selected = device
        elif self.selected is device:
            self.selected = None
        device.chip_select(sys, not level)
        # Chip select is what frames an SPI exchange, so it is what a spy
        # uses to split the stream into transactions.
        for spy in self.spies:
            if level:
                spy.close_frame()
            else:
                spy.open_frame(sys, kind="spi")

    @property
    def target(self) -> SerialDevice | None:
        if self.selectable:
            return self.selected
        return self.device

    def _xfer(self, sys: "System", value: int) -> int:
        device = self.target
        if device is None:
            got = 0xFF if self.selectable else 0
        else:
            got = device.xfer(sys, value) & 0xFF
        if self.spies:
            # Every byte on this bus passes here -- the DR path, 16-bit
            # frames, and both DMA directions -- so a listener sees a DMA
            # burst exactly as it sees a byte-at-a-time exchange. Recorded
            # even with no device attached, which is when it is most useful.
            for spy in self.spies:
                spy.note_byte(value & 0xFF, got, sys)
        return got

    def _receive(self, frame: int) -> None:
        """A frame clocked in. RM0090 28.4.8: if RXNE is still set it is an
        overrun -- OVR sets and the *new* frame is lost; the unread one stays.

        This used to be an unbounded queue, so a transmit-only loop that
        never read DR left every echo queued, and the next real exchange read
        them back one stale frame at a time after HAL's OVR clear (read DR,
        read SR) had removed only one.
        """
        if self.cr2 & self.CR2_RXDMAEN or not self.rx:
            self.rx.append(frame)
        else:
            self.ovr = True

    def _status(self) -> int:
        sr = self.SR_TXE
        if self.rx:
            sr |= self.SR_RXNE
        if self.ovr:
            sr |= self.SR_OVR
        return sr

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR:
            sr = self._status()
            # OVR clears on a DR read followed by an SR read.
            if self.ovr and self._dr_read:
                self.ovr = False
            self._dr_read = False
            return sr
        if offset == self.OFF_DR:
            self._dr_read = True
            if self.rx:
                return self.rx.popleft()
            return 0
        if offset == self.OFF_CR1:
            return self.cr1
        if offset == self.OFF_CR2:
            return self.cr2
        if offset == self.OFF_CRCPR:
            return self.crcpr
        if offset == self.OFF_I2SCFGR:
            return self.i2scfgr
        if offset == self.OFF_I2SPR:
            return self.i2spr
        return 0

    def poll_safe(self, offset: int) -> bool:
        # SR, once nothing is left for the read to clear.
        return offset == self.OFF_SR and not self.ovr and not self._dr_read

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_DR:
            return self.rx[0] if self.rx else 0
        if offset == self.OFF_SR:
            return self._status()
        return self.read(sys, offset)

    def _send_frame(self, sys: "System", value: int) -> int:
        """Clock one frame out and return the frame clocked back."""
        self.frames += 1
        if self.frame_bits == 16:
            # MSB first on the wire.
            hi = self._xfer(sys, (value >> 8) & 0xFF)
            lo = self._xfer(sys, value & 0xFF)
            return ((hi << 8) | lo) & 0xFFFF
        return self._xfer(sys, value & 0xFF)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_DR:
            self._receive(self._send_frame(sys, value))
            self._update_irq()
            if self.cr2 & self.CR2_RXDMAEN:
                sys.machine.dma_kick(sys)
            return
        if offset == self.OFF_CR1:
            was = bool(self.cr1 & self.CR1_SPE)
            self.cr1 = value
            if (value & self.CR1_SPE) and not was:
                log.debug(
                    "%s enabled: %d-bit frames, %s",
                    self.name,
                    self.frame_bits,
                    "master" if value & (1 << 2) else "slave",
                )
            return
        if offset == self.OFF_CR2:
            self.cr2 = value
            self._update_irq()
            if value & (self.CR2_RXDMAEN | self.CR2_TXDMAEN):
                # A stream enabled before its request bit starts now.
                sys.machine.dma_kick(sys)
        elif offset == self.OFF_CRCPR:
            self.crcpr = value
        elif offset == self.OFF_I2SCFGR:
            self.i2scfgr = value
        elif offset == self.OFF_I2SPR:
            self.i2spr = value
        elif offset == self.OFF_SR:
            pass  # flags we model are all derived

    # -- DMA ----------------------------------------------------------------

    def dma_request(self, sys: "System", offset: int, to_peripheral: bool) -> bool:
        if offset != self.OFF_DR:
            return True
        return bool(self.cr2 & (self.CR2_TXDMAEN if to_peripheral else self.CR2_RXDMAEN))

    def dma_available(self, sys: "System", offset: int) -> int | None:
        if offset != self.OFF_DR or self.cr1 & self.CR1_RXONLY:
            return None         # receive-only mode clocks on its own
        return len(self.rx)

    def write_dma(self, sys: "System", offset: int, items: list[int], width: int) -> None:
        if offset != self.OFF_DR or self.target is None:
            return super().write_dma(sys, offset, items, width)
        receiving = bool(self.cr2 & self.CR2_RXDMAEN)
        for value in items:
            frame = self._send_frame(sys, value)
            if receiving:
                # A receive stream is running alongside (HAL's
                # TransmitReceive_DMA): what comes back is its data.
                self.rx.append(frame)
        if receiving:
            sys.machine.dma_kick(sys)
        # Otherwise what comes back during a DMA transmit is dropped. On
        # hardware nothing is reading RXNE, so the receive register overruns
        # and the bytes are lost; queueing them instead left the echo of the
        # whole transfer sitting in front of the *next* ordinary exchange,
        # which then read one stale byte per frame and never caught up. A
        # display driver that pushes a frame by DMA and then reads a status
        # register is the shape that breaks -- found by making the self-test
        # firmware program a flash page by DMA and read it back, which came
        # back erased.
        #
        # The simplification: hardware keeps the *first* byte and sets OVR,
        # where this keeps none. Firmware that clears OVR the way ST's HAL
        # does (read DR, read SR) sees no difference; firmware that forgets
        # gets a clean read here rather than one stale byte.

    def read_dma(self, sys: "System", offset: int, count: int, width: int) -> list[int]:
        if offset != self.OFF_DR:
            return super().read_dma(sys, offset, count, width)
        out = []
        for _ in range(count):
            if self.rx:
                out.append(self.rx.popleft())
            else:
                # Receive-only mode clocks the bus by itself.
                out.append(self._send_frame(sys, 0xFFFF))
        return out


def build_spi(ctx) -> Peripheral | None:
    from ..util import parse_pin

    name = ctx.name
    if not name.startswith("SPI") or not name[3:].isdigit():
        return None

    attached = ctx.devices.find_serial_all(name)
    with_cs = [d for d in attached if d.cs_pin]
    without_cs = [d for d in attached if not d.cs_pin]

    if len(attached) > 1 and without_cs:
        log.warning(
            "%s has %d devices but %s declare no cs_pin; they cannot be told apart",
            name, len(attached), [d.name for d in without_cs],
        )
    for device in without_cs:
        if device.FRAMED_BY_CHIP_SELECT:
            # Nothing calls chip_select on a device with no cs_pin, and this
            # kind only resets its command state there: it decodes the FIRST
            # command and treats every later byte as that command's data.
            log.warning(
                "%s: %s frames its commands by chip select but declares no "
                "cs_pin, so only its first command will be decoded -- name the "
                "CS pin in the board file", name, device.name or type(device).__name__,
            )

    spi = Spi(
        name,
        ctx.base,
        max(ctx.size, 0x24),
        ctx.machine.nvic,
        first_irq(ctx.svd),
        without_cs[0] if without_cs else None,
        ctx.svd,
        selectable=with_cs,
    )

    for device in with_cs:
        port, pin = parse_pin(device.cs_pin)

        def on_cs(sys, level, _device=device):
            spi.on_chip_select(sys, _device, level)

        ctx.gpio.add_write_callback(port, pin, on_cs)
        log.info("%s <- %s (CS %s)", name, device.connect(name), device.cs_pin)

    for device in without_cs:
        log.info("%s <- %s", name, device.connect(name))

    spi.spies = ctx.devices.find_spies(name)
    for spy in spi.spies:
        log.info("%s <- %s (passive)", name, spy.name)

    return spi

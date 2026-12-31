# SPDX-License-Identifier: GPL-3.0-or-later
"""USART/UART.

The register layout is identical on F1 and F4 (the F7/L4-style USART with
ISR/RDR/TDR is a different design and not used by either family here).

Transmission is instantaneous: TXE and TC read as set, so firmware never
blocks. Bytes go to an attached device (typically a probe that prints firmware
``printf`` output) and received bytes come back from the same device.
"""

from __future__ import annotations

import logging
from collections import deque
from typing import TYPE_CHECKING

from ..devices.base import SerialDevice
from .base import Peripheral, first_irq, named_irq
from .core import EXC_IRQ0

#: The U(S)ART interrupt numbers on every STM32F1/F2/F4 part, for the SVDs that
#: do not name them: ST's STM32F401/F411 files attribute OTG_FS_WKUP (42) and
#: OTG_FS (67) to USART1 and list nothing for USART2/USART6. Taken from the
#: parts' reference manuals (vector tables), not from any SVD.
USART_IRQ_FALLBACK = {"USART1": 37, "USART2": 38, "USART3": 39, "UART4": 52, "UART5": 53, "USART6": 71}

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Usart(Peripheral):
    OFF_SR = 0x00
    OFF_DR = 0x04
    OFF_BRR = 0x08
    OFF_CR1 = 0x0C
    OFF_CR2 = 0x10
    OFF_CR3 = 0x14
    OFF_GTPR = 0x18

    SR_PE = 1 << 0
    SR_FE = 1 << 1
    SR_NE = 1 << 2
    SR_ORE = 1 << 3
    SR_IDLE = 1 << 4
    SR_RXNE = 1 << 5
    SR_TC = 1 << 6
    SR_TXE = 1 << 7

    CR1_IDLEIE = 1 << 4
    CR1_RXNEIE = 1 << 5
    CR1_TCIE = 1 << 6
    CR1_TXEIE = 1 << 7
    CR1_UE = 1 << 13
    CR3_DMAR = 1 << 6
    CR3_DMAT = 1 << 7

    #: Most bytes pulled from a device in one go for a receive DMA, so an
    #: endless feed cannot stall the pump.
    DEVICE_DRAIN_LIMIT = 256

    def __init__(self, name, base, size, nvic, irq: int | None, device: SerialDevice | None, svd=None):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.irq = irq
        self.device = device
        self.cr1 = 0
        self.cr2 = 0
        self.cr3 = 0
        self.brr = 0
        self.gtpr = 0
        self.rx: deque[int] = deque()
        #: Passive listeners; see devices/bus_spy.py.
        self.spies: list = []
        self.tx_count = 0
        #: SR.IDLE: something was received and the line has gone quiet. Set
        #: when the receive side drains; cleared by reading SR then DR. It is
        #: what HAL_UARTEx_ReceiveToIdle_DMA waits for to learn a message ended.
        self.idle = False
        self._sr_saw_idle = False
        if irq is not None:
            nvic.add_level_source(EXC_IRQ0 + irq, self._irq_line)

    # -- interrupt ----------------------------------------------------------

    def _note_rx(self, byte: int, sys: "System") -> int:
        """Record a byte at the moment firmware consumes it.

        Recording when it was *queued* would say what was offered rather than
        what was read, and the two differ whenever firmware is slow or never
        reads at all.
        """
        for spy in self.spies:
            spy.note_uart(byte, False, sys)
        return byte

    def _irq_line(self, sys: "System | None") -> bool:
        # TXE/TC are permanently asserted, so a firmware that enables TXEIE
        # gets a continuous interrupt, exactly as on hardware when it has
        # nothing left to send.
        if self.cr1 & (self.CR1_TXEIE | self.CR1_TCIE):
            return True
        if self.cr1 & self.CR1_IDLEIE and self.idle:
            return True
        if self.cr1 & self.CR1_RXNEIE:
            if self.rx:
                return True
            return sys is not None and self.device is not None and self.device.rx_pending(sys)
        return False

    def _update_irq(self, sys: "System | None") -> None:
        if self.irq is not None and self._irq_line(sys):
            self.nvic.pend(EXC_IRQ0 + self.irq)

    # -- data ---------------------------------------------------------------

    def push_rx(self, value: int) -> None:
        """Feed a byte to the firmware as if it had been received.

        Raises RXNE's interrupt like any other arrival: the GUI console types
        through here, and an interrupt-driven receive never saw a keystroke.
        """
        self.rx.append(value & 0xFF)
        self._update_irq(None)

    def _rx_waiting(self, sys: "System") -> bool:
        return bool(self.rx) or (self.device is not None and self.device.rx_pending(sys))

    def _status(self, sys: "System") -> int:
        sr = self.SR_TXE | self.SR_TC
        if self._rx_waiting(sys):
            sr |= self.SR_RXNE
        if self.idle:
            sr |= self.SR_IDLE
        return sr

    def _consumed(self, sys: "System") -> None:
        """A received byte was taken; if that was the last, the line is idle."""
        if not self._rx_waiting(sys):
            self.idle = True
        # More bytes waiting keep RXNE -- and its interrupt -- up.
        self._update_irq(sys)

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR:
            self._sr_saw_idle = self.idle
            return self._status(sys)
        if offset == self.OFF_DR:
            if self._sr_saw_idle:
                self.idle = False           # SR then DR clears IDLE
                self._sr_saw_idle = False
            if self.rx:
                byte = self._note_rx(self.rx.popleft(), sys)
            elif self.device is not None and self.device.rx_pending(sys):
                byte = self._note_rx(self.device.rx_byte(sys) & 0xFF, sys)
            else:
                return 0
            self._consumed(sys)
            return byte
        if offset == self.OFF_BRR:
            return self.brr
        if offset == self.OFF_CR1:
            return self.cr1
        if offset == self.OFF_CR2:
            return self.cr2
        if offset == self.OFF_CR3:
            return self.cr3
        if offset == self.OFF_GTPR:
            return self.gtpr
        return 0

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_DR:
            return self.rx[0] if self.rx else 0
        if offset == self.OFF_SR:
            return self._status(sys)
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_DR:
            byte = value & 0xFF
            self.tx_count += 1
            for spy in self.spies:
                spy.note_uart(byte, True, sys)
            if self.device is not None:
                self.device.xfer(sys, byte)
            else:
                log.log(5, "%s TX 0x%02x", self.name, byte)
            self._update_irq(sys)
            return
        if offset == self.OFF_SR:
            # Writing SR only clears the sticky flags we do not model.
            return
        if offset == self.OFF_BRR:
            self.brr = value
            return
        if offset == self.OFF_CR1:
            was_enabled = bool(self.cr1 & self.CR1_UE)
            self.cr1 = value
            if (value & self.CR1_UE) and not was_enabled:
                log.debug("%s enabled (BRR=0x%04x)", self.name, self.brr)
            self._update_irq(sys)
            return
        if offset == self.OFF_CR2:
            self.cr2 = value
        elif offset == self.OFF_CR3:
            self.cr3 = value
            if value & (self.CR3_DMAR | self.CR3_DMAT):
                # HAL enables the stream first and sets DMAT/DMAR after; the
                # request is what starts it.
                sys.machine.dma_kick(sys)
        elif offset == self.OFF_GTPR:
            self.gtpr = value

    # -- DMA ----------------------------------------------------------------

    def dma_request(self, sys: "System", offset: int, to_peripheral: bool) -> bool:
        if offset != self.OFF_DR:
            return True
        return bool(self.cr3 & (self.CR3_DMAT if to_peripheral else self.CR3_DMAR))

    def dma_available(self, sys: "System", offset: int) -> int | None:
        """Only what has actually arrived. A receive DMA used to be handed a
        zero-filled buffer the moment it was enabled."""
        if offset != self.OFF_DR:
            return None
        if self.device is not None:
            for _ in range(self.DEVICE_DRAIN_LIMIT):
                if not self.device.rx_pending(sys):
                    break
                self.rx.append(self.device.rx_byte(sys) & 0xFF)
        return len(self.rx)

    def write_dma(self, sys: "System", offset: int, items: list[int], width: int) -> None:
        if offset != self.OFF_DR or self.device is None:
            return super().write_dma(sys, offset, items, width)
        self.tx_count += len(items)
        for value in items:
            byte = value & 0xFF
            for spy in self.spies:
                spy.note_uart(byte, True, sys)
            self.device.xfer(sys, byte)

    def read_dma(self, sys: "System", offset: int, count: int, width: int) -> list[int]:
        if offset != self.OFF_DR:
            return super().read_dma(sys, offset, count, width)
        out = []
        for _ in range(count):
            if not self.rx:
                break
            out.append(self._note_rx(self.rx.popleft(), sys))
        self._consumed(sys)
        return out


def build_usart(ctx) -> Peripheral | None:
    name = ctx.name
    if not (name.startswith("USART") or name.startswith("UART")):
        return None
    device = ctx.devices.find_serial(name)
    if device is not None:
        log.info("%s <- %s", name, device.connect(name))
    # The interrupt NAMED after the peripheral; when the SVD names none, the
    # part's table rather than whatever interrupt the SVD misfiled here (see
    # USART_IRQ_FALLBACK and base.first_irq's note).
    irq = named_irq(ctx.svd, name)
    if irq is None:
        irq = USART_IRQ_FALLBACK.get(name)
        if irq is not None:
            log.warning("%s: the SVD names no %s interrupt (it lists %s); using IRQ %d from the part's vector table",
                        name, name, [i.name for i in ctx.svd.interrupts] if ctx.svd is not None and ctx.svd.interrupts else "none", irq)
        else:
            irq = first_irq(ctx.svd)
    usart = Usart(
        name,
        ctx.base,
        max(ctx.size, 0x1C),
        ctx.machine.nvic,
        irq,
        device,
        ctx.svd,
    )
    usart.spies = ctx.devices.find_spies(name)
    for spy in usart.spies:
        log.info("%s <- %s (passive)", name, spy.name)
    return usart

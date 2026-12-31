# SPDX-License-Identifier: GPL-3.0-or-later
"""I2C controller (master mode).

The STM32 F1/F4 I2C peripheral has a fiddly handshake -- firmware sets START,
polls SR1.SB, writes the address, polls SR1.ADDR, then *reads SR1 followed by
SR2* to clear it. Getting that clear-sequence right matters: firmware that
never sees ADDR clear will spin forever.

Only master mode is modelled, which is what firmware uses to talk to the
EEPROMs and sensors on these boards.
"""

from __future__ import annotations

import logging
from collections import deque
from enum import Enum, auto
from typing import TYPE_CHECKING

from ..devices.base import SerialDevice
from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class State(Enum):
    IDLE = auto()
    STARTED = auto()      # START sent, SB set, waiting for address
    ADDRESSED = auto()    # address ACKed, ADDR set, waiting for SR1/SR2 read
    TRANSFER = auto()     # data phase


class I2c(Peripheral):
    OFF_CR1 = 0x00
    OFF_CR2 = 0x04
    OFF_OAR1 = 0x08
    OFF_OAR2 = 0x0C
    OFF_DR = 0x10
    OFF_SR1 = 0x14
    OFF_SR2 = 0x18
    OFF_CCR = 0x1C
    OFF_TRISE = 0x20

    CR1_PE = 1 << 0
    CR1_START = 1 << 8
    CR1_STOP = 1 << 9
    CR1_ACK = 1 << 10

    SR1_SB = 1 << 0
    SR1_ADDR = 1 << 1
    SR1_BTF = 1 << 2
    SR1_RXNE = 1 << 6
    SR1_TXE = 1 << 7
    SR1_AF = 1 << 10

    SR2_MSL = 1 << 0
    SR2_BUSY = 1 << 1
    SR2_TRA = 1 << 2

    def __init__(self, name, base, size, nvic, irq: int | None, device: SerialDevice | None, svd=None):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.irq = irq
        self.device = device
        self.cr1 = 0
        self.cr2 = 0
        self.ccr = 0
        self.trise = 2
        self.oar1 = 0
        self.oar2 = 0

        self.state = State.IDLE
        self.sr1 = 0
        self.address = 0
        self.reading = False
        self.rx: deque[int] = deque()
        #: Passive listeners; see devices/bus_spy.py.
        self.spies: list = []
        #: A STOP was requested while a received byte was still pending.
        self._stopping = False
        #: Set once SR1 has been read, so the following SR2 read clears ADDR.
        self._sr1_read = False
        #: SR1 has reported BTF since the last DR read.
        self._btf_seen = False

    # -- helpers ------------------------------------------------------------

    def _nack(self) -> None:
        self.sr1 |= self.SR1_AF
        self.state = State.IDLE

    def _fetch_rx(self, sys: "System") -> None:
        """Clock a byte in from the device so RXNE has something to report."""
        if self.device is not None:
            self.rx.append(self.device.xfer(sys, 0xFF) & 0xFF)
        else:
            self.rx.append(0xFF)

    # -- registers ----------------------------------------------------------

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR1:
            self._sr1_read = True
            sr1 = self.sr1
            if self.state == State.TRANSFER:
                if self.reading:
                    if not self.rx:
                        self._fetch_rx(sys)
                    if self.rx:
                        # RXNE *and* BTF: a byte is waiting in DR and, with
                        # transfer instantaneous, the next is already in the
                        # shift register. HAL's 2- and 3-byte receives wait
                        # on BTF and timed out; AN2824-style drivers hung.
                        # SPL's MASTER_BYTE_RECEIVED masks, so the extra bit
                        # is invisible to it.
                        sr1 |= self.SR1_RXNE | self.SR1_BTF
                        self._btf_seen = True
                else:
                    sr1 |= self.SR1_TXE | self.SR1_BTF
            elif self.state == State.ADDRESSED and not self.reading:
                # TXE reports an empty data register, and the data register is
                # empty throughout the address phase -- so hardware has ADDR
                # and TXE set *together*, which is exactly why ST defines
                # I2C_EVENT_MASTER_TRANSMITTER_MODE_SELECTED as the pair
                # (BUSY|MSL|ADDR|TXE|TRA).
                #
                # Reporting ADDR without TXE makes that composite event
                # impossible to observe: `I2C_CheckEvent` reads SR1 then SR2,
                # the SR2 read clears ADDR, and ADDR never comes back. The
                # firmware spins on the same check for ever.
                #
                # BTF is deliberately not included: it means a byte finished,
                # which has not happened yet, and setting it here would turn
                # this into MASTER_BYTE_TRANSMITTED instead.
                sr1 |= self.SR1_TXE
            return sr1

        if offset == self.OFF_SR2:
            sr2 = 0
            if self.state != State.IDLE:
                sr2 |= self.SR2_MSL | self.SR2_BUSY
            # TRA says which way data is moving, which is only decided by the
            # address byte -- so it must not appear between START and the
            # address. It used to, which made the event after START read as
            # 0x00070001 where ST's I2C_EVENT_MASTER_MODE_SELECT is
            # 0x00030001. `I2C_CheckEvent` masks, so firmware still matched;
            # firmware comparing the event for equality would not have.
            if not self.reading and self.state in (State.ADDRESSED, State.TRANSFER):
                sr2 |= self.SR2_TRA
            # Reading SR1 then SR2 is the documented way to clear ADDR.
            if self._sr1_read and (self.sr1 & self.SR1_ADDR):
                self.sr1 &= ~self.SR1_ADDR
                self.state = State.TRANSFER
                log.log(5, "%s ADDR cleared, entering data phase", self.name)
            self._sr1_read = False
            return sr2

        if offset == self.OFF_DR:
            self._btf_seen = False
            if not self.rx:
                self._fetch_rx(sys)
            value = self.rx.popleft() if self.rx else 0xFF
            for spy in self.spies:
                spy.note_byte(None, value, sys, kind="i2c")
            if self._stopping and not self.rx:
                # The deferred STOP lands once its last byte has been read.
                self._finish_transfer(sys)
                for spy in self.spies:
                    spy.close_frame()
            return value

        return {
            self.OFF_CR1: self.cr1,
            self.OFF_CR2: self.cr2,
            self.OFF_OAR1: self.oar1,
            self.OFF_OAR2: self.oar2,
            self.OFF_CCR: self.ccr,
            self.OFF_TRISE: self.trise,
        }.get(offset, 0)

    def peek(self, sys: "System", offset: int) -> int:
        """SR1, SR2 and DR all have read side effects: SR1 arms the ADDR
        clear, SR2 completes it, and SR1/DR clock a byte in from the device."""
        if offset == self.OFF_SR1:
            sr1 = self.sr1
            if self.state == State.TRANSFER:
                if self.reading:
                    if self.rx:
                        sr1 |= self.SR1_RXNE | self.SR1_BTF
                else:
                    sr1 |= self.SR1_TXE | self.SR1_BTF
            elif self.state == State.ADDRESSED and not self.reading:
                sr1 |= self.SR1_TXE
            return sr1
        if offset == self.OFF_SR2:
            sr2 = 0
            if self.state != State.IDLE:
                sr2 |= self.SR2_MSL | self.SR2_BUSY
            if not self.reading and self.state in (State.ADDRESSED, State.TRANSFER):
                sr2 |= self.SR2_TRA
            return sr2
        if offset == self.OFF_DR:
            return self.rx[0] if self.rx else 0
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR1:
            # START and STOP are cleared by hardware once the condition has
            # been generated, and storing them would be actively harmful:
            # every driver sets them with `CR1 |= START`, a read-modify-write,
            # so a retained bit is re-asserted by the *next* unrelated write.
            # A retained STOP in particular then tears down the transaction
            # the retained START just began -- the peripheral returns to idle
            # inside the caller's "wait for SB" loop and spins forever. This
            # only bites from the second transaction onwards, which is why a
            # single-shot test never saw it.
            self.cr1 = value & ~(self.CR1_START | self.CR1_STOP)
            if value & self.CR1_START:
                if self.device is not None and self.state != State.IDLE:
                    # A *repeated* start. On the wire this re-frames the
                    # transfer: the next byte is an address again, not data.
                    # Without telling the device, it keeps treating bytes as
                    # data and the address byte of the read phase gets written
                    # into it -- which is the whole write-then-read-back idiom,
                    # so every EEPROM read returned nothing.
                    self.device.chip_select(sys, False)
                    self.rx.clear()
                self.state = State.STARTED
                self.sr1 |= self.SR1_SB
                self.sr1 &= ~self.SR1_AF
                for spy in self.spies:
                    spy.open_frame(sys, kind="i2c")
                log.log(5, "%s START", self.name)
                self._raise_irq()
            if value & self.CR1_STOP:
                # A STOP requested during a *read* must not discard the byte
                # already on its way. ST's single-byte receive is
                #
                #     I2C_AcknowledgeConfig(I2Cx, DISABLE);
                #     I2C_GenerateSTOP(I2Cx, ENABLE);
                #     while (!I2C_CheckEvent(I2Cx, MASTER_BYTE_RECEIVED));
                #     data = I2C_ReceiveData(I2Cx);
                #
                # -- STOP is asked for *before* the byte is read, because on
                # hardware the condition is generated after the transfer in
                # progress finishes and RXNE still sets for it. Tearing the
                # transfer down here left RXNE permanently clear and that
                # wait loop spinning for ever.
                if self.reading and self.state == State.TRANSFER:
                    # After a BTF the firmware has been told TWO bytes are in
                    # hand (DR and the shift register) and reads both after
                    # the STOP -- HAL's size-2 and size-3 endings do exactly
                    # this -- so both must still be there.
                    want = 2 if self._btf_seen else 1
                    for _ in range(want - len(self.rx)):
                        self._fetch_rx(sys)
                    if self.rx:
                        self._stopping = True
                        return
                self._finish_transfer(sys)
                for spy in self.spies:
                    spy.close_frame()
                log.log(5, "%s STOP", self.name)
            if not (value & self.CR1_PE):
                self.state = State.IDLE
                self.sr1 = 0
            return

        if offset == self.OFF_DR:
            byte = value & 0xFF
            if self.state == State.STARTED:
                # This write is the address byte: bit 0 selects read/write.
                self.address = byte >> 1
                self.reading = bool(byte & 1)
                for spy in self.spies:
                    spy.note_address(self.address, self.reading)
                self.sr1 &= ~self.SR1_SB
                if self.device is None:
                    self._nack()
                    log.log(5, "%s no device at 0x%02x -> NACK", self.name, self.address)
                    return
                self.device.chip_select(sys, True)
                self.device.xfer(sys, byte)
                if not self.device.acks_address(sys, self.address):
                    # Nobody answered: AF, as the hardware reports it. ADDR
                    # used to set regardless, so probing an absent part
                    # returned plausible data and a bus scan found a device
                    # at every address.
                    self.device.chip_select(sys, False)
                    self._nack()
                    log.log(5, "%s no ACK from 0x%02x", self.name, self.address)
                    return
                self.sr1 |= self.SR1_ADDR
                self.state = State.ADDRESSED
                log.log(
                    5, "%s addressed 0x%02x for %s",
                    self.name, self.address, "read" if self.reading else "write",
                )
                self._raise_irq()
                return
            # Data phase.
            if self.device is not None:
                self.device.xfer(sys, byte)
            for spy in self.spies:
                spy.note_byte(byte, None, sys, kind="i2c")
            self._raise_irq()
            return

        if offset == self.OFF_SR1:
            self.sr1 &= value  # write-0-to-clear for the sticky error bits
            return

        if offset == self.OFF_CR2:
            self.cr2 = value
        elif offset == self.OFF_OAR1:
            self.oar1 = value
        elif offset == self.OFF_OAR2:
            self.oar2 = value
        elif offset == self.OFF_CCR:
            self.ccr = value
        elif offset == self.OFF_TRISE:
            self.trise = value

    def _finish_transfer(self, sys: "System") -> None:
        """Actually end the transfer: deselect, clear state, drop buffers."""
        if self.device is not None and self.state != State.IDLE:
            self.device.chip_select(sys, False)
        self.state = State.IDLE
        self.sr1 = 0
        self.rx.clear()
        self._stopping = False
        self._btf_seen = False

    def _raise_irq(self) -> None:
        # CR2.ITEVTEN (bit 9) / ITBUFEN (bit 10)
        if self.irq is not None and (self.cr2 & (1 << 9)):
            self.nvic.pend(EXC_IRQ0 + self.irq)


def build_i2c(ctx) -> Peripheral | None:
    name = ctx.name
    if not name.startswith("I2C") or not name[3:].isdigit():
        return None
    device = ctx.devices.find_serial(name)
    if device is not None:
        log.info("%s <- %s", name, device.connect(name))
    spies = ctx.devices.find_spies(name)
    for spy in spies:
        log.info("%s <- %s (passive)", name, spy.name)
    i2c = I2c(
        name,
        ctx.base,
        max(ctx.size, 0x24),
        ctx.machine.nvic,
        first_irq(ctx.svd),
        device,
        ctx.svd,
    )
    i2c.spies = spies
    return i2c

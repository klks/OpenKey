# SPDX-License-Identifier: GPL-3.0-or-later
"""External devices: the things wired to the chip's pins.

A device attaches to a named peripheral (``SPI2``, ``USART1``, ``FSMC.BANK1``,
or a software-SPI bus defined in config) and exchanges data with it. Two
shapes cover everything implemented here:

* :class:`SerialDevice` -- byte streams (SPI flash, UART probes, touch
  controllers). SPI is full duplex, so a write returns the byte clocked back.
* :class:`MemDevice` -- address/data buses (a display on the FSMC), where the
  address itself carries meaning.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class ExtDevice:
    """Base for anything attached to a peripheral."""

    #: Name of the peripheral this device is wired to.
    peripheral: str = ""
    #: Human-readable name used in logs.
    name: str = ""
    #: Active-low chip-select pin, when several devices share one bus.
    #: ``None`` means "always selected", which is right for a lone device.
    cs_pin: str | None = None

    def connect(self, peripheral_name: str) -> str:
        """Called when a peripheral binds this device. Returns a log label."""
        return f"{peripheral_name} {self.name or type(self).__name__}"

    def reset(self, sys: "System") -> None:
        pass

    def finish(self, sys: "System") -> None:
        """Called when emulation stops -- flush files, write images."""


class SerialDevice(ExtDevice):
    """A byte-oriented device.

    ``xfer`` models one SPI frame: the byte the master clocks out, returning
    the byte clocked back simultaneously. Half-duplex users (USART) ignore the
    return value and call :meth:`rx_pending`/:meth:`rx_byte` instead.
    """

    #: True for a device whose command state machine only resets when chip
    #: select is released -- an SPI flash, an MFRC522. On a hardware SPI bus
    #: with no `cs_pin` nothing ever calls chip_select, so such a device
    #: decodes its FIRST command and treats every later byte as that
    #: command's data. build_spi warns about it.
    FRAMED_BY_CHIP_SELECT = False

    def xfer(self, sys: "System", value: int) -> int:
        raise NotImplementedError

    def chip_select(self, sys: "System", selected: bool) -> None:
        """Chip-select asserted (True) or released (False). Devices with a
        command state machine reset it here."""

    def next_miso(self, sys: "System") -> int | None:
        """The byte this device will drive during the next SPI frame, without
        consuming anything -- or None if it cannot say before seeing MOSI.

        A hardware SPI controller hands the device a whole byte and takes the
        reply, so it never needs this. A bit-banged bus does: firmware samples
        MISO bit by bit *during* the frame, before the byte it is sending is
        complete. Every device here answers from bytes already received, so
        it can say in advance.
        """
        return None

    def acks_address(self, sys: "System", address: int) -> bool:
        """I2C: did the address byte just sent (7-bit `address`) select this
        device? A device that knows its own address says no to the others,
        so the controller can raise AF -- a bus scan otherwise finds a device
        at every address."""
        return True

    def rx_pending(self, sys: "System") -> bool:
        return False

    def rx_byte(self, sys: "System") -> int:
        return 0


class MemDevice(ExtDevice):
    """A device on an address/data bus (FSMC)."""

    def read(self, sys: "System", addr: int, size: int = 2) -> int:
        return 0

    def write(self, sys: "System", addr: int, value: int, size: int = 2) -> None:
        pass


class DeviceRegistry:
    """Holds every configured external device and matches them to peripherals."""

    def __init__(self) -> None:
        self.all: list[ExtDevice] = []

    def add(self, device: ExtDevice) -> None:
        self.all.append(device)

    def find_serial(self, peripheral_name: str) -> SerialDevice | None:
        for d in self.all:
            if isinstance(d, SerialDevice) and d.peripheral == peripheral_name:
                return d
        return None

    def find_serial_all(self, peripheral_name: str) -> list[SerialDevice]:
        """Every serial device on a bus. More than one means they are
        distinguished by chip select."""
        return [
            d for d in self.all
            if isinstance(d, SerialDevice) and d.peripheral == peripheral_name
        ]

    def find_mem(self, peripheral_name: str) -> MemDevice | None:
        for d in self.all:
            if isinstance(d, MemDevice) and d.peripheral == peripheral_name:
                return d
        return None

    def find_spies(self, peripheral_name: str) -> list:
        """Passive listeners on a bus.

        Kept apart from `find_serial` on purpose: that returns the endpoint
        and a spy must never be mistaken for one, or attaching a listener
        would silently replace the device it was meant to listen to.
        """
        from .bus_spy import BusSpy

        return [d for d in self.all
                if isinstance(d, BusSpy) and d.peripheral == peripheral_name]

    def find_all(self, peripheral_name: str) -> list[ExtDevice]:
        return [d for d in self.all if d.peripheral == peripheral_name]

    def finish(self, sys: "System") -> None:
        for d in self.all:
            try:
                d.finish(sys)
            except Exception:
                log.exception("error finishing device %s", d.name or type(d).__name__)

    def __iter__(self):
        return iter(self.all)

    def __len__(self) -> int:
        return len(self.all)

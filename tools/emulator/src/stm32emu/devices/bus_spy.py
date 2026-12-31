# SPDX-License-Identifier: GPL-3.0-or-later
"""A passive listener on a serial bus.

Attach one to an SPI, I2C or software-SPI bus and it records what crosses it,
as *transactions* rather than as a stream of bytes: an SPI frame between chip
selects, or an I2C exchange between START and STOP, with the address and
direction the firmware asked for.

It is passive on purpose. `usart_probe` is a device -- it answers the bus --
whereas a spy sits alongside whatever is already attached and never responds,
so adding one cannot change what the firmware sees. That also means it works
when *nothing* is attached, which is the case you most want it for: a board
addressing a chip the board file forgot to declare shows up as transactions
to an address that never answers, rather than as one line of prose at `-vv`
saying `no device at 0x50 -> NACK`.

What it is for, from having wanted it repeatedly:

* seeing what firmware actually says to a device, when the device model is
  the thing under suspicion;
* asserting on an exchange from a test -- `spy.transactions` is data, so a
  test can say "it wrote 0xDEADBEEF to offset 0x10 and read it back";
* diffing two runs of the same board to find where they diverge.

Bytes are captured at the one place every byte passes through -- `Spi._xfer`,
the I2C data register, `SoftwareSpi`'s shift loop -- so a DMA transfer is
recorded exactly like a byte-at-a-time one.
"""

from __future__ import annotations

import logging
from collections import deque
from dataclasses import dataclass, field
from typing import TYPE_CHECKING

from ..config import BusSpyConfig

if TYPE_CHECKING:
    from ..config import PathResolver
    from ..system import System

log = logging.getLogger(__name__)


@dataclass
class Transaction:
    """One framed exchange on a bus."""

    #: "spi" or "i2c".
    kind: str
    #: Virtual cycle the frame opened at.
    started: int = 0
    #: I2C only: the 7-bit address and whether the firmware asked to read.
    address: int | None = None
    reading: bool = False
    #: Bytes the firmware sent, and what came back in the same slots. For SPI
    #: these are the two halves of a full-duplex exchange and are the same
    #: length; for I2C only one direction is meaningful per transaction.
    mosi: bytearray = field(default_factory=bytearray)
    miso: bytearray = field(default_factory=bytearray)
    #: True once the frame has been closed by a chip-select release or STOP.
    complete: bool = False
    #: UART only: whether this run of bytes was going out.
    sending: bool = False

    def __len__(self) -> int:
        return max(len(self.mosi), len(self.miso))

    def summary(self, limit: int = 16) -> str:
        def show(data: bytearray) -> str:
            head = data[:limit].hex(" ")
            return head + (" ..." if len(data) > limit else "")

        if self.kind == "uart":
            data = self.mosi if self.sending else self.miso
            way = "tx" if self.sending else "rx"
            text = bytes(data).decode("utf-8", "replace")
            printable = "".join(c if 32 <= ord(c) < 127 else "." for c in text)
            return f"uart {way} [{len(data)}] {printable[:limit * 2]}"
        if self.kind == "i2c":
            where = "?" if self.address is None else f"0x{self.address:02x}"
            way = "read" if self.reading else "write"
            data = self.miso if self.reading else self.mosi
            return f"i2c {where} {way} [{len(data)}] {show(data)}"
        return (f"spi [{len(self)}] "
                f"mosi {show(self.mosi)} | miso {show(self.miso)}")


class BusSpy:
    """Listener attached to one bus by name.

    Deliberately *not* a `SerialDevice`: `DeviceRegistry.find_serial` returns
    the first match and treats it as the endpoint, so being one would mean a
    spy silently replaced the real device.
    """

    #: Transactions kept. A board pushing a framebuffer over SPI generates
    #: thousands, and keeping every one would dwarf the machine it is
    #: watching -- the recent ones are what a person reads.
    DEFAULT_CAPACITY = 256

    def __init__(self, config: BusSpyConfig, paths: "PathResolver | None" = None):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or f"{config.peripheral} spy"
        self.transactions: deque[Transaction] = deque(
            maxlen=config.capacity or self.DEFAULT_CAPACITY
        )
        #: Totals, which survive the deque rolling over.
        self.frames = 0
        self.bytes_seen = 0
        self._current: Transaction | None = None
        self._file = None
        if config.file and paths is not None:
            path = paths.output(config.file)
            path.parent.mkdir(parents=True, exist_ok=True)
            self._file = open(path, "w", encoding="utf-8")
            log.info("%s: logging transactions to %s", self.name, path)

    # -- the bus calls these ------------------------------------------------

    def open_frame(self, sys: "System | None" = None, *, kind: str = "spi",
                   address: int | None = None, reading: bool = False) -> None:
        """A chip select went active, or an I2C START was generated."""
        self.close_frame()
        self._current = Transaction(
            kind=kind, started=self._cycles(sys), address=address, reading=reading
        )

    def note_address(self, address: int, reading: bool) -> None:
        """I2C: the address byte, which arrives after the START."""
        if self._current is None:
            self._current = Transaction(kind="i2c")
        self._current.address = address
        self._current.reading = reading

    def note_byte(self, out: int | None, in_: int | None,
                  sys: "System | None" = None, kind: str = "spi") -> None:
        if self._current is None:
            self._current = Transaction(kind=kind, started=self._cycles(sys))
        if out is not None:
            self._current.mosi.append(out & 0xFF)
        if in_ is not None:
            self._current.miso.append(in_ & 0xFF)
        self.bytes_seen += 1

    #: A one-way UART stream is split at this many bytes so a console log
    #: does not become one unreadable transaction.
    MAX_UART_FRAME = 256

    def note_uart(self, byte: int, sending: bool,
                  sys: "System | None" = None) -> None:
        """One byte on a serial line.

        UART has no chip select and no START/STOP, so frames are split where
        the *direction* changes: a run of bytes out, then a run back, which
        is what makes a request/response exchange readable. A long one-way
        stream is also split at `MAX_UART_FRAME`.
        """
        current = self._current
        if (current is not None and current.kind == "uart"
                and current.sending != sending):
            self.close_frame()
            current = None
        elif current is not None and len(current) >= self.MAX_UART_FRAME:
            self.close_frame()
            current = None
        if current is None:
            self._current = current = Transaction(
                kind="uart", started=self._cycles(sys), sending=sending
            )
        if sending:
            current.mosi.append(byte & 0xFF)
        else:
            current.miso.append(byte & 0xFF)
        self.bytes_seen += 1

    def close_frame(self) -> None:
        """Chip select released, or STOP. Empty frames are dropped: firmware
        toggling a chip select without clocking anything is noise."""
        current = self._current
        self._current = None
        if current is None or (not len(current) and current.address is None):
            return
        current.complete = True
        self.transactions.append(current)
        self.frames += 1
        if self._file is not None:
            self._file.write(f"[{current.started}] {current.summary()}\n")

    # -- reading it back ----------------------------------------------------

    def _cycles(self, sys: "System | None") -> int:
        clock = getattr(sys, "clock", None) if sys is not None else None
        return getattr(clock, "cycles", 0) if clock is not None else 0

    def flush(self) -> None:
        """Close any frame still open, so a reader sees everything.

        Needed because a bus with no chip select modelled has nothing to
        close a frame *with* -- the bytes would sit in an open transaction
        and never appear. Peeking mid-transfer therefore splits that
        transfer, which is the right trade: an invisible exchange is worse
        than a split one.
        """
        self.close_frame()

    @property
    def last(self) -> Transaction | None:
        return self.transactions[-1] if self.transactions else None

    def to(self, address: int) -> list[Transaction]:
        """Every recorded I2C transaction addressed to one device."""
        return [t for t in self.transactions if t.address == address]

    def report(self, limit: int = 20) -> list[str]:
        rows = list(self.transactions)[-limit:]
        out = [f"{self.name}: {self.frames} frames, {self.bytes_seen} bytes"]
        out += [f"  [{t.started}] {t.summary()}" for t in rows]
        return out

    def reset(self, sys: "System") -> None:
        """Drop everything captured so far.

        The signature matches ExtDevice.reset because this IS that hook:
        the emulator calls it on every attached device.

        Clearing here is also right on its own terms: a spy that carried
        transactions across a reset would be reporting traffic from a machine
        that no longer exists.
        """
        self.transactions.clear()
        self._current = None
        self.frames = 0
        self.bytes_seen = 0

    def finish(self, sys: "System") -> None:
        self.close_frame()
        if self._file is not None:
            self._file.close()
            self._file = None


def build_bus_spies(configs, paths) -> list[BusSpy]:
    return [BusSpy(entry, paths) for entry in configs]

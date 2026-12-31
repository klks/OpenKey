# SPDX-License-Identifier: GPL-3.0-or-later
"""Small peripherals that mostly exist to stop firmware spinning.

Startup code routinely waits on flash-controller "not busy", regulator
"voltage scaling ready", watchdog "no pending update" and similar bits. None of
them need real behaviour, but all of them will hang a boot if they read back as
zero forever. CRC is the exception: firmware uses it for real checksums, so it
is implemented properly.
"""

from __future__ import annotations

import logging
from datetime import datetime, timedelta
from typing import TYPE_CHECKING

from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Flash(Peripheral):
    """Embedded flash controller. Erase/program operations complete instantly.

    CR's control bits are in different places on the two families and there is
    no overlap to be lazy about: F1 puts STRT at bit 6 and LOCK at bit 7, F4
    at 16 and 31. Using F4's numbering on an F1 part means the erase never
    reports EOP and `FLASH->CR & LOCK` reads clear on a locked controller --
    so firmware that checks before unlocking skips the unlock entirely.
    """

    OFF_ACR = 0x00
    OFF_KEYR = 0x04
    OFF_OPTKEYR = 0x08
    OFF_SR = 0x0C
    OFF_CR = 0x10

    # *** SR's BITS MOVE BETWEEN FAMILIES TOO, AND THIS CLASS USED TO FIX ONLY
    # CR. ***  F1 (RM0008): BSY bit 0, EOP bit 5.  F4 (RM0368 s3.9.5): EOP bit
    # 0, OPERR 1, WRPERR 4, PGAERR 5, PGPERR 6, PGSERR 7, RDERR 8, BSY 16.
    #
    # Using F1's numbering on an F4 part is not a cosmetic mismatch, it INVENTS
    # AN ERROR: bit 5 means "operation complete" on F1 and "programming
    # alignment error" on F4, so every completed erase or program reported a
    # fault, and a driver that checks `FLASH_SR & 0xE0` fails a good write.
    #
    # The BSY mask had the mirror image of the bug: read() cleared bit 0, which
    # is F1's BSY but F4's EOP - so on F4 it suppressed the completion flag it
    # had just set and left BSY (bit 16) permanently clear by accident.

    KEY1 = 0x4567_0123
    KEY2 = 0xCDEF_89AB

    W1C_OFFSETS = frozenset({0x0C})         # SR: EOP and the error flags

    def __init__(self, name, base, size, family: str, svd=None):
        super().__init__(name, base, size, svd)
        self.family = family
        self.cr_strt = 1 << 6 if family == "f1" else 1 << 16
        self.cr_lock = 1 << 7 if family == "f1" else 1 << 31
        self.sr_eop = 1 << 5 if family == "f1" else 1 << 0
        self.sr_bsy = 1 << 0 if family == "f1" else 1 << 16
        self.regs: dict[int, int] = {}
        self.acr = 0
        self.unlocked = False
        self._key_step = 0
        # CR.LOCK is set out of reset.
        self.cr = self.cr_lock

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_ACR:
            return self.acr
        if offset == self.OFF_SR:
            # BSY always clear: operations are instantaneous.  Mask the
            # family's OWN busy bit - masking bit 0 unconditionally erased F4's
            # EOP instead, which is a different bit with the opposite meaning.
            return self.regs.get(self.OFF_SR, 0) & ~self.sr_bsy
        if offset == self.OFF_CR:
            return self.cr
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_ACR:
            if self.family == "f1":
                # PRFTBS (bit 5) reports the state of PRFTBE (bit 4).
                value = (value & ~(1 << 5)) | ((value & (1 << 4)) << 1)
            old_latency = self.acr & 0xF
            self.acr = value
            if (value & 0xF) != old_latency:
                log.debug("flash wait states -> %d", value & 0xF)
            return
        if offset == self.OFF_KEYR:
            if self._key_step == 0 and value == self.KEY1:
                self._key_step = 1
            elif self._key_step == 1 and value == self.KEY2:
                self._key_step = 0
                self.unlocked = True
                self.cr &= ~self.cr_lock
                log.debug("flash unlocked for programming")
            else:
                self._key_step = 0
            return
        if offset == self.OFF_SR:
            self.regs[self.OFF_SR] = self.regs.get(self.OFF_SR, 0) & ~value
            return
        if offset == self.OFF_CR:
            # STRT is write-1-to-start and hardware clears it when the
            # operation ends; ours ends immediately, so it never reads back.
            self.cr = value & ~self.cr_strt
            if value & self.cr_lock:
                self.unlocked = False
            # Starting an operation completes it immediately: set EOP.
            if value & self.cr_strt:
                self.regs[self.OFF_SR] = self.regs.get(self.OFF_SR, 0) | self.sr_eop
            return
        self.regs[offset] = value


class Pwr(Peripheral):
    """Power control. Regulator/voltage-scaling ready bits track their enables."""

    OFF_CR = 0x00
    OFF_CSR = 0x04

    def __init__(self, name, base, size, family: str, svd=None):
        super().__init__(name, base, size, svd)
        self.family = family
        self.cr = 0
        self.csr = 0

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CR:
            return self.cr
        if offset == self.OFF_CSR:
            csr = self.csr
            if self.family != "f1":
                csr |= 1 << 14  # VOSRDY: voltage scaling always settled
                if self.cr & (1 << 16):  # ODEN -> ODRDY
                    csr |= 1 << 16
                if self.cr & (1 << 17):  # ODSWEN -> ODSWRDY
                    csr |= 1 << 17
            return csr
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR:
            self.cr = value
        elif offset == self.OFF_CSR:
            self.csr = value


class Iwdg(Peripheral):
    """Independent watchdog. Never actually bites -- it would just reset a
    firmware we are trying to observe."""

    OFF_KR = 0x00
    OFF_SR = 0x0C

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.kicks = 0

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR:
            return 0  # no register update pending
        return self.regs.get(offset, 0)

    def repeat_write(self, offset: int, value: int, times: int) -> bool:
        if offset != self.OFF_KR or value & 0xFFFF != 0xAAAA:
            return False
        self.kicks += times
        return True

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_KR:
            if value & 0xFFFF == 0xAAAA:
                self.kicks += 1
            elif value & 0xFFFF == 0xCCCC:
                log.debug("IWDG started")
            return
        self.regs[offset] = value


class Wwdg(Peripheral):
    """Window watchdog: accepts configuration, never triggers a reset."""

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        self.regs[offset] = value


class Crc(Peripheral):
    """CRC-32 unit (poly 0x04C11DB7, init 0xFFFFFFFF, no reflection).

    Implemented for real because firmware uses it to checksum data, and a
    wrong result sends execution down an error path.
    """

    OFF_DR = 0x00
    OFF_IDR = 0x04
    OFF_CR = 0x08

    POLY = 0x04C1_1DB7

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.crc = 0xFFFF_FFFF
        self.idr = 0

    def _feed(self, word: int) -> None:
        crc = self.crc ^ (word & 0xFFFF_FFFF)
        for _ in range(32):
            crc = ((crc << 1) ^ self.POLY) & 0xFFFF_FFFF if crc & 0x8000_0000 else (crc << 1) & 0xFFFF_FFFF
        self.crc = crc

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_DR:
            return self.crc
        if offset == self.OFF_IDR:
            return self.idr
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_DR:
            self._feed(value)
        elif offset == self.OFF_IDR:
            self.idr = value & 0xFF
        elif offset == self.OFF_CR:
            if value & 1:
                self.crc = 0xFFFF_FFFF


class Adc(Peripheral):
    """ADC. Conversions complete immediately and return a per-channel level.

    Which channel a conversion reads comes from SQR3's first sequence slot,
    which is what firmware writes for the usual single-channel conversion. That
    matters whenever one ADC serves several nets (on the OpenKey board IN12 is
    the battery and IN11 the LF antenna level).

    Two of the polling loops in `write`/`read` are the hang class this file
    exists to catch: F1 calibration spins on a self-clearing CR2 bit, and
    continuous mode expects EOC back after DR is read.
    """

    OFF_SR = 0x00
    OFF_CR1 = 0x04
    OFF_CR2 = 0x08
    OFF_SQR1 = 0x2C
    OFF_SQR2 = 0x30
    OFF_SQR3 = 0x34
    OFF_DR = 0x4C

    SR_EOC = 1 << 1
    SR_STRT = 1 << 4

    CR1_EOCIE = 1 << 5
    CR1_SCAN = 1 << 8

    CR2_ADON = 1 << 0
    CR2_DMA = 1 << 8
    CR2_CONT = 1 << 1
    #: F1 only, and both self-clearing -- see `write`.
    CR2_CAL = 1 << 2
    CR2_RSTCAL = 1 << 3
    #: SWSTART is bit 22 on F1 and bit 30 on F4.
    CR2_SWSTART = (1 << 22) | (1 << 30)

    def __init__(self, name, base, size, svd=None, value: int = 0x800,
                 channels: dict[int, int] | None = None, family: str = "f4",
                 nvic=None, irq: int | None = None):
        super().__init__(name, base, size, svd)
        self.family = family
        self.regs: dict[int, int] = {}
        #: Reading for any channel without an explicit entry.
        self.value = value
        self.channels = dict(channels or {})
        self.sr = 0
        self.conversions = 0
        self.running = False
        #: Position in the regular sequence the next DR read reports.
        self.seq_pos = 0
        self.nvic = nvic
        self.irq = irq
        if nvic is not None and irq is not None:
            nvic.add_level_source(EXC_IRQ0 + irq, lambda sys: self._irq_line())

    def _irq_line(self) -> bool:
        return bool(self.regs.get(self.OFF_CR1, 0) & self.CR1_EOCIE and self.sr & self.SR_EOC)

    def _update_irq(self) -> None:
        if self.irq is not None and self.nvic is not None and self._irq_line():
            self.nvic.pend(EXC_IRQ0 + self.irq)

    def sequence(self) -> list[int]:
        """The regular sequence: SQR1.L+1 entries of 5 bits, SQ1 in SQR3's
        low bits, SQ7 in SQR2's, SQ13 in SQR1's."""
        sqr1 = self.regs.get(self.OFF_SQR1, 0)
        length = ((sqr1 >> 20) & 0xF) + 1
        slots = []
        for reg in (self.OFF_SQR3, self.OFF_SQR2, self.OFF_SQR1):
            word = self.regs.get(reg, 0)
            slots += [(word >> (5 * k)) & 0x1F for k in range(6 if reg != self.OFF_SQR1 else 4)]
        return slots[:length]

    @property
    def channel(self) -> int:
        """The channel the next conversion result belongs to. SQ1 unless
        scan mode is walking a longer sequence."""
        seq = self.sequence()
        if not self.regs.get(self.OFF_CR1, 0) & self.CR1_SCAN:
            return seq[0]
        return seq[self.seq_pos % len(seq)]

    def reading(self) -> int:
        return self.channels.get(self.channel, self.value) & 0xFFF

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_SR:
            return self.sr
        if offset == self.OFF_DR:
            self.conversions += 1
            value = self.reading()
            # Scan mode: each DR read is the next entry of the sequence -- a
            # multi-channel scan by DMA used to get SQ1's reading N times.
            if self.regs.get(self.OFF_CR1, 0) & self.CR1_SCAN:
                self.seq_pos = (self.seq_pos + 1) % len(self.sequence())
            # Reading DR clears EOC -- but in continuous mode the block has
            # already started the next conversion, so it sets straight back.
            # Clearing it unconditionally hangs `while (!(SR & EOC));` on the
            # second sample of every continuous-mode driver.
            if not (self.running and self.regs.get(self.OFF_CR2, 0) & self.CR2_CONT):
                self.sr &= ~self.SR_EOC
            return value
        return self.regs.get(offset, 0)

    def dma_request(self, sys: "System", offset: int, to_peripheral: bool) -> bool:
        if offset != self.OFF_DR:
            return True
        return bool(self.regs.get(self.OFF_CR2, 0) & self.CR2_DMA)

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_DR:
            return self.reading()           # without counting or clearing EOC
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_SR:
            self.sr &= value
            return
        if offset == self.OFF_CR2:
            old = self.regs.get(offset, 0)
            start = bool(value & self.CR2_SWSTART)
            if self.family == "f1":
                # F1 calibration: `CR2 |= RSTCAL; while (CR2 & RSTCAL);` and
                # the same for CAL. Hardware clears both when the operation
                # finishes -- ours finishes immediately, so they read back
                # clear. Storing them is an unconditional hang, and every F1
                # driver calibrates before its first conversion.
                # Writing ADON while it is already set starts a conversion;
                # the first write only powers the block up. The reference
                # manual's condition is that no *other* bit changed in the
                # same write -- tested against the value as written, since
                # that is what keeps a calibration request from triggering
                # one as well.
                if (value & old & self.CR2_ADON) and (value & ~self.CR2_ADON) == (
                    old & ~self.CR2_ADON
                ):
                    start = True
                value &= ~(self.CR2_CAL | self.CR2_RSTCAL)
            self.regs[offset] = value
            if value & self.CR2_ADON and start:
                self.running = True
                self.seq_pos = 0
                self.sr |= self.SR_EOC | self.SR_STRT
                self._update_irq()
            elif not value & self.CR2_ADON:
                self.running = False
            if value & self.CR2_DMA:
                sys.machine.dma_kick(sys)
            return
        self.regs[offset] = value
        if offset == self.OFF_CR1:
            self._update_irq()      # EOCIE set with EOC already up


class RtcF1(Peripheral):
    """F1 RTC: a 32-bit second counter that advances with the virtual clock.

    Firmware uses this two ways, and only one of them survives a frozen
    counter. Reading the time works either way; *waiting* for it --

        uint32_t t0 = RTC_GetCounter();
        while (RTC_GetCounter() - t0 < 2) { }

    -- is the same hang class as a status flag that never sets, and it is how
    RTC-based timeouts and "hold the button for two seconds" are written.

    One count is one second of virtual time, taken from the instruction clock
    and the nominal `hclk` rather than from PRL. Firmware programs PRL for a
    1 Hz tick off a 32.768 kHz crystal essentially always, and honouring it
    would mean modelling a crystal that does not exist here. This is the same
    trade `Dwt` makes, for the same reason.

    Reading CNTH and CNTL as a pair is coherent in practice without a shadow
    register: the virtual clock only advances at chunk boundaries, so both
    halves of one firmware read almost always see the same second.
    """

    backup_domain = True    # kept over a system reset

    OFF_CRH = 0x00
    OFF_CRL = 0x04
    OFF_PRLH = 0x08
    OFF_PRLL = 0x0C
    OFF_DIVH = 0x10
    OFF_DIVL = 0x14
    OFF_CNTH = 0x18
    OFF_CNTL = 0x1C

    CRL_RSF = 1 << 3
    CRL_RTOFF = 1 << 5

    def __init__(self, name, base, size, svd=None, hclk: int = 72_000_000):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.hclk = max(hclk, 1)
        #: Counter value as last written, and the clock reading it was written
        #: at. The register is the sum of the two.
        self.counter = 0
        self._mark = 0
        self.crl = self.CRL_RTOFF | self.CRL_RSF

    def _elapsed(self, sys: "System") -> int:
        clock = getattr(sys, "clock", None)
        cycles = clock.cycles if clock is not None else 0
        return max(cycles - self._mark, 0) // self.hclk

    def now(self, sys: "System") -> int:
        return (self.counter + self._elapsed(sys)) & 0xFFFF_FFFF

    def _rebase(self, sys: "System", counter: int) -> None:
        clock = getattr(sys, "clock", None)
        self.counter = counter & 0xFFFF_FFFF
        self._mark = clock.cycles if clock is not None else 0

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CRL:
            # RTOFF (no write in progress) and RSF (registers synchronised)
            # must both read set or firmware waits forever.
            return self.crl | self.CRL_RTOFF | self.CRL_RSF
        if offset == self.OFF_CNTH:
            return (self.now(sys) >> 16) & 0xFFFF
        if offset == self.OFF_CNTL:
            return self.now(sys) & 0xFFFF
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CRL:
            self.crl = value
        elif offset == self.OFF_CNTH:
            self._rebase(sys, (self.now(sys) & 0xFFFF) | ((value & 0xFFFF) << 16))
        elif offset == self.OFF_CNTL:
            self._rebase(sys, (self.now(sys) & 0xFFFF_0000) | (value & 0xFFFF))
        else:
            self.regs[offset] = value


class RtcF4(Peripheral):
    """F4 RTC: a BCD calendar that runs, and the INITF/RSF handshake.

    The calendar advances with the virtual clock, one count per second of
    virtual time, for the reason spelled out in `RtcF1`: firmware that waits
    for the time to change hangs against a frozen clock, and a UI that shows
    it looks broken. `datetime` does the calendar arithmetic, so month lengths
    and leap years come out right rather than approximately right.

    Reading TR latches the pair, which is what the shadow registers do on
    hardware -- firmware reads TR then DR and must not be handed 23:59:59 on
    one day and the next day's date.
    """

    backup_domain = True    # kept over a system reset

    OFF_TR = 0x00
    OFF_DR = 0x04
    OFF_CR = 0x08
    OFF_ISR = 0x0C
    OFF_WPR = 0x24

    ISR_ALRAWF = 1 << 0
    ISR_INITS = 1 << 4
    ISR_RSF = 1 << 5
    ISR_INITF = 1 << 6
    ISR_INIT = 1 << 7

    EPOCH = datetime(2000, 1, 1)

    def __init__(self, name, base, size, svd=None, hclk: int = 72_000_000):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.hclk = max(hclk, 1)
        self.isr = 0
        #: Calendar as last set and the clock reading it was set at, both
        #: plain integers so the generic snapshot walk carries them -- a
        #: `datetime` attribute would be skipped and silently lost.
        self.epoch_seconds = 0              # calendar, seconds since EPOCH
        self._mark = 0
        self._latched: int | None = None    # seconds since EPOCH

    def _cycles(self, sys: "System") -> int:
        clock = getattr(sys, "clock", None)
        return clock.cycles if clock is not None else 0

    def seconds(self, sys: "System") -> int:
        return self.epoch_seconds + max(self._cycles(sys) - self._mark, 0) // self.hclk

    def now(self, sys: "System") -> datetime:
        return self.EPOCH + timedelta(seconds=self.seconds(sys))

    @staticmethod
    def _bcd(value: int) -> int:
        return ((value // 10) << 4) | (value % 10)

    @staticmethod
    def _from_bcd(value: int) -> int:
        return (value >> 4) * 10 + (value & 0xF)

    def _tr(self, when: datetime) -> int:
        return (
            (self._bcd(when.hour) << 16)
            | (self._bcd(when.minute) << 8)
            | self._bcd(when.second)
        )

    def _dr(self, when: datetime) -> int:
        # WDU is 1..7 for Monday..Sunday, which is isoweekday exactly.
        return (
            (self._bcd(when.year % 100) << 16)
            | (when.isoweekday() << 13)
            | (self._bcd(when.month) << 8)
            | self._bcd(when.day)
        )

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_ISR:
            # INITF follows INIT; RSF and ALRAWF always ready.
            value = self.isr | self.ISR_RSF | self.ISR_ALRAWF
            if self.isr & self.ISR_INIT:
                value |= self.ISR_INITF
            return value
        if offset == self.OFF_TR:
            self._latched = self.seconds(sys)
            return self._tr(self.EPOCH + timedelta(seconds=self._latched))
        if offset == self.OFF_DR:
            seconds = self.seconds(sys) if self._latched is None else self._latched
            self._latched = None
            return self._dr(self.EPOCH + timedelta(seconds=seconds))
        return self.regs.get(offset, 0)

    def peek(self, sys: "System", offset: int) -> int:
        # TR latches and DR releases the latch; a debugger looking must do
        # neither, or it can hand the firmware a stale date.
        if offset == self.OFF_TR:
            return self._tr(self.now(sys))
        if offset == self.OFF_DR:
            seconds = self.seconds(sys) if self._latched is None else self._latched
            return self._dr(self.EPOCH + timedelta(seconds=seconds))
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_ISR:
            self.isr = value
            return
        if offset in (self.OFF_TR, self.OFF_DR):
            # Firmware sets the calendar in two writes while INIT is held, so
            # each one re-bases against whatever the other already holds.
            when = self.now(sys)
            try:
                if offset == self.OFF_TR:
                    when = when.replace(
                        hour=self._from_bcd((value >> 16) & 0x3F),
                        minute=self._from_bcd((value >> 8) & 0x7F),
                        second=self._from_bcd(value & 0x7F),
                    )
                else:
                    when = when.replace(
                        year=2000 + self._from_bcd((value >> 16) & 0xFF),
                        month=self._from_bcd((value >> 8) & 0x1F),
                        day=self._from_bcd(value & 0x3F),
                    )
            except ValueError:
                # A nonsense BCD field is the firmware's business, not a
                # reason to take the emulator down.
                log.warning("%s: ignoring invalid calendar write 0x%08x", self.name, value)
                return
            self.epoch_seconds = int((when - self.EPOCH).total_seconds())
            self._mark = self._cycles(sys)
            self._latched = None
            return
        self.regs[offset] = value


class Rng(Peripheral):
    """Hardware RNG. Deterministic, so a run is reproducible.

    ``while (!(RNG->SR & DRDY));`` is the standard way to fetch a number, and
    against storage DRDY never sets. DRDY tracks CR.RNGEN here rather than
    reading set unconditionally: every driver enables the block before polling,
    and pretending an disabled peripheral is ready hides a real firmware bug.

    The stream comes from a seeded PRNG, not :mod:`os.urandom`, because a
    reverse-engineering session wants the same nonce twice in a row. Reseed
    from Python with ``target.peripheral("RNG").seed(1234)``.
    """

    OFF_CR = 0x00
    OFF_SR = 0x04
    OFF_DR = 0x08

    CR_RNGEN = 1 << 2
    SR_DRDY = 1 << 0

    #: Arbitrary but fixed, so two runs of the same firmware agree.
    DEFAULT_SEED = 0xDEAD_BEEF

    def __init__(self, name, base, size, svd=None, seed: int = DEFAULT_SEED):
        super().__init__(name, base, size, svd)
        self.cr = 0
        self.drawn = 0
        self._seed = seed
        self.seed(seed)

    def seed(self, value: int) -> None:
        import random

        self._seed = value
        self._random = random.Random(value)

    def reset(self, sys: "System") -> None:
        self.seed(self._seed)
        self.drawn = 0

    def snapshot_state(self) -> dict:
        """The generator's position as well as the registers. The generic
        walk skipped `_random` (not plain data), so a restored board drew a
        different sequence from the one it was saved in the middle of."""
        return {"cr": self.cr, "drawn": self.drawn, "seed": self._seed,
                "random": self._random.getstate()}

    def restore_state(self, data: dict) -> None:
        self.cr = data.get("cr", self.cr)
        self.drawn = data.get("drawn", self.drawn)
        self.seed(data.get("seed", self._seed))
        state = data.get("random")
        if state is not None:
            # (version, 625 ints, gauss) -- pickled as it came, tuples intact.
            version, internal, gauss = state
            self._random.setstate((version, tuple(internal), gauss))

    @property
    def enabled(self) -> bool:
        return bool(self.cr & self.CR_RNGEN)

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CR:
            return self.cr
        if offset == self.OFF_SR:
            return self.SR_DRDY if self.enabled else 0
        if offset == self.OFF_DR:
            if not self.enabled:
                return 0
            self.drawn += 1
            return self._random.getrandbits(32)
        return 0

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_DR:
            if not self.enabled:
                return 0
            # The next number, without drawing it.
            state = self._random.getstate()
            value = self._random.getrandbits(32)
            self._random.setstate(state)
            return value
        return self.read(sys, offset)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR:
            was = self.enabled
            self.cr = value
            if self.enabled and not was:
                log.debug("%s enabled (seed 0x%08x)", self.name, self._seed)


class Can(Peripheral):
    """bxCAN, as far as the initialisation handshake.

    Every driver opens and closes the same way::

        CAN->MCR |= INRQ;  while (!(CAN->MSR & INAK));   /* enter init  */
        ...configure BTR and the filters...
        CAN->MCR &= ~INRQ; while (CAN->MSR & INAK);      /* leave init  */

    MSR's reset value has SLAK set and INAK clear, so against plain storage the
    *first* of those loops never ends -- a guaranteed hang for any firmware
    that touches CAN at all. INAK and SLAK track their request bits here, which
    is all the handshake needs.

    Transmission is acknowledged but goes nowhere: the three mailboxes always
    read empty and a transmit request completes immediately. Reception is left
    alone -- an empty FIFO is the truth, and firmware blocking on one is
    waiting for traffic no one is sending rather than hitting a modelling bug.
    """

    OFF_MCR = 0x00
    OFF_MSR = 0x04
    OFF_TSR = 0x08
    OFF_RF0R = 0x0C
    OFF_RF1R = 0x10
    OFF_IER = 0x14
    OFF_ESR = 0x18
    OFF_BTR = 0x1C
    #: Transmit mailboxes: TIxR, TDTxR, TDLxR, TDHxR every 0x10 from here.
    OFF_TX_BASE = 0x180
    OFF_TX_END = 0x1B0

    MCR_INRQ = 1 << 0
    MCR_SLEEP = 1 << 1
    MCR_RESET = 1 << 15

    MSR_INAK = 1 << 0
    MSR_SLAK = 1 << 1

    TIR_TXRQ = 1 << 0
    #: TME0..TME2 -- all three transmit mailboxes are always free.
    TSR_MAILBOXES_EMPTY = (1 << 26) | (1 << 27) | (1 << 28)

    MCR_RESET_VALUE = 0x0001_0002       # SLEEP | DBF

    #: TSR's per-mailbox flags are write-1-to-clear.
    W1C_OFFSETS = frozenset({0x08})

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.mcr = self.MCR_RESET_VALUE
        self.tsr = 0
        self.transmitted = 0

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_MCR:
            return self.mcr
        if offset == self.OFF_MSR:
            value = 0
            if self.mcr & self.MCR_INRQ:
                value |= self.MSR_INAK
            if self.mcr & self.MCR_SLEEP:
                value |= self.MSR_SLAK
            return value
        if offset == self.OFF_TSR:
            return self.tsr | self.TSR_MAILBOXES_EMPTY
        if offset in (self.OFF_RF0R, self.OFF_RF1R):
            return 0        # no messages pending
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_MCR:
            if value & self.MCR_RESET:
                # Software reset returns to the reset state, which is Sleep.
                self.mcr = self.MCR_RESET_VALUE
                self.tsr = 0
                return
            was_init = bool(self.mcr & self.MCR_INRQ)
            self.mcr = value
            if bool(value & self.MCR_INRQ) != was_init:
                log.debug(
                    "%s %s initialisation mode", self.name,
                    "entered" if value & self.MCR_INRQ else "left",
                )
            return
        if offset == self.OFF_TSR:
            self.tsr &= ~value      # RQCP/TXOK/ALST/TERR are write-1-to-clear
            return
        if self.OFF_TX_BASE <= offset < self.OFF_TX_END:
            mailbox = (offset - self.OFF_TX_BASE) // 0x10
            if (offset - self.OFF_TX_BASE) % 0x10 == 0 and value & self.TIR_TXRQ:
                # Request complete, transmission OK -- RQCPn and TXOKn.
                self.tsr |= (1 << (mailbox * 8)) | (1 << (mailbox * 8 + 1))
                self.transmitted += 1
                self.regs[offset] = value & ~self.TIR_TXRQ
                return
        self.regs[offset] = value


class Sdio(Peripheral):
    """SD/MMC host with no card in the slot.

    There is no SD card model, so the honest answer to every command that
    expects a response is a timeout -- which is exactly what firmware sees on
    hardware with an empty slot, and which every driver handles by reporting
    "no card" and moving on. Reading zero from STA instead would hang the
    driver in its wait-for-response loop, which looks like an emulator bug
    rather than an empty slot.
    """

    OFF_POWER = 0x00
    OFF_CMD = 0x0C
    OFF_RESPCMD = 0x10
    OFF_STA = 0x34
    OFF_ICR = 0x38

    CMD_CPSMEN = 1 << 10
    CMD_WAITRESP = 3 << 6

    STA_CTIMEOUT = 1 << 2
    STA_CMDREND = 1 << 6
    STA_CMDSENT = 1 << 7

    def __init__(self, name, base, size, svd=None):
        super().__init__(name, base, size, svd)
        self.regs: dict[int, int] = {}
        self.sta = 0
        self.commands = 0

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_STA:
            return self.sta
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_STA:
            return                      # STA is read-only; ICR clears it
        if offset == self.OFF_ICR:
            self.sta &= ~value
            return
        if offset == self.OFF_CMD:
            self.regs[offset] = value
            if value & self.CMD_CPSMEN:
                self.commands += 1
                if value & self.CMD_WAITRESP:
                    self.sta |= self.STA_CTIMEOUT    # nobody answered
                else:
                    self.sta |= self.STA_CMDSENT
            return
        self.regs[offset] = value


class DbgMcu(Peripheral):
    """Debug MCU: mainly the device/revision ID firmware reads to identify itself."""

    def __init__(self, name, base, size, idcode: int, svd=None):
        super().__init__(name, base, size, svd)
        self.idcode = idcode
        self.regs: dict[int, int] = {}

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == 0x00:
            return self.idcode
        return self.regs.get(offset, 0)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        self.regs[offset] = value


# --------------------------------------------------------------------------
# Factories
# --------------------------------------------------------------------------


def build_misc(ctx) -> Peripheral | None:
    name = ctx.name
    if name == "FLASH":
        return Flash(name, ctx.base, max(ctx.size, 0x20), ctx.family, ctx.svd)
    if name == "PWR":
        return Pwr(name, ctx.base, max(ctx.size, 0x10), ctx.family, ctx.svd)
    if name == "IWDG":
        return Iwdg(name, ctx.base, max(ctx.size, 0x10), ctx.svd)
    if name == "WWDG":
        return Wwdg(name, ctx.base, max(ctx.size, 0x10), ctx.svd)
    if name == "CRC":
        return Crc(name, ctx.base, max(ctx.size, 0x0C), ctx.svd)
    if name.startswith("ADC") and name[3:].isdigit():
        entry = next(
            (a for a in ctx.config.peripherals.adc if a.peripheral == name), None
        )
        return Adc(
            name, ctx.base, max(ctx.size, 0x50), ctx.svd,
            value=entry.default if entry else 0x800,
            channels=entry.channels if entry else None,
            family=ctx.family,
            nvic=ctx.machine.nvic,
            irq=first_irq(ctx.svd),
        )
    if name == "RTC":
        hclk = ctx.machine.hclk
        if ctx.family == "f1":
            return RtcF1(name, ctx.base, max(ctx.size, 0x2C), ctx.svd, hclk=hclk)
        return RtcF4(name, ctx.base, max(ctx.size, 0x9C), ctx.svd, hclk=hclk)
    if name in ("DBGMCU", "DBG"):
        return DbgMcu(name, ctx.base, max(ctx.size, 0x10), ctx.machine.idcode, ctx.svd)
    if name == "RNG":
        return Rng(name, ctx.base, max(ctx.size, 0x0C), ctx.svd)
    if name.startswith("CAN") and name[3:].isdigit():
        return Can(name, ctx.base, max(ctx.size, 0x400), ctx.svd)
    if name == "SDIO":
        return Sdio(name, ctx.base, max(ctx.size, 0x40), ctx.svd)
    # HASH and CRYP live in .crypto, which build_crypto handles.
    return None

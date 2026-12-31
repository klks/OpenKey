# SPDX-License-Identifier: GPL-3.0-or-later
"""DMA controllers.

F1 has 7 *channels* per controller with a flat register block; F4 has 8
*streams* with a different layout, wider config and a FIFO. Both share one
transfer engine.

How a transfer is paced is the part worth knowing:

* **Memory-to-memory, and memory-to-peripheral** run the moment the channel
  is enabled *and the peripheral is requesting DMA* (USART CR3.DMAT, SPI
  CR2.TXDMAEN, ...). Transmitting instantly is a deliberate simplification:
  firmware either polls the TC flag or waits for its interrupt, and cannot
  observe the transfer being in progress.
* **Peripheral-to-memory** moves only what the peripheral actually has. A
  UART receive by DMA used to complete the instant it was enabled, with the
  buffer zero-filled -- `HAL_UART_Receive_DMA` "received" nothing, and bytes
  that arrived later went nowhere. Such a channel stays *armed*: it takes each
  byte as it arrives (the peripheral kicks the controller, and every pump
  re-services it), sets HTIF half-way, and in circular mode wraps and keeps
  going, which is what ping-pong ADC and ReceiveToIdle UART buffers rely on.

Each item is a register access of PSIZE width, through the bus -- so 16-bit
ADC samples, a word to GPIO BSRR and a halfword to a timer's CCR arrive as
what they are. It used to be one *byte* access per byte at the same offset,
which returned 0 for a 16-bit ADC read and set a pin that a BSRR word meant
to reset.
"""

from __future__ import annotations

import logging
import re
from typing import TYPE_CHECKING

from .base import Peripheral
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

#: Encoded transfer sizes -> bytes.
SIZE_BYTES = {0: 1, 1: 2, 2: 4, 3: 4}

P2M, M2P, M2M = "periph->mem", "mem->periph", "mem->mem"


class DmaBase(Peripheral):
    """Shared transfer engine. Subclasses describe their register layout."""

    #: Ticked so armed (peripheral-paced) channels are re-serviced every pump;
    #: `tick` returns at once when nothing is armed.
    needs_tick = True
    UNIT_NAME = "channel"

    def __init__(self, name, base, size, nvic, irqs: list[int | None], svd=None, units: int = 8):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        self.irqs = irqs
        self.transfers = 0
        #: Units (channel/stream indices) enabled but waiting on a peripheral.
        self.armed: list[int] = []
        #: The count each unit was enabled with, for HT and circular reload.
        self.initial = [0] * units
        self._servicing = False
        self._rekick = False

    # -- what subclasses provide -------------------------------------------

    def _config(self, i: int) -> dict:          # pragma: no cover - abstract
        raise NotImplementedError

    def _remaining(self, i: int) -> int:        # pragma: no cover - abstract
        raise NotImplementedError

    def _set_remaining(self, i: int, n: int) -> None:   # pragma: no cover
        raise NotImplementedError

    def _raise(self, i: int, half: bool, complete: bool) -> None:  # pragma: no cover
        raise NotImplementedError

    def _disable(self, i: int) -> None:          # pragma: no cover - abstract
        raise NotImplementedError

    # -- arming and servicing ------------------------------------------------

    def _enable(self, sys: "System", i: int) -> None:
        self.initial[i] = self._remaining(i)
        if i not in self.armed:
            self.armed.append(i)
        self.service(sys)

    def tick(self, sys: "System", cycles: int) -> None:
        if self.armed:
            self.service(sys)

    def service(self, sys: "System") -> None:
        """Move whatever every armed unit can move now."""
        if self._servicing:
            # A peripheral kicked us from inside a transfer -- SPI's transmit
            # stream clocking bytes in for its receive stream. Go round again
            # once this pass is done, rather than recursing.
            self._rekick = True
            return
        self._servicing = True
        try:
            for _ in range(8):
                self._rekick = False
                for i in list(self.armed):
                    if not self._service_unit(sys, i) and i in self.armed:
                        self.armed.remove(i)
                if not self._rekick:
                    break
        finally:
            self._servicing = False

    def _service_unit(self, sys: "System", i: int) -> bool:
        """Run what unit `i` can; True while it should stay armed."""
        cfg = self._config(i)
        if not cfg["enabled"]:
            return False
        remaining = self._remaining(i)
        total = self.initial[i] or remaining
        if remaining == 0:
            return False

        target = None
        if cfg["direction"] != M2M:
            target = sys.peripherals.find(cfg["paddr"])
            if target is not None and not target.dma_request(
                    sys, cfg["paddr"] - target.base, cfg["direction"] == M2P):
                return True     # enabled, but the peripheral is not asking yet

        n = remaining
        if cfg["direction"] == P2M and target is not None:
            available = target.dma_available(sys, cfg["paddr"] - target.base)
            if available is not None:
                n = min(n, available)
        if n <= 0:
            return True

        done = total - remaining
        if not self._move(sys, i, cfg, target, done, n):
            return False                # transfer error: channel disabled
        remaining -= n
        half = done < total / 2 <= done + n
        complete = remaining == 0
        if complete and cfg["circular"]:
            remaining = total
        self._set_remaining(i, remaining)
        if complete and not cfg["circular"]:
            self._disable(i)
        self._raise(i, half, complete)
        if complete and not cfg["circular"]:
            return False
        # Circular transfers stay armed only where a peripheral paces them.
        # One with nothing pacing it (memory -> timer CCR, say) would refill
        # its whole buffer every pump; it ran once, as it always has.
        return target is not None and target.dma_available(
            sys, cfg["paddr"] - target.base) is not None

    def _move(self, sys: "System", i: int, cfg: dict, target, start: int, n: int) -> bool:
        """Items [start, start+n) of the transfer. False on a transfer error."""
        uc = sys.uc
        psize, msize = cfg["psize"], cfg["msize"]
        direction = cfg["direction"]
        self.transfers += 1
        log.debug("%s %s%d: %s %d item(s) from #%d (P%dB M%dB)", self.name,
                  self.UNIT_NAME, i, direction, n, start, psize, msize)

        def paddr(k: int) -> int:
            return cfg["paddr"] + (k * psize if cfg["pinc"] else 0)

        def maddr(k: int) -> int:
            return cfg["maddr"] + (k * msize if cfg["minc"] else 0)

        if direction == M2M:
            # The "peripheral" side is memory too. F1 MEM2MEM with DIR=1
            # reads from CMAR, and F4 mem->mem always reads from PAR.
            src_is_mem = cfg["m2m_from_memory"]
            for k in range(start, start + n):
                if src_is_mem:
                    data = bytes(uc.mem_read(maddr(k), msize))
                    uc.mem_write(paddr(k), _resize(data, psize))
                else:
                    data = bytes(uc.mem_read(paddr(k), psize))
                    uc.mem_write(maddr(k), _resize(data, msize))
            return True

        if target is None:
            # A bus error, as far as the controller is concerned: TEIF, and
            # the channel is disabled (RM0008 13.3.8, RM0090 10.3.16).
            log.warning("%s: DMA %s 0x%08x has no peripheral behind it",
                        self.name, "to" if direction == M2P else "from", cfg["paddr"])
            self._error(i)
            return False

        if direction == M2P:
            items = [int.from_bytes(_resize(bytes(uc.mem_read(maddr(k), msize)), psize),
                                    "little") for k in range(start, start + n)]
            if cfg["pinc"]:
                for k, value in zip(range(start, start + n), items):
                    target.write_dma(sys, paddr(k) - target.base, [value], psize)
            else:
                target.write_dma(sys, cfg["paddr"] - target.base, items, psize)
        else:
            if cfg["pinc"]:
                items = []
                for k in range(start, start + n):
                    items += target.read_dma(sys, paddr(k) - target.base, 1, psize)
            else:
                items = target.read_dma(sys, cfg["paddr"] - target.base, n, psize)
            for k, value in zip(range(start, start + n), items):
                raw = (value & 0xFFFF_FFFF).to_bytes(4, "little")[:psize]
                uc.mem_write(maddr(k), _resize(raw, msize))
        return True

    def _error(self, i: int) -> None:               # pragma: no cover - abstract
        raise NotImplementedError

    def _pend(self, index: int) -> None:
        if index < len(self.irqs):
            irq = self.irqs[index]
            if irq is not None:
                self.nvic.pend(EXC_IRQ0 + irq)


def _resize(data: bytes, size: int) -> bytes:
    """PSIZE/MSIZE packing: a narrower destination takes the low bytes, a
    wider one is zero-extended (RM0008 table "Programmable data width")."""
    if len(data) >= size:
        return data[:size]
    return data + bytes(size - len(data))


class DmaF1(DmaBase):
    """STM32F1 DMA: 7 channels, CCR/CNDTR/CPAR/CMAR every 0x14 bytes."""

    OFF_ISR = 0x00
    OFF_IFCR = 0x04
    CHANNEL_BASE = 0x08
    CHANNEL_STRIDE = 0x14
    NUM_CHANNELS = 7

    UNIT_NAME = "channel"

    CCR_EN = 1 << 0
    CCR_TCIE = 1 << 1
    CCR_HTIE = 1 << 2
    CCR_TEIE = 1 << 3
    CCR_DIR = 1 << 4
    CCR_CIRC = 1 << 5
    CCR_PINC = 1 << 6
    CCR_MINC = 1 << 7
    CCR_MEM2MEM = 1 << 14

    #: Per-channel ISR/IFCR nibble: GIF, TCIF, HTIF, TEIF.
    GIF, TCIF, HTIF, TEIF = 1, 2, 4, 8

    def __init__(self, name, base, size, nvic, irqs, svd=None):
        super().__init__(name, base, size, nvic, irqs, svd, units=self.NUM_CHANNELS)
        self.ccr = [0] * self.NUM_CHANNELS
        self.cndtr = [0] * self.NUM_CHANNELS
        self.cpar = [0] * self.NUM_CHANNELS
        self.cmar = [0] * self.NUM_CHANNELS
        self.isr = 0

    def _channel_of(self, offset: int) -> tuple[int, int] | None:
        if offset < self.CHANNEL_BASE:
            return None
        rel = offset - self.CHANNEL_BASE
        ch, within = divmod(rel, self.CHANNEL_STRIDE)
        if ch >= self.NUM_CHANNELS or within >= 0x10:
            return None
        return ch, within

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_ISR:
            return self.isr
        if offset == self.OFF_IFCR:
            return 0
        loc = self._channel_of(offset)
        if loc is None:
            return 0
        ch, within = loc
        return [self.ccr[ch], self.cndtr[ch], self.cpar[ch], self.cmar[ch]][within // 4]

    W1C_OFFSETS = frozenset({OFF_IFCR})

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_IFCR:
            # CGIFx clears ALL FOUR of that channel's flags, not just GIF --
            # HAL's abort path writes it alone and expects TCIF gone too.
            for ch in range(self.NUM_CHANNELS):
                if value & (self.GIF << (4 * ch)):
                    value |= 0xF << (4 * ch)
            self.isr &= ~value
            return
        if offset == self.OFF_ISR:
            return
        loc = self._channel_of(offset)
        if loc is None:
            return
        ch, within = loc
        if within == 0x00:
            # Only a 0 -> 1 edge of EN starts a transfer. A read-modify-write
            # of CCR on a running circular channel used to restart it.
            was_enabled = bool(self.ccr[ch] & self.CCR_EN)
            self.ccr[ch] = value
            if value & self.CCR_EN and not was_enabled:
                self._enable(sys, ch)
            elif not value & self.CCR_EN and ch in self.armed:
                self.armed.remove(ch)
        elif within == 0x04:
            self.cndtr[ch] = value & 0xFFFF
        elif within == 0x08:
            self.cpar[ch] = value
        elif within == 0x0C:
            self.cmar[ch] = value

    def _config(self, ch: int) -> dict:
        ccr = self.ccr[ch]
        if ccr & self.CCR_MEM2MEM:
            direction = M2M
        else:
            direction = M2P if ccr & self.CCR_DIR else P2M
        return {
            "enabled": bool(ccr & self.CCR_EN),
            "direction": direction,
            "m2m_from_memory": bool(ccr & self.CCR_DIR),
            "paddr": self.cpar[ch],
            "maddr": self.cmar[ch],
            "psize": SIZE_BYTES[(ccr >> 8) & 3],
            "msize": SIZE_BYTES[(ccr >> 10) & 3],
            "pinc": bool(ccr & self.CCR_PINC),
            "minc": bool(ccr & self.CCR_MINC),
            "circular": bool(ccr & self.CCR_CIRC) and not ccr & self.CCR_MEM2MEM,
        }

    def _remaining(self, ch: int) -> int:
        return self.cndtr[ch]

    def _set_remaining(self, ch: int, n: int) -> None:
        self.cndtr[ch] = n

    def _disable(self, ch: int) -> None:
        self.ccr[ch] &= ~self.CCR_EN

    def _error(self, ch: int) -> None:
        self.ccr[ch] &= ~self.CCR_EN
        self.isr |= (self.TEIF | self.GIF) << (4 * ch)
        if self.ccr[ch] & self.CCR_TEIE:
            self._pend(ch)

    def _raise(self, ch: int, half: bool, complete: bool) -> None:
        flags = (self.HTIF if half else 0) | (self.TCIF if complete else 0)
        if not flags:
            return
        self.isr |= (flags | self.GIF) << (4 * ch)
        ccr = self.ccr[ch]
        if (half and ccr & self.CCR_HTIE) or (complete and ccr & self.CCR_TCIE):
            self._pend(ch)


class DmaF4(DmaBase):
    """STM32F4 DMA: 8 streams of CR/NDTR/PAR/M0AR/M1AR/FCR every 0x18 bytes."""

    OFF_LISR = 0x00
    OFF_HISR = 0x04
    OFF_LIFCR = 0x08
    OFF_HIFCR = 0x0C
    STREAM_BASE = 0x10
    STREAM_STRIDE = 0x18
    NUM_STREAMS = 8

    UNIT_NAME = "stream"

    CR_EN = 1 << 0
    CR_HTIE = 1 << 3
    CR_TCIE = 1 << 4
    CR_CIRC = 1 << 8
    CR_PINC = 1 << 9
    CR_MINC = 1 << 10
    CR_DBM = 1 << 18
    CR_CT = 1 << 19

    #: Bit position of each stream's flag group within LISR/HISR.
    FLAG_SHIFT = (0, 6, 16, 22)
    HTIF = 1 << 4
    TCIF = 1 << 5

    W1C_OFFSETS = frozenset({OFF_LIFCR, OFF_HIFCR})

    def __init__(self, name, base, size, nvic, irqs, svd=None):
        super().__init__(name, base, size, nvic, irqs, svd, units=self.NUM_STREAMS)
        self.cr = [0] * self.NUM_STREAMS
        self.ndtr = [0] * self.NUM_STREAMS
        self.par = [0] * self.NUM_STREAMS
        self.m0ar = [0] * self.NUM_STREAMS
        self.m1ar = [0] * self.NUM_STREAMS
        self.fcr = [0x21] * self.NUM_STREAMS
        self.lisr = 0
        self.hisr = 0

    def _stream_of(self, offset: int) -> tuple[int, int] | None:
        if offset < self.STREAM_BASE:
            return None
        rel = offset - self.STREAM_BASE
        st, within = divmod(rel, self.STREAM_STRIDE)
        if st >= self.NUM_STREAMS or within >= 0x18:
            return None
        return st, within

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_LISR:
            return self.lisr
        if offset == self.OFF_HISR:
            return self.hisr
        if offset in (self.OFF_LIFCR, self.OFF_HIFCR):
            return 0
        loc = self._stream_of(offset)
        if loc is None:
            return 0
        st, within = loc
        return [
            self.cr[st], self.ndtr[st], self.par[st],
            self.m0ar[st], self.m1ar[st], self.fcr[st],
        ][within // 4]

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_LIFCR:
            self.lisr &= ~value
            return
        if offset == self.OFF_HIFCR:
            self.hisr &= ~value
            return
        if offset in (self.OFF_LISR, self.OFF_HISR):
            return
        loc = self._stream_of(offset)
        if loc is None:
            return
        st, within = loc
        if within == 0x00:
            was_enabled = bool(self.cr[st] & self.CR_EN)
            self.cr[st] = value
            if (value & self.CR_EN) and not was_enabled:
                self._enable(sys, st)
            elif not value & self.CR_EN and st in self.armed:
                self.armed.remove(st)
        elif within == 0x04:
            self.ndtr[st] = value & 0xFFFF
        elif within == 0x08:
            self.par[st] = value
        elif within == 0x0C:
            self.m0ar[st] = value
        elif within == 0x10:
            self.m1ar[st] = value
        elif within == 0x14:
            self.fcr[st] = value

    def _config(self, st: int) -> dict:
        cr = self.cr[st]
        direction = {0: P2M, 1: M2P, 2: M2M}.get((cr >> 6) & 3, P2M)
        # Double-buffer mode: CT selects which memory address is current.
        maddr = self.m1ar[st] if cr & self.CR_DBM and cr & self.CR_CT else self.m0ar[st]
        return {
            "enabled": bool(cr & self.CR_EN),
            "direction": direction,
            "m2m_from_memory": False,
            "paddr": self.par[st],
            "maddr": maddr,
            "psize": SIZE_BYTES[(cr >> 11) & 3],
            "msize": SIZE_BYTES[(cr >> 13) & 3],
            "pinc": bool(cr & self.CR_PINC),
            "minc": bool(cr & self.CR_MINC),
            "circular": bool(cr & (self.CR_CIRC | self.CR_DBM)) and direction != M2M,
        }

    def _remaining(self, st: int) -> int:
        return self.ndtr[st]

    def _set_remaining(self, st: int, n: int) -> None:
        self.ndtr[st] = n

    def _disable(self, st: int) -> None:
        self.cr[st] &= ~self.CR_EN

    TEIF = 1 << 3
    CR_TEIE = 1 << 2

    def _error(self, st: int) -> None:
        self.cr[st] &= ~self.CR_EN
        shift = self.FLAG_SHIFT[st % 4]
        if st < 4:
            self.lisr |= self.TEIF << shift
        else:
            self.hisr |= self.TEIF << shift
        if self.cr[st] & self.CR_TEIE:
            self._pend(st)

    def _raise(self, st: int, half: bool, complete: bool) -> None:
        flags = (self.HTIF if half else 0) | (self.TCIF if complete else 0)
        if not flags:
            return
        shift = self.FLAG_SHIFT[st % 4]
        if st < 4:
            self.lisr |= flags << shift
        else:
            self.hisr |= flags << shift
        cr = self.cr[st]
        if complete and cr & self.CR_DBM:
            cr ^= self.CR_CT             # the other buffer is current now
            self.cr[st] = cr
        if (half and cr & self.CR_HTIE) or (complete and cr & self.CR_TCIE):
            self._pend(st)


#: DMA1_CH3, DMA1_Channel3, DMA2_Stream5, and F103 high-density's shared
#: DMA2_Channel4_5 -- one vector for two channels.
_UNIT_NAME = re.compile(r"(CH|CHANNEL|STREAM)(\d+)(?:_(\d+))?$", re.IGNORECASE)


def _collect_irqs(svd, count: int) -> list[int | None]:
    """Map DMA channel/stream index to IRQ number using SVD interrupt names."""
    irqs: list[int | None] = [None] * count
    if svd is None:
        return irqs
    for interrupt in svd.interrupts:
        match = _UNIT_NAME.search(interrupt.name)
        if match is None:
            continue
        first = int(match.group(2))
        last = int(match.group(3)) if match.group(3) else first
        is_channel = match.group(1).upper().startswith("CH")
        for number in range(first, last + 1):
            index = number - 1 if is_channel else number   # F1 counts from 1
            if 0 <= index < count:
                irqs[index] = interrupt.value
    return irqs


def build_dma(ctx) -> Peripheral | None:
    name = ctx.name
    if not name.startswith("DMA") or not name[3:].isdigit():
        return None
    if ctx.family == "f1":
        return DmaF1(
            name, ctx.base, max(ctx.size, 0x90), ctx.machine.nvic,
            _collect_irqs(ctx.svd, DmaF1.NUM_CHANNELS), ctx.svd,
        )
    return DmaF4(
        name, ctx.base, max(ctx.size, 0xD0), ctx.machine.nvic,
        _collect_irqs(ctx.svd, DmaF4.NUM_STREAMS), ctx.svd,
    )

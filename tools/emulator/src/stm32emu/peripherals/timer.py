# SPDX-License-Identifier: GPL-3.0-or-later
"""General-purpose, basic and advanced timers.

All the TIM variants share the register offsets that matter here (CR1, DIER,
SR, EGR, CNT, PSC, ARR), so one implementation covers TIM1..TIM14. Counting is
driven by the emulator's virtual clock, so a timer programmed for 1 kHz fires
roughly every ``hclk/1000`` executed instructions -- proportionally correct
relative to other timers and SysTick, but not wall-clock accurate.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from .base import Peripheral, first_irq
from .core import EXC_IRQ0

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class Timer(Peripheral):
    OFF_CR1 = 0x00
    OFF_CR2 = 0x04
    OFF_SMCR = 0x08
    OFF_DIER = 0x0C
    OFF_SR = 0x10
    OFF_EGR = 0x14
    OFF_CCMR1 = 0x18
    OFF_CCMR2 = 0x1C
    OFF_CCER = 0x20
    OFF_CNT = 0x24
    OFF_PSC = 0x28
    OFF_ARR = 0x2C
    OFF_RCR = 0x30
    OFF_CCR1 = 0x34

    CR1_CEN = 1 << 0
    CR1_UDIS = 1 << 1
    CR1_URS = 1 << 2
    CR1_OPM = 1 << 3
    CR1_DIR = 1 << 4
    CR1_CMS = 3 << 5
    DIER_UIE = 1 << 0
    SR_UIF = 1 << 0
    EGR_UG = 1 << 0

    #: SR/DIER/EGR all lay the four capture-compare channels out the same way
    #: -- the update event is bit 0 and channel N is bit N -- so one helper
    #: covers the flag, the interrupt enable and the software trigger.
    def _cc_bit(self, channel: int) -> int:
        return 1 << channel

    #: CCMR output-compare mode field OCxM: 110 is PWM mode 1 (active while
    #: CNT < CCR), 111 is PWM mode 2 (the inverse).
    OCM_PWM1 = 0b110
    OCM_PWM2 = 0b111

    needs_tick = True

    def __init__(self, name, base, size, nvic, irq: int | None, svd=None, width: int = 16,
                 hclk: int = 72_000_000, cc_irq: int | None = None):
        super().__init__(name, base, size, svd)
        self.nvic = nvic
        #: The UPDATE vector.  On the ADVANCED timers (TIM1, TIM8) update and
        #: capture/compare are DIFFERENT vectors, so `cc_irq` splits them off;
        #: every other timer has one vector for everything and leaves it None,
        #: which falls back to `irq` and keeps the old behaviour exactly.
        self.irq = irq
        self.cc_irq = cc_irq if cc_irq is not None else irq
        self.hclk = max(hclk, 1)
        self.max_count = (1 << width) - 1
        self.cr1 = 0
        self.cr2 = 0
        self.smcr = 0
        self.dier = 0
        self.sr = 0
        self.ccmr1 = 0
        self.ccmr2 = 0
        self.ccer = 0
        self.cnt = 0
        self.psc = 0
        self.arr = self.max_count
        self.rcr = 0
        #: Repetition counter (advanced timers): overflows left before the
        #: next update event. Reloaded from RCR at each update.
        self.rep = 0
        self.ccr = [0, 0, 0, 0]
        self._prescale_accum = 0
        self.updates = 0
        self.matches = [0, 0, 0, 0]
        #: channel (1-4) -> callbacks taking (timer, channel, pwm-or-None).
        self._channel_listeners: dict[int, list] = {}
        #: Last state reported per channel, so listeners only hear changes.
        self._reported: dict[int, tuple | None] = {}
        # Each vector is a level: up while a flag and its DIER enable are both
        # set. One vector for everything unless this is an advanced timer.
        if self.irq is not None and self.irq == self.cc_irq:
            nvic.add_level_source(EXC_IRQ0 + self.irq,
                                  lambda sys: bool(self.sr & self.dier & self.IRQ_FLAGS))
        else:
            if self.irq is not None:
                nvic.add_level_source(EXC_IRQ0 + self.irq,
                                      lambda sys: bool(self.sr & self.dier & self.SR_UIF))
            if self.cc_irq is not None:
                nvic.add_level_source(EXC_IRQ0 + self.cc_irq,
                                      lambda sys: bool(self.sr & self.dier & self.CC_FLAGS))

    #: CC1IF..CC4IF, and every flag that can raise the timer's interrupt.
    CC_FLAGS = 0x1E
    IRQ_FLAGS = 0x1F

    def _update_irq(self) -> None:
        """Pend whichever vector now has a flag and its enable both set."""
        asserted = self.sr & self.dier
        if not asserted:
            return
        if asserted & self.SR_UIF and self.irq is not None:
            self.nvic.pend(EXC_IRQ0 + self.irq)
        if asserted & self.CC_FLAGS and self.cc_irq is not None:
            self.nvic.pend(EXC_IRQ0 + self.cc_irq)

    @property
    def running(self) -> bool:
        return bool(self.cr1 & self.CR1_CEN)

    # -- capture/compare ----------------------------------------------------

    def channel_mode(self, channel: int) -> int:
        """The OCxM output-compare mode field for a channel.

        Each CCMR register describes two channels in eight bits each, with
        OCxM at bits 6:4 of its half -- so the second channel of a register is
        eight bits up, not four.
        """
        ccmr = self.ccmr1 if channel <= 2 else self.ccmr2
        shift = 8 if channel in (2, 4) else 0
        return (ccmr >> (shift + 4)) & 0b111

    def channel_enabled(self, channel: int) -> bool:
        """CCER CCxE -- is the output actually connected to its pin?"""
        return bool(self.ccer & (1 << ((channel - 1) * 4)))

    def channel_pwm(self, channel: int) -> tuple[float, float] | None:
        """``(frequency_hz, duty)`` if this channel is generating PWM.

        None when the timer is stopped, the output is disabled, or the mode is
        not one of the two PWM modes -- all of which mean "this pin is not
        being driven with a waveform", which is what a listener needs to know.

        Frequency comes from the virtual clock the same way the counter does,
        so it is in the same units firmware thinks in: a timer set up for
        2.5 kHz off a 72 MHz clock reports 2500 Hz.
        """
        if not self.running or not self.channel_enabled(channel):
            return None
        mode = self.channel_mode(channel)
        if mode not in (self.OCM_PWM1, self.OCM_PWM2):
            return None
        period = (self.arr & self.max_count) + 1
        divider = self.psc + 1
        frequency = self.hclk / (divider * period)
        duty = min(self.ccr[channel - 1], period) / period
        if mode == self.OCM_PWM2:
            duty = 1.0 - duty
        return frequency, duty

    def channel_output(self, channel: int) -> bool:
        """The instantaneous level of an output-compare channel."""
        if not self.channel_enabled(channel):
            return False
        mode = self.channel_mode(channel)
        active = self.cnt < self.ccr[channel - 1]
        if mode == self.OCM_PWM1:
            return active
        if mode == self.OCM_PWM2:
            return not active
        return False

    def add_channel_listener(self, channel: int, callback) -> None:
        """Be told when a channel starts, stops or changes its waveform.

        The callback takes ``(sys, channel, state)``, where `state` is the
        :meth:`channel_pwm` tuple or None for "not driving".

        Edge-driven rather than polled: a PWM period is far shorter than the
        interval between pumps, so nothing downstream could reconstruct a
        waveform by sampling. What a buzzer needs is the frequency, and that
        only changes when firmware writes a register.
        """
        self._channel_listeners.setdefault(channel, []).append(callback)
        self._reported.setdefault(channel, None)

    def _notify_channels(self, sys: "System") -> None:
        for channel, callbacks in self._channel_listeners.items():
            state = self.channel_pwm(channel)
            if state == self._reported.get(channel):
                continue
            self._reported[channel] = state
            for callback in callbacks:
                callback(sys, channel, state)

    # -- time ---------------------------------------------------------------

    def _output_compare_channels(self) -> list[int]:
        """Channels whose CCxS is 00 (output). Only those raise CCxIF on a
        compare match; an input-capture channel sets it on a capture, which
        is not modelled -- flagging it on every wrap was a spurious event."""
        out = []
        for channel in (1, 2, 3, 4):
            ccmr = self.ccmr1 if channel <= 2 else self.ccmr2
            shift = 8 if channel in (2, 4) else 0
            if not (ccmr >> shift) & 0b11:
                out.append(channel)
        return out

    def tick(self, sys: "System", cycles: int) -> None:
        # `self.cr1 & self.CR1_CEN` inline, NOT the `running` property: bus.tick
        # asks every ticker every pump, and in a profile the calls to that
        # property cost 6% of the run - for
        # one bitwise AND.  Same test, same result; the property stays for every
        # other caller.
        cr1 = self.cr1
        if not (cr1 & self.CR1_CEN) or cycles <= 0:
            return
        divider = self.psc + 1
        self._prescale_accum += cycles
        ticks, self._prescale_accum = divmod(self._prescale_accum, divider)
        if not ticks:
            return

        if not cr1 & (self.CR1_DIR | self.CR1_CMS | self.CR1_OPM):
            # The overwhelmingly common case -- up-counting, free-running --
            # when the counter does not reach ARR: a compare channel matches
            # if its CCR lies in the stretch just counted over.
            cnt = self.cnt
            total = cnt + ticks
            if total <= (self.arr & self.max_count):
                flagged = 0
                for channel in self._output_compare_channels():
                    if cnt < self.ccr[channel - 1] <= total:
                        self.matches[channel - 1] += 1
                        flagged |= self._cc_bit(channel)
                self.cnt = total
                if flagged:
                    self.sr |= flagged
                    self._update_irq()
                return
        self._advance(sys, ticks)

    @staticmethod
    def _hits(start: int, ticks: int, cycle: int, position: int) -> int:
        """How many of positions start+1 .. start+ticks (mod cycle) equal
        `position` -- i.e. how often the counter arrives there."""
        distance = (position - start) % cycle or cycle
        if distance > ticks:
            return 0
        return 1 + (ticks - distance) // cycle

    def _advance(self, sys: "System", ticks: int) -> None:
        """Count `ticks` in whatever mode CR1 selects.

        The counter is tracked as a *phase* within its cycle, so every mode
        is the same arithmetic: edge-aligned up (0..ARR), edge-aligned down
        (ARR..0, DIR=1) and center-aligned (0..ARR..0, CMS != 0). DIR and CMS
        used to be ignored and the counter always counted up.
        """
        cr1 = self.cr1
        arr = self.arr & self.max_count
        cms = (cr1 >> 5) & 3
        down = bool(cr1 & self.CR1_DIR)
        cnt = self.cnt & self.max_count

        if cms:
            cycle = max(2 * arr, 1)
            phase = (cycle - cnt) % cycle if down else cnt
            update_positions = (0, arr)             # underflow, overflow
        else:
            cycle = arr + 1
            phase = arr - min(cnt, arr) if down else cnt
            update_positions = (0,)

        if cr1 & self.CR1_OPM:
            # One-pulse: the counter stops at the first update event, so
            # nothing after it happens.
            first = min((position - phase) % cycle or cycle for position in update_positions)
            ticks = min(ticks, first)

        overflows = sum(self._hits(phase, ticks, cycle, p) for p in update_positions)
        events = self._repeat(overflows)
        if events:
            self.updates += events
            if not cr1 & self.CR1_UDIS:
                self.sr |= self.SR_UIF

        for channel in self._output_compare_channels():
            ccr = self.ccr[channel - 1]
            if ccr > arr:
                continue        # a compare value past ARR never matches
            if cms:
                positions = []
                if cms in (2, 3):
                    positions.append(ccr)                   # counting up
                if cms in (1, 3) and 0 < ccr < arr:
                    positions.append(cycle - ccr)           # counting down
            else:
                positions = [arr - ccr if down else ccr]
            matched = sum(self._hits(phase, ticks, cycle, p) for p in positions)
            if matched:
                self.matches[channel - 1] += matched
                self.sr |= self._cc_bit(channel)

        phase = (phase + ticks) % cycle
        stopped = bool(cr1 & self.CR1_OPM and overflows)
        if stopped:
            # One-pulse mode stops on the update event with the counter
            # reloaded -- 0 counting up, ARR counting down -- not wherever
            # the arithmetic left it.
            self.cr1 &= ~self.CR1_CEN
            self.cnt = arr if (down and not cms) else 0
        elif cms:
            self.cnt = phase if phase <= arr else cycle - phase
            # DIR is read-only in center-aligned mode and reports direction.
            if phase >= arr and phase:
                self.cr1 |= self.CR1_DIR
            else:
                self.cr1 &= ~self.CR1_DIR
        else:
            self.cnt = arr - phase if down else phase

        self._update_irq()
        if stopped and self._channel_listeners:
            self._notify_channels(sys)

    def _repeat(self, overflows: int) -> int:
        """Update events for `overflows` over/underflows, through the
        repetition counter: one every RCR+1 (advanced timers; RCR is 0 --
        every overflow -- everywhere else). It used to be ignored."""
        if not overflows:
            return 0
        period = (self.rcr & 0xFF) + 1
        if period == 1:
            return overflows
        if overflows <= self.rep:
            self.rep -= overflows
            return 0
        rest = overflows - self.rep - 1
        self.rep = self.rcr & 0xFF
        self.rep -= rest % period
        return 1 + rest // period

    # -- registers ----------------------------------------------------------

    def poll_safe(self, offset: int) -> bool:
        return True             # every read is a plain field

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CNT:
            return self.cnt & self.max_count
        if offset == self.OFF_SR:
            return self.sr
        if offset == self.OFF_ARR:
            return self.arr
        if offset == self.OFF_PSC:
            return self.psc
        if offset == self.OFF_CR1:
            return self.cr1
        if offset == self.OFF_CR2:
            return self.cr2
        if offset == self.OFF_SMCR:
            return self.smcr
        if offset == self.OFF_DIER:
            return self.dier
        if offset == self.OFF_CCMR1:
            return self.ccmr1
        if offset == self.OFF_CCMR2:
            return self.ccmr2
        if offset == self.OFF_CCER:
            return self.ccer
        if offset == self.OFF_RCR:
            return self.rcr
        if self.OFF_CCR1 <= offset < self.OFF_CCR1 + 16:
            return self.ccr[(offset - self.OFF_CCR1) // 4]
        return 0

    #: Writes that can change a channel's waveform, so listeners are told.
    _PWM_REGISTERS = (OFF_CR1, OFF_CCMR1, OFF_CCMR2, OFF_CCER, OFF_PSC, OFF_ARR)

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        self._write(sys, offset, value, size)
        if self._channel_listeners and (
            offset in self._PWM_REGISTERS
            or self.OFF_CCR1 <= offset < self.OFF_CCR1 + 16
        ):
            self._notify_channels(sys)

    def _write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CR1:
            was = self.running
            self.cr1 = value
            if self.running and not was:
                log.debug(
                    "%s started: psc=%d arr=%d -> update every %d cycles",
                    self.name, self.psc, self.arr, (self.psc + 1) * (self.arr + 1),
                )
        elif offset == self.OFF_CR2:
            self.cr2 = value
        elif offset == self.OFF_SMCR:
            self.smcr = value
        elif offset == self.OFF_DIER:
            # Enabling an interrupt whose flag is already set raises it now.
            self.dier = value
            self._update_irq()
        elif offset == self.OFF_SR:
            self.sr &= value  # write 0 to clear
        elif offset == self.OFF_EGR:
            if value & self.EGR_UG:
                # Update generation: reinitialise the counter (ARR when
                # counting down) and the repetition counter, and raise UIF --
                # unless URS says only a real over/underflow may. Firmware
                # sets URS precisely so that the UG it issues to load PSC does
                # not fire a spurious interrupt.
                down = self.cr1 & self.CR1_DIR and not self.cr1 & self.CR1_CMS
                self.cnt = (self.arr & self.max_count) if down else 0
                self._prescale_accum = 0
                self.rep = self.rcr & 0xFF
                if not self.cr1 & (self.CR1_UDIS | self.CR1_URS):
                    self.sr |= self.SR_UIF
            for channel in (1, 2, 3, 4):
                # CCxG: a software-generated capture/compare event.
                bit = self._cc_bit(channel)
                if value & bit:
                    self.sr |= bit
            self._update_irq()
        elif offset == self.OFF_CCMR1:
            self.ccmr1 = value
        elif offset == self.OFF_CCMR2:
            self.ccmr2 = value
        elif offset == self.OFF_CCER:
            self.ccer = value
        elif offset == self.OFF_CNT:
            self.cnt = value & self.max_count
        elif offset == self.OFF_PSC:
            self.psc = value & 0xFFFF
        elif offset == self.OFF_ARR:
            self.arr = value & self.max_count
        elif offset == self.OFF_RCR:
            self.rcr = value
            self.rep = value & 0xFF
        elif self.OFF_CCR1 <= offset < self.OFF_CCR1 + 16:
            self.ccr[(offset - self.OFF_CCR1) // 4] = value


#: TIM2 and TIM5 are 32-bit on F4; everything else is 16-bit.
WIDE_TIMERS_F4 = {"TIM2", "TIM5"}


#: The ADVANCED timers split their events across FOUR vectors, and several SVDs
#: in `svd/` cannot be asked for them.  Same shape as `USART_IRQ_FALLBACK` and
#: for the same reason (`base.first_irq`'s note): the part's own vector table,
#: used only where the SVD does not name the interrupt itself.
#:
#: *** WHAT THE SHIPPED FILES ACTUALLY SAY, because `first_irq` takes the MIN
#: of whatever is listed and that is what made this silent: ***
#:
#:   F103/F405/F407  TIM1 24/25/26/27, TIM8 43/44/45/46   correct, and used
#:   F100/F105/F107  TIM1 24/25/26/27                     correct, and used
#:   F401/F411       TIM1 [], TIM8 []                     -> irq None: TIM1
#:                                                           could raise NOTHING
#:   F446            TIM1 lists UART5 (53)                -> every TIM1 event
#:                                                           pended UART5
#:   F429            TIM8 lists only BRK 43 and CC 46      -> update pended BRK
#:
#: Six SVDs independently agree on the numbers below, which is what they rest
#: on rather than one part's vector table.  (update, capture/compare)
ADVANCED_TIMER_IRQS = {
    "TIM1": (25, 27),       # TIM1_UP_TIM10, TIM1_CC
    "TIM8": (44, 46),       # TIM8_UP_TIM13, TIM8_CC
}


def _split_timer_irqs(ctx, name):
    """(update, capture/compare) for an advanced timer, SVD first.

    The SVD names these `TIM1_UP_TIM10` / `TIM1_CC` rather than `TIM1`, so
    `named_irq` cannot find them - match on the ROLE suffix instead.  A file
    that names neither (or names something else entirely, as F446 does) falls
    back to the table and SAYS SO, because a silent fallback is what let the
    F401 case sit here undetected.
    """
    listed = list(ctx.svd.interrupts) if ctx.svd is not None and ctx.svd.interrupts else []
    up = next((i.value for i in listed if "_UP" in i.name), None)
    cc = next((i.value for i in listed if i.name.endswith("_CC") or "_CC_" in i.name), None)
    fb_up, fb_cc = ADVANCED_TIMER_IRQS[name]
    if up is None or cc is None:
        log.warning("%s: the SVD names no %s interrupt (it lists %s); using "
                    "IRQ %d/%d from the part's vector table",
                    name, "update" if up is None else "capture/compare",
                    [i.name for i in listed] or "none", fb_up, fb_cc)
    return (up if up is not None else fb_up,
            cc if cc is not None else fb_cc)


def build_timer(ctx) -> Peripheral | None:
    name = ctx.name
    if not name.startswith("TIM") or not name[3:].isdigit():
        return None
    if not ctx.config.peripherals.timers:
        return None
    width = 32 if (ctx.family != "f1" and name in WIDE_TIMERS_F4) else 16
    if name in ADVANCED_TIMER_IRQS:
        irq, cc_irq = _split_timer_irqs(ctx, name)
    else:
        irq, cc_irq = first_irq(ctx.svd), None
    timer = Timer(
        name,
        ctx.base,
        max(ctx.size, 0x50),
        ctx.machine.nvic,
        irq,
        ctx.svd,
        width=width,
        hclk=ctx.machine.hclk,
        cc_irq=cc_irq,
    )

    # Devices driven by a PWM channel bind here, the same way build_usart and
    # build_spi bind theirs -- which is why external devices have to exist
    # before finish_system() runs.
    for device in ctx.devices.find_all(name):
        listener = getattr(device, "on_pwm", None)
        channel = getattr(device, "channel", None)
        if listener is not None and channel:
            timer.add_channel_listener(channel, listener)
            log.debug("%s CH%d drives %s", name, channel, device.name)
    return timer

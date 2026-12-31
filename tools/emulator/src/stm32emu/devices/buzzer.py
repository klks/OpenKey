# SPDX-License-Identifier: GPL-3.0-or-later
"""Piezo buzzer on a GPIO pin, made audible.

Firmware may drive these by bit-banging a square wave (PC0 on the OpenKey
board). Then there is no register to read a frequency out of: it has to be measured
from the pin.

Edges are timed against the virtual clock and converted to real seconds through
the configured core clock, which is what makes the pitch come out right even
though the emulator runs at its own speed. A burst of edges followed by silence
is one beep, and it is played once the burst ends rather than sample by sample
-- emulated time does not run at wall-clock speed, so streaming it live would
sound wrong.

Audio is best-effort: with no sound device, or no mixer, the beeps are logged
and nothing else happens.
"""

from __future__ import annotations

import array
import logging
from typing import TYPE_CHECKING

from ..config import BuzzerConfig
from ..util import parse_pin
from .base import ExtDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

#: Silence longer than this ends a beep, in virtual cycles.
IDLE_CYCLES = 40_000
#: Fewer edges than this is a click or a glitch, not a tone.
MIN_EDGES = 4

SAMPLE_RATE = 22050
MIN_HZ, MAX_HZ = 40.0, 12000.0
MAX_SECONDS = 2.0


class Buzzer(ExtDevice):
    def __init__(self, config: BuzzerConfig, gpio_bus, hclk: int):
        self.config = config
        self.name = config.name or "buzzer"
        self.peripheral = config.timer or ""
        self.hclk = max(hclk, 1)
        self.enabled = config.sound
        #: Set when a timer channel drives this buzzer rather than a pin.
        self.channel = config.channel if config.timer else None

        self.port = self.pin = None
        if config.pin:
            self.port, self.pin = parse_pin(config.pin)
            gpio_bus.add_write_callback(self.port, self.pin, self._on_edge)

        #: Virtual cycle at which the current PWM tone started, or None.
        self._tone_start: int | None = None
        self._tone_hz = 0.0

        self._level: bool | None = None
        self._burst_start = 0
        self._last_edge = 0
        self._intervals: list[int] = []
        #: Completed beeps as (frequency_hz, seconds), for tests and logs.
        self.beeps: list[tuple[float, float]] = []
        self._mixer = None
        self._mixer_failed = False

    # -- pin watching -------------------------------------------------------

    def _cycles(self, sys: "System") -> int:
        clock = getattr(sys, "clock", None)
        return getattr(clock, "cycles", 0) if clock is not None else 0

    def _on_edge(self, sys: "System", level: bool) -> None:
        if level == self._level:
            return
        self._level = level
        now = self._cycles(sys)

        if not self._intervals and self._burst_start == 0:
            self._burst_start = now
        elif now - self._last_edge > IDLE_CYCLES:
            # The previous burst ended without us noticing; close it out.
            self._finish(sys)
            self._burst_start = now
        else:
            self._intervals.append(now - self._last_edge)
        self._last_edge = now

    def poll(self, sys: "System") -> None:
        """Called from the emulation pump so a beep ends promptly."""
        if not self._intervals:
            return
        if self._cycles(sys) - self._last_edge > IDLE_CYCLES:
            self._finish(sys)

    # -- driven by a timer channel ------------------------------------------

    def on_pwm(self, sys: "System", channel: int, state: tuple[float, float] | None) -> None:
        """A timer channel started, stopped or retuned.

        This is the other way a piezo gets driven: firmware programs a PWM
        channel and the hardware makes the square wave, so there are no pin
        edges to measure and the frequency has to be read out of the timer.
        A tone runs from the moment the channel is enabled to the moment it is
        disabled or retuned, which is exactly what firmware means by a beep.
        """
        now = self._cycles(sys)
        frequency = state[0] if state else 0.0

        if self._tone_start is not None and frequency != self._tone_hz:
            self._end_tone(now)
        if state is not None and frequency > 0 and self._tone_start is None:
            self._tone_start = now
            self._tone_hz = frequency

    def _end_tone(self, now: int) -> None:
        start, self._tone_start = self._tone_start, None
        if start is None:
            return
        seconds = max(now - start, 0) / self.hclk
        frequency = self._tone_hz
        self._tone_hz = 0.0
        if seconds <= 0.001 or not (MIN_HZ <= frequency <= MAX_HZ):
            return
        seconds = min(seconds, MAX_SECONDS)
        self.beeps.append((frequency, seconds))
        log.info("%s: beep %.0f Hz for %.0f ms (PWM)", self.name, frequency, seconds * 1000)
        if self.enabled:
            self._play(frequency, seconds)

    # -- turning a burst into a tone ---------------------------------------

    def _finish(self, sys: "System") -> None:
        intervals = self._intervals
        self._intervals = []
        start, end = self._burst_start, self._last_edge
        self._burst_start = 0
        if len(intervals) < MIN_EDGES:
            return

        # Median half-period: robust against the odd long gap where the
        # firmware did something else between toggles.
        ordered = sorted(intervals)
        half_period = ordered[len(ordered) // 2]
        if half_period <= 0:
            return

        frequency = self.hclk / (2.0 * half_period)
        seconds = max(end - start, 0) / self.hclk
        if not (MIN_HZ <= frequency <= MAX_HZ) or seconds <= 0.001:
            log.debug(
                "%s: ignoring burst (%.0f Hz, %.3f s, %d edges)",
                self.name, frequency, seconds, len(intervals),
            )
            return

        seconds = min(seconds, MAX_SECONDS)
        self.beeps.append((frequency, seconds))
        log.info("%s: beep %.0f Hz for %.0f ms", self.name, frequency, seconds * 1000)
        if self.enabled:
            self._play(frequency, seconds)

    # -- audio --------------------------------------------------------------

    def _get_mixer(self):
        if self._mixer is not None or self._mixer_failed:
            return self._mixer
        try:
            from ..pygame_compat import load_pygame

            pygame = load_pygame()
            if not pygame.mixer.get_init():
                pygame.mixer.init(
                    frequency=SAMPLE_RATE, size=-16, channels=1, buffer=256
                )
            self._mixer = pygame.mixer
        except Exception as exc:
            self._mixer_failed = True
            log.info("%s: no audio output (%s); beeps will only be logged", self.name, exc)
        return self._mixer

    def _play(self, frequency: float, seconds: float) -> None:
        mixer = self._get_mixer()
        if mixer is None:
            return
        try:
            mixer.Sound(buffer=self._square_wave(frequency, seconds)).play()
        except Exception:
            self._mixer_failed = True
            log.exception("%s: could not play the beep", self.name)

    @staticmethod
    def _square_wave(frequency: float, seconds: float, volume: float = 0.25) -> bytes:
        """A square wave as raw signed 16-bit mono, with a short fade so it
        does not click on and off."""
        count = int(SAMPLE_RATE * seconds)
        if count <= 0:
            return b""
        amplitude = int(32767 * volume)
        period = SAMPLE_RATE / frequency
        fade = min(int(SAMPLE_RATE * 0.005), count // 2) or 1

        samples = array.array("h", bytes(2 * count))
        for i in range(count):
            value = amplitude if (i % period) < (period / 2) else -amplitude
            if i < fade:
                value = int(value * i / fade)
            elif i > count - fade:
                value = int(value * (count - i) / fade)
            samples[i] = value
        return samples.tobytes()

    def finish(self, sys: "System") -> None:
        self._finish(sys)
        self._end_tone(self._cycles(sys))
        if self.beeps:
            total = sum(d for _, d in self.beeps)
            log.info("%s: %d beeps, %.2f s of tone", self.name, len(self.beeps), total)


def build_buzzer(config: BuzzerConfig, gpio_bus, hclk: int) -> Buzzer:
    return Buzzer(config, gpio_bus, hclk)

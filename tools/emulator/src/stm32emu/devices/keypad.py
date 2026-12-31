# SPDX-License-Identifier: GPL-3.0-or-later
"""Diode-matrix keypad on open-drain GPIO lines.

Small handhelds save pins by wiring keys as diodes *between* scan lines rather
than as a row/column grid. Every line is an open-drain output with a pull-up;
firmware drives one line low at a time and reads the others. Because each key
carries a series diode, a key from line A to line B and one from B to A are two
different keys, so N lines give N*(N-1) cross-points instead of N^2/4.

The emulation is the electrical rule, not a lookup table: while a key is
pressed, its *sense* line follows its *drive* line low. Everything else is left
to the pull-ups, which is why this needs the open-drain handling in
:mod:`stm32emu.peripherals.gpio` -- a line the firmware is "driving high" must
be released, not forced.
"""

from __future__ import annotations

import logging
from typing import TYPE_CHECKING

from ..config import KeypadConfig
from ..util import parse_pin
from .base import ExtDevice

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)


class MatrixKeypad(ExtDevice):
    def __init__(self, config: KeypadConfig, gpio_bus):
        self.config = config
        self.name = config.name
        self.peripheral = ""  # not attached to a bus peripheral
        self.bus = gpio_bus

        self.lines = [parse_pin(name) for name in config.lines]
        self.line_names = {parse_pin(n): n for n in config.lines}
        #: Level each line is currently being driven to by the firmware.
        self.driven: dict[tuple[int, int], bool] = {pin: True for pin in self.lines}

        #: key id -> (drive_pin, sense_pin) or (None, ground_pin)
        self.keys: dict[int, tuple[tuple[int, int] | None, tuple[int, int]]] = {}
        self.key_names: dict[int, str] = {}
        for entry in config.keys:
            if entry.ground:
                self.keys[entry.key] = (None, parse_pin(entry.ground))
            else:
                self.keys[entry.key] = (parse_pin(entry.drive), parse_pin(entry.sense))
            if entry.name:
                self.key_names[entry.key] = entry.name

        self.pressed: int | None = config.pressed
        self.presses = 0
        self.layout: list[list[int | None]] = [list(row) for row in config.layout]

        # Firmware scans the matrix periodically, and a mouse click can be shorter than
        # the scan period.  Presses are therefore latched for a minimum number of
        # virtual cycles: `release()` asks, `poll()` grants once the key has been held
        # long enough to be seen.
        self.min_hold_cycles = config.min_hold
        self._pressed_at = 0
        self._release_pending = False

        for pin in self.lines:
            gpio_bus.add_write_callback(*pin, self._make_write_cb(pin))
            gpio_bus.add_read_callback(*pin, self._make_read_cb(pin))

        log.debug(
            "%s: %d lines (%s), %d keys",
            self.name, len(self.lines), ", ".join(config.lines), len(self.keys),
        )

    # -- pin plumbing -------------------------------------------------------

    def _make_write_cb(self, pin: tuple[int, int]):
        def cb(sys: "System", level: bool) -> None:
            self.driven[pin] = level

        return cb

    def _make_read_cb(self, pin: tuple[int, int]):
        def cb(sys: "System") -> bool:
            return self._level(pin)

        return cb

    def _level(self, pin: tuple[int, int]) -> bool:
        """Resting high, unless a pressed key is pulling this line down."""
        if self.pressed is None:
            return True
        wiring = self.keys.get(self.pressed)
        if wiring is None:
            return True
        drive, sense = wiring
        if sense != pin:
            return True
        if drive is None:
            return False  # key wired straight to ground
        # The sense line only follows once the drive line is actually low.
        return self.driven.get(drive, True)

    # -- control ------------------------------------------------------------

    # -- snapshots ----------------------------------------------------------

    #: Runtime state.  Everything else this device holds - `lines`,
    #: `line_names`, `keys`, `key_names`, `layout`, `min_hold_cycles` - is
    #: CONFIGURATION rebuilt from the board file at construction, and is
    #: identical in every machine built from that board.
    _SNAPSHOT_SCALARS = ("pressed", "presses", "_pressed_at", "_release_pending")

    def snapshot_state(self) -> dict:
        """The full hatch, and the reason is a silent one.

        The generic walk carries `lines` and `keys` too, and the pickle it goes
        through turns every tuple into a LIST.  `driven` is keyed by pin tuples
        and `keys` maps to them, so a restored keypad can no longer match a pin
        against its own wiring: presses stop reaching the firmware, with no
        error anywhere.  Capturing only the runtime
        state leaves the configuration as the board built it.
        """
        return {
            "scalars": {n: getattr(self, n) for n in self._SNAPSHOT_SCALARS},
            "driven": [[list(pin), level] for pin, level in self.driven.items()],
        }

    def restore_state(self, data: dict) -> None:
        for name, value in data.get("scalars", {}).items():
            setattr(self, name, value)
        driven = data.get("driven")
        if driven is not None:
            self.driven = {(int(p[0]), int(p[1])): bool(level) for p, level in driven}

    def press(self, key: int, cycles: int = 0) -> None:
        if key not in self.keys:
            raise KeyError(
                f"{self.name}: unknown key {key}; configured: {sorted(self.keys)}"
            )
        self.pressed = key
        self.presses += 1
        self._pressed_at = cycles
        self._release_pending = False
        label = self.key_names.get(key)
        log.debug("%s: key %d%s pressed", self.name, key, f" ({label})" if label else "")

    def release(self, cycles: int | None = None) -> None:
        """Release the key, or schedule it once the minimum hold has elapsed.

        Pass `cycles` to honour the minimum hold; without it the release is
        immediate, which is what scripted tests want.
        """
        if self.pressed is None:
            return
        if cycles is not None and self.min_hold_cycles:
            if cycles - self._pressed_at < self.min_hold_cycles:
                self._release_pending = True
                return
        log.debug("%s: key %d released", self.name, self.pressed)
        self.pressed = None
        self._release_pending = False

    def poll(self, cycles: int) -> None:
        """Complete a deferred release. Called from the emulation pump."""
        if not self._release_pending or self.pressed is None:
            return
        if cycles - self._pressed_at >= self.min_hold_cycles:
            self.release()

    def key_id(self, name: str) -> int:
        for key, label in self.key_names.items():
            if label == name:
                return key
        raise KeyError(f"{self.name}: no key named {name!r}")

    def finish(self, sys: "System") -> None:
        if self.presses:
            log.info("%s: %d key presses", self.name, self.presses)

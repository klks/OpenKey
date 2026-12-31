# SPDX-License-Identifier: GPL-3.0-or-later
"""GPIO ports.

F1 and F4 configure pins through completely different registers -- F1 packs
mode+config into 4-bit fields across CRL/CRH and has a separate bit-reset
register (BRR), while F4 uses MODER/OTYPER/OSPEEDR/PUPDR plus per-pin
alternate-function selectors. The pin *state* plumbing is shared: external
devices attach to a :class:`GpioBus`, which is what makes bit-banged protocols
and pin-driven interrupts work.
"""

from __future__ import annotations

import logging
from collections.abc import Callable
from typing import TYPE_CHECKING

from ..util import pin_name
from .base import Peripheral

if TYPE_CHECKING:
    from ..system import System

log = logging.getLogger(__name__)

NUM_PORTS = 11  # GPIOA..GPIOK

ReadCallback = Callable[["System"], bool]
WriteCallback = Callable[["System", bool], None]
ChangeListener = Callable[["System", int, int, bool], None]


class GpioBus:
    """Shared pin state and the attachment point for external devices.

    ``read_callbacks`` let a device supply the level of an input pin on demand;
    ``write_callbacks`` notify a device when firmware drives an output pin (how
    software-SPI and other bit-banged protocols are implemented);
    ``listeners`` see every pin transition (used by EXTI).
    """

    def __init__(self) -> None:
        self.read_callbacks: dict[tuple[int, int], list[ReadCallback]] = {}
        #: ids of read callbacks with side effects; see add_read_callback.
        self.impure_callbacks: set[int] = set()
        self.write_callbacks: dict[tuple[int, int], list[WriteCallback]] = {}
        self.listeners: list[ChangeListener] = []
        #: Level externally applied to each pin, one 16-bit word per port.
        self.input_state: list[int] = [0] * NUM_PORTS
        #: Which pins actually have something outside the chip driving them.
        #: Pins with no external driver fall back to the on-chip pull resistor
        #: rather than reading as a spurious 0.
        self.driven: list[int] = [0] * NUM_PORTS
        #: Pins pinned to a constant level by config; these ignore devices.
        self.forced: dict[tuple[int, int], bool] = {}
        #: Friendly names from config, for readable traces.
        self.names: dict[tuple[int, int], str] = {}
        #: The port peripherals, so a pin's *effective* level -- pull resistor
        #: and output driver included -- can be worked out here.
        self.ports: dict[int, GpioBase] = {}

    # -- attachment ---------------------------------------------------------

    def add_read_callback(self, port: int, pin: int, cb: ReadCallback,
                          pure: bool = True) -> None:
        """`pure=False` for a callback that *does* something when asked --
        the LF tag counts reads, arms its downlink observer and digests
        commands. Looking at a pin (the panel, a debugger) skips those."""
        self.read_callbacks.setdefault((port, pin), []).append(cb)
        if not pure:
            self.impure_callbacks.add(id(cb))

    def add_write_callback(self, port: int, pin: int, cb: WriteCallback) -> None:
        self.write_callbacks.setdefault((port, pin), []).append(cb)

    def add_listener(self, cb: ChangeListener) -> None:
        self.listeners.append(cb)

    def force(self, port: int, pin: int, level: bool) -> None:
        self.forced[(port, pin)] = level
        self.driven[port] |= 1 << pin
        if level:
            self.input_state[port] |= 1 << pin
        else:
            self.input_state[port] &= ~(1 << pin)

    def label(self, port: int, pin: int) -> str:
        name = self.names.get((port, pin))
        base = pin_name(port, pin)
        return f"{base}({name})" if name else base

    # -- state --------------------------------------------------------------

    def read_port(self, sys: "System", port: int, peek: bool = False) -> tuple[int, int]:
        """External state of a port as ``(driven_mask, levels)``.

        Only pins in ``driven_mask`` have something outside the chip setting
        them; the caller decides what the rest read as (pull resistor, or the
        value the chip itself is driving). `peek` skips callbacks with side
        effects, for callers that are only looking.
        """
        mask = self.driven[port]
        value = self.input_state[port]
        impure = self.impure_callbacks
        for (p, pin), callbacks in self.read_callbacks.items():
            if p != port or (p, pin) in self.forced:
                continue
            for cb in callbacks:
                if peek and id(cb) in impure:
                    continue
                mask |= 1 << pin
                if cb(sys):
                    value |= 1 << pin
                else:
                    value &= ~(1 << pin)
        return mask & 0xFFFF, value & 0xFFFF

    def level(self, port: int, pin: int) -> bool:
        """The pin's effective level, without asking any read callback.

        What an edge detector sees: the chip's own driver if it is pushing,
        else whatever is attached outside, else the pull resistor.
        """
        gpio = self.ports.get(port)
        if gpio is not None:
            return bool((gpio.pin_levels() >> pin) & 1)
        return bool((self.input_state[port] >> pin) & 1)

    def set_input(self, sys: "System", port: int, pin: int, level: bool) -> None:
        """Called by external devices to drive an input pin.

        Listeners hear a change in the pin's *effective* level. Comparing
        against the raw input state instead made a device's first drive of a
        pulled-up pin high look like a rising edge, and a first drive low of
        a pulled-down pin like a falling one.
        """
        if (port, pin) in self.forced:
            return
        before = self.level(port, pin)
        self.driven[port] |= 1 << pin
        if level:
            self.input_state[port] |= 1 << pin
        else:
            self.input_state[port] &= ~(1 << pin)
        after = self.level(port, pin)
        if after != before:
            self._notify(sys, port, pin, after)

    def release_input(self, sys: "System", port: int, pin: int) -> None:
        """Stop driving a pin from outside; it reverts to its pull resistor --
        which is an edge if the pull disagrees with what was driven (a key
        released on a pulled-up input is a rising edge)."""
        if (port, pin) in self.forced:
            return
        before = self.level(port, pin)
        self.driven[port] &= ~(1 << pin)
        after = self.level(port, pin)
        if after != before:
            self._notify(sys, port, pin, after)

    def pin_driven(self, sys: "System", port: int, pin: int, level: bool) -> None:
        """Called by a GPIO peripheral when firmware drives an output pin."""
        for cb in self.write_callbacks.get((port, pin), ()):
            cb(sys, level)
        self._notify(sys, port, pin, level)

    def _notify(self, sys: "System", port: int, pin: int, level: bool) -> None:
        for listener in self.listeners:
            listener(sys, port, pin, level)


def iter_changes(old: int, new: int, stride: int):
    """Yield ``(pin, new_field_value)`` for each changed packed field.

    ``stride`` is the number of bits each pin occupies (1 for OTYPER, 2 for
    MODER, 4 for F1's CRL/CRH).
    """
    changed = (old ^ new) & 0xFFFF_FFFF
    mask = (1 << stride) - 1
    while changed:
        bit = (changed & -changed).bit_length() - 1
        pin = bit // stride
        yield pin, (new >> (pin * stride)) & mask
        changed &= ~(mask << (pin * stride)) & 0xFFFF_FFFF


class GpioBase(Peripheral):
    """Shared ODR/BSRR/IDR behaviour for both families."""

    # Offsets, overridden per family.
    OFF_IDR = 0x08
    OFF_ODR = 0x0C
    OFF_BSRR = 0x10
    OFF_LCKR = 0x18

    def __init__(self, name: str, base: int, size: int, port: int, bus: GpioBus, svd=None):
        super().__init__(name, base, size, svd)
        self.port = port
        self.bus = bus
        self.letter = chr(ord("A") + port)
        self.odr = 0
        self.lckr = 0
        bus.ports[port] = self

    # Subclasses report which pins are configured as outputs.
    def output_mask(self) -> int:
        raise NotImplementedError

    def open_drain_mask(self) -> int:
        """Output pins configured open-drain."""
        return 0

    def pullup_mask(self) -> int:
        """Pins with the internal pull-up enabled."""
        return 0

    def pulldown_mask(self) -> int:
        """Pins with the internal pull-down enabled."""
        return 0

    def idle_high_mask(self) -> int:
        """Pins that read high when nothing is driving them.

        Internal pull-ups, plus released open-drain outputs: an open-drain net
        practically always has a pull-up somewhere, and often an external one
        (I2C is the obvious case), so idling those high is right far more often
        than idling them low. An explicit pull-down still wins.
        """
        released_open_drain = self.output_mask() & self.open_drain_mask() & self.odr
        return (self.pullup_mask() | released_open_drain) & ~self.pulldown_mask() & 0xFFFF

    def strong_output_mask(self) -> int:
        """Pins the chip is actively holding at a level.

        A push-pull output always drives. An open-drain output only pulls
        *down*: driven high it is released, so external circuitry can win. That
        distinction is what makes wired-AND buses -- and diode keypad matrices
        -- readable.
        """
        out = self.output_mask()
        return out & ~(self.open_drain_mask() & self.odr)

    def pin_label(self, pin: int) -> str:
        return self.bus.label(self.port, pin)

    def read_idr(self, sys: "System", peek: bool = False) -> int:
        """IDR reflects the real pin level.

        Precedence: a pin the chip drives hard wins; otherwise whatever is
        attached externally wins; otherwise the internal pull decides.
        `peek` is for looking without touching: see GpioBus.read_port.
        """
        strong = self.strong_output_mask()
        driven, level = self.bus.read_port(sys, self.port, peek)
        external = driven & ~strong
        floating = ~strong & ~external & 0xFFFF
        return (
            (self.odr & strong) | (level & external) | (self.idle_high_mask() & floating)
        ) & 0xFFFF

    def peek(self, sys: "System", offset: int) -> int:
        if offset == self.OFF_IDR:
            return self.read_idr(sys, peek=True)
        return self.read(sys, offset)

    def pin_levels(self) -> int:
        """read_idr without the read callbacks: the port's level as the chip
        and the recorded external state make it. Side-effect free."""
        strong = self.strong_output_mask()
        driven = self.bus.driven[self.port]
        external = driven & ~strong
        floating = ~strong & ~external & 0xFFFF
        return (
            (self.odr & strong)
            | (self.bus.input_state[self.port] & external)
            | (self.idle_high_mask() & floating)
        ) & 0xFFFF

    def _reconfigure(self, sys: "System", apply) -> None:
        """Apply a configuration write and report any pin it moved.

        Switching a pin between input and output moves it -- which is the
        whole of the "open drain by direction" bit-bang idiom (ODR held at 0,
        MODER toggled) -- and it used to reach no write callback and no EXTI
        listener, because only ODR writes notified.
        """
        before = self.pin_levels()
        apply()
        changed = before ^ self.pin_levels()
        after = before ^ changed
        while changed:
            pin = (changed & -changed).bit_length() - 1
            changed &= changed - 1
            self.bus.pin_driven(sys, self.port, pin, bool((after >> pin) & 1))

    def set_odr(self, sys: "System", value: int) -> None:
        value &= 0xFFFF
        changed = self.odr ^ value
        self.odr = value
        if not changed:
            return
        bus = self.bus
        while changed:
            pin = (changed & -changed).bit_length() - 1
            changed &= changed - 1
            level = bool(value & (1 << pin))
            log.log(5, "%s <- %d", self.pin_label(pin), level)
            bus.pin_driven(sys, self.port, pin, level)

    def write_bsrr(self, sys: "System", value: int) -> None:
        """BSRR: low half sets pins, high half resets them. When both are
        written for one pin, SET wins (RM0008 9.2.5, RM0090 8.4.7)."""
        set_bits = value & 0xFFFF
        reset_bits = (value >> 16) & 0xFFFF
        new = (self.odr & ~reset_bits) | set_bits
        self.set_odr(sys, new)

    def write_brr(self, sys: "System", value: int) -> None:
        self.set_odr(sys, self.odr & ~(value & 0xFFFF))


class GpioF1(GpioBase):
    """STM32F1 GPIO: CRL/CRH 4-bit config fields, plus BRR."""

    OFF_CRL = 0x00
    OFF_CRH = 0x04
    OFF_IDR = 0x08
    OFF_ODR = 0x0C
    OFF_BSRR = 0x10
    OFF_BRR = 0x14
    OFF_LCKR = 0x18

    # MODE field: 00 = input, 01/10/11 = output at 10/2/50 MHz.
    MODE_NAMES = {0: "input", 1: "output-10MHz", 2: "output-2MHz", 3: "output-50MHz"}
    CNF_INPUT = {0: "analog", 1: "floating", 2: "pull-up/down", 3: "reserved"}
    CNF_OUTPUT = {0: "push-pull", 1: "open-drain", 2: "af-push-pull", 3: "af-open-drain"}

    def __init__(self, name, base, size, port, bus, svd=None):
        super().__init__(name, base, size, port, bus, svd)
        # Reset value: all pins floating input (CNF=01, MODE=00) -> 0x4444_4444
        self.crl = 0x4444_4444
        self.crh = 0x4444_4444

    def _field(self, pin: int) -> int:
        reg = self.crl if pin < 8 else self.crh
        return (reg >> ((pin % 8) * 4)) & 0xF

    def output_mask(self) -> int:
        mask = 0
        for pin in range(16):
            if self._field(pin) & 0x3:  # MODE != 00 means output
                mask |= 1 << pin
        return mask

    def open_drain_mask(self) -> int:
        # For outputs, CNF bit 0 selects open-drain (01 = OD, 11 = AF OD).
        mask = 0
        for pin in range(16):
            field = self._field(pin)
            if (field & 0x3) and (field >> 2) & 0x1:
                mask |= 1 << pin
        return mask

    def pullup_mask(self) -> int:
        # Input with CNF = 10 is pull-up/pull-down, and ODR picks which.
        mask = 0
        for pin in range(16):
            field = self._field(pin)
            if (field & 0x3) == 0 and (field >> 2) == 0b10 and (self.odr >> pin) & 1:
                mask |= 1 << pin
        return mask

    def pulldown_mask(self) -> int:
        mask = 0
        for pin in range(16):
            field = self._field(pin)
            if (field & 0x3) == 0 and (field >> 2) == 0b10 and not (self.odr >> pin) & 1:
                mask |= 1 << pin
        return mask

    def _trace_config(self, old: int, new: int, first_pin: int) -> None:
        for slot, value in iter_changes(old, new, 4):
            pin = first_pin + slot
            mode = value & 0x3
            cnf = (value >> 2) & 0x3
            kind = self.CNF_INPUT[cnf] if mode == 0 else self.CNF_OUTPUT[cnf]
            log.debug(
                "%s config: %s %s", self.pin_label(pin), self.MODE_NAMES[mode], kind
            )

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_CRL:
            return self.crl
        if offset == self.OFF_CRH:
            return self.crh
        if offset == self.OFF_IDR:
            return self.read_idr(sys)
        if offset == self.OFF_ODR:
            return self.odr
        if offset == self.OFF_BSRR:
            return 0
        if offset == self.OFF_BRR:
            return 0
        if offset == self.OFF_LCKR:
            return self.lckr
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_CRL:
            self._trace_config(self.crl, value, 0)
            self._reconfigure(sys, lambda: setattr(self, "crl", value))
        elif offset == self.OFF_CRH:
            self._trace_config(self.crh, value, 8)
            self._reconfigure(sys, lambda: setattr(self, "crh", value))
        elif offset == self.OFF_ODR:
            self.set_odr(sys, value)
        elif offset == self.OFF_BSRR:
            self.write_bsrr(sys, value)
        elif offset == self.OFF_BRR:
            self.write_brr(sys, value)
        elif offset == self.OFF_LCKR:
            self.lckr = value
        elif offset == self.OFF_IDR:
            pass  # read-only
        else:
            log.warning("%s: write to unknown offset 0x%02x", self.name, offset)


class GpioF4(GpioBase):
    """STM32F4 GPIO: MODER/OTYPER/OSPEEDR/PUPDR + AFRL/AFRH."""

    OFF_MODER = 0x00
    OFF_OTYPER = 0x04
    OFF_OSPEEDR = 0x08
    OFF_PUPDR = 0x0C
    OFF_IDR = 0x10
    OFF_ODR = 0x14
    OFF_BSRR = 0x18
    OFF_LCKR = 0x1C
    OFF_AFRL = 0x20
    OFF_AFRH = 0x24

    MODE_NAMES = {0: "input", 1: "output", 2: "alternate", 3: "analog"}
    OTYPE_NAMES = {0: "push-pull", 1: "open-drain"}
    PUPD_NAMES = {0: "float", 1: "pull-up", 2: "pull-down", 3: "reserved"}
    SPEED_NAMES = {0: "low", 1: "medium", 2: "high", 3: "very-high"}

    def __init__(self, name, base, size, port, bus, svd=None, reset_moder: int = 0):
        super().__init__(name, base, size, port, bus, svd)
        # GPIOA/GPIOB have non-zero MODER resets because of SWD/JTAG pins.
        self.moder = reset_moder
        self.otyper = 0
        self.ospeedr = 0
        self.pupdr = 0
        self.afrl = 0
        self.afrh = 0

    def output_mask(self) -> int:
        mask = 0
        moder = self.moder
        for pin in range(16):
            if ((moder >> (pin * 2)) & 0x3) == 1:  # 01 = general purpose output
                mask |= 1 << pin
        return mask

    def open_drain_mask(self) -> int:
        return self.otyper & 0xFFFF

    def pullup_mask(self) -> int:
        mask = 0
        pupdr = self.pupdr
        for pin in range(16):
            if ((pupdr >> (pin * 2)) & 0x3) == 1:  # 01 = pull-up
                mask |= 1 << pin
        return mask

    def pulldown_mask(self) -> int:
        mask = 0
        pupdr = self.pupdr
        for pin in range(16):
            if ((pupdr >> (pin * 2)) & 0x3) == 2:  # 10 = pull-down
                mask |= 1 << pin
        return mask

    def read(self, sys: "System", offset: int, size: int = 4) -> int:
        if offset == self.OFF_MODER:
            return self.moder
        if offset == self.OFF_OTYPER:
            return self.otyper
        if offset == self.OFF_OSPEEDR:
            return self.ospeedr
        if offset == self.OFF_PUPDR:
            return self.pupdr
        if offset == self.OFF_IDR:
            return self.read_idr(sys)
        if offset == self.OFF_ODR:
            return self.odr
        if offset == self.OFF_BSRR:
            return 0
        if offset == self.OFF_LCKR:
            return self.lckr
        if offset == self.OFF_AFRL:
            return self.afrl
        if offset == self.OFF_AFRH:
            return self.afrh
        return 0

    def write(self, sys: "System", offset: int, value: int, size: int = 4) -> None:
        if offset == self.OFF_MODER:
            for pin, v in iter_changes(self.moder, value, 2):
                log.debug("%s mode=%s", self.pin_label(pin), self.MODE_NAMES[v])
            self._reconfigure(sys, lambda: setattr(self, "moder", value))
        elif offset == self.OFF_OTYPER:
            for pin, v in iter_changes(self.otyper, value & 0xFFFF, 1):
                log.debug("%s otype=%s", self.pin_label(pin), self.OTYPE_NAMES[v])
            self._reconfigure(sys, lambda: setattr(self, "otyper", value & 0xFFFF))
        elif offset == self.OFF_OSPEEDR:
            for pin, v in iter_changes(self.ospeedr, value, 2):
                log.log(5, "%s speed=%s", self.pin_label(pin), self.SPEED_NAMES[v])
            self.ospeedr = value
        elif offset == self.OFF_PUPDR:
            for pin, v in iter_changes(self.pupdr, value, 2):
                log.debug("%s pull=%s", self.pin_label(pin), self.PUPD_NAMES[v])
            self._reconfigure(sys, lambda: setattr(self, "pupdr", value))
        elif offset == self.OFF_ODR:
            self.set_odr(sys, value)
        elif offset == self.OFF_BSRR:
            self.write_bsrr(sys, value)
        elif offset == self.OFF_LCKR:
            self.lckr = value
        elif offset == self.OFF_AFRL:
            for pin, v in iter_changes(self.afrl, value, 4):
                log.debug("%s alternate=AF%d", self.pin_label(pin), v)
            self.afrl = value
        elif offset == self.OFF_AFRH:
            for pin, v in iter_changes(self.afrh, value, 4):
                log.debug("%s alternate=AF%d", self.pin_label(pin + 8), v)
            self.afrh = value
        elif offset == self.OFF_IDR:
            pass  # read-only
        else:
            log.warning("%s: write to unknown offset 0x%02x", self.name, offset)


#: MODER reset values for the ports carrying debug pins (PA13-15 = SWD/JTAG,
#: PB3-4 = JTDO/NJTRST), which come out of reset in alternate-function mode.
F4_MODER_RESET = {0: 0xA800_0000, 1: 0x0000_0280}


def build_gpio(ctx) -> Peripheral | None:
    """Factory: build the right GPIO variant for ``GPIOx`` peripherals."""
    if not ctx.name.startswith("GPIO") or len(ctx.name) != 5:
        return None
    letter = ctx.name[4]
    if not ("A" <= letter <= "K"):
        return None
    port = ord(letter) - ord("A")

    if ctx.family == "f1":
        return GpioF1(ctx.name, ctx.base, max(ctx.size, 0x20), port, ctx.gpio, ctx.svd)
    return GpioF4(
        ctx.name,
        ctx.base,
        max(ctx.size, 0x28),
        port,
        ctx.gpio,
        ctx.svd,
        reset_moder=F4_MODER_RESET.get(port, 0),
    )

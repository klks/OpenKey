# SPDX-License-Identifier: GPL-3.0-or-later
"""Internal (on-chip) peripherals."""

from .base import (
    GenericPeripheral,
    Peripheral,
    PeripheralContext,
    RegisterFile,
    StubPeripheral,
    first_irq,
)
from .bus import PeripheralBus, bitband_decode
from .core import (
    EXC_IRQ0,
    EXC_PENDSV,
    EXC_SYSTICK,
    Nvic,
    Scb,
    SystemControlSpace,
    SysTick,
)
from .gpio import GpioBus, GpioF1, GpioF4

__all__ = [
    "Peripheral",
    "GenericPeripheral",
    "StubPeripheral",
    "RegisterFile",
    "PeripheralContext",
    "PeripheralBus",
    "bitband_decode",
    "first_irq",
    "Nvic",
    "Scb",
    "SysTick",
    "SystemControlSpace",
    "EXC_IRQ0",
    "EXC_PENDSV",
    "EXC_SYSTICK",
    "GpioBus",
    "GpioF1",
    "GpioF4",
]

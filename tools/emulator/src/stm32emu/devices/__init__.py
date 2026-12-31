# SPDX-License-Identifier: GPL-3.0-or-later
"""External devices attached to the emulated chip's peripherals."""

from __future__ import annotations

import logging

from ..config import Config, PathResolver
from ..framebuffer import FramebufferSet
from .base import DeviceRegistry, ExtDevice, MemDevice, SerialDevice
from .bus_spy import BusSpy
from .buzzer import Buzzer
from .display import FsmcDisplay, SpiDisplay, build_display
from .i2c_eeprom import I2cEeprom
from .keypad import MatrixKeypad
from .lcd import Lcd
from .lf125 import Lf125
from .mfrc522 import Mfrc522, Picc
from .spi_flash import SpiFlash
from .touchscreen import Touchscreen
from .usart_probe import UsartProbe

__all__ = [
    "DeviceRegistry",
    "ExtDevice",
    "MemDevice",
    "SerialDevice",
    "SpiFlash",
    "BusSpy",
    "UsartProbe",
    "I2cEeprom",
    "MatrixKeypad",
    "Buzzer",
    "Lf125",
    "Mfrc522",
    "Picc",
    "FsmcDisplay",
    "SpiDisplay",
    "Touchscreen",
    "Lcd",
    "build_devices",
]

log = logging.getLogger(__name__)


def build_devices(
    config: Config, framebuffers: FramebufferSet, gpio_bus
) -> DeviceRegistry:
    """Instantiate every device declared in the config."""
    registry = DeviceRegistry()
    paths = PathResolver.from_config(config)
    cfg = config.devices

    def add(device, entry) -> None:
        # Chip select is declared uniformly in config; carry it onto the device
        # so the SPI peripheral can route by it.
        device.cs_pin = getattr(entry, "cs_pin", None)
        registry.add(device)

    for entry in cfg.spi_flash:
        add(SpiFlash(entry, paths), entry)
    for entry in cfg.usart_probe:
        add(UsartProbe(entry, paths), entry)

    for entry in cfg.bus_spy:
        add(BusSpy(entry, paths), entry)
    for entry in cfg.i2c_eeprom:
        add(I2cEeprom(entry, paths), entry)
    for entry in cfg.display:
        add(build_display(entry, framebuffers, gpio_bus), entry)
    for entry in cfg.touchscreen:
        add(Touchscreen(entry, framebuffers.require(entry.framebuffer), gpio_bus), entry)
    for entry in cfg.lcd:
        add(Lcd(entry, framebuffers.require(entry.framebuffer)), entry)
    for entry in cfg.keypad:
        add(MatrixKeypad(entry, gpio_bus), entry)
    for entry in cfg.mfrc522:
        add(Mfrc522(entry, gpio_bus), entry)
    for entry in cfg.buzzer:
        add(Buzzer(entry, gpio_bus, config.cpu.hclk or 72_000_000), entry)
    for entry in cfg.lf125:
        add(Lf125(entry, gpio_bus, config.cpu.hclk or 84_000_000, paths), entry)

    if registry.all:
        log.debug(
            "built %d external devices: %s",
            len(registry.all),
            ", ".join(f"{d.name}->{d.peripheral}" for d in registry.all),
        )
    return registry

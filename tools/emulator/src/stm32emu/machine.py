# SPDX-License-Identifier: GPL-3.0-or-later
"""Assembling a machine from an SVD file and a board config.

Walks the SVD's peripheral list and offers each entry to a chain of factories.
The first factory that recognises a peripheral builds a real implementation;
anything unclaimed falls back to :class:`GenericPeripheral`, which behaves as
plain register storage and still gets named correctly in traces.
"""

from __future__ import annotations

import logging

from .config import Config
from .devices.base import DeviceRegistry
from .peripherals.base import GenericPeripheral, Peripheral, PeripheralContext, StubPeripheral
from .peripherals.bus import PeripheralBus
from .peripherals.core import SCS_BASE, SCS_SIZE, Nvic, Scb, SystemControlSpace, SysTick
from .peripherals.coredebug import build_core_debug
from .peripherals.crypto import build_crypto
from .peripherals.dma import build_dma
from .peripherals.exti import build_exti, build_exti_cr
from .peripherals.fsmc import build_fsmc
from .peripherals.gpio import GpioBus, build_gpio
from .peripherals.i2c import build_i2c
from .peripherals.misc import build_misc
from .peripherals.rcc import build_rcc
from .peripherals.spi import build_spi
from .peripherals.sw_spi import build_software_spi
from .peripherals.timer import build_timer
from .peripherals.usart import build_usart
from .peripherals.usb import build_usb
from .svd import Device as SvdDevice
from .util import parse_int, parse_pin

log = logging.getLogger(__name__)

#: Factories tried in order. The first non-None result wins.
FACTORIES = [
    build_gpio,
    build_rcc,
    build_exti,
    build_usart,
    build_spi,
    build_i2c,
    build_dma,
    build_fsmc,
    build_timer,
    build_crypto,
    build_usb,
    build_misc,
]

CPUID = {
    "cortex-m3": 0x412F_C231,
    "cortex-m4": 0x410F_C241,
    "cortex-m7": 0x411F_C271,
    "cortex-m33": 0x410F_D213,
}

#: DBGMCU_IDCODE device IDs, by SVD name prefix.
DEVICE_IDS = {
    "STM32F100": 0x0420,
    "STM32F101": 0x0414,
    "STM32F102": 0x0412,
    "STM32F103": 0x0410,
    "STM32F105": 0x0418,
    "STM32F107": 0x0418,
    "STM32F401": 0x0423,
    "STM32F405": 0x0413,
    "STM32F407": 0x0413,
    "STM32F411": 0x0431,
    "STM32F412": 0x0441,
    "STM32F429": 0x0419,
    "STM32F446": 0x0421,
}

#: ARM debug components in the private peripheral bus (ITM, DWT, FPB, TPIU).
#: Firmware touches them routinely -- startup code disables the flash-patch
#: unit before self-testing the CRC, for instance. Most are plain storage, but
#: DWT.CYCCNT and the ITM stimulus ports have real behaviour firmware waits on;
#: see :mod:`.peripherals.coredebug`.

#: Peripherals we always own regardless of what the SVD says, because the SVD
#: models of them are inconsistent between files or split across fragments.
SVD_PERIPHERALS_TO_SKIP = {
    "NVIC", "NVIC_STIR", "STK", "SCB", "SCB_ACTRL", "SYSTICK",
    "FPU", "FPU_CPACR", "MPU", "CORE_DEBUG", "ITM", "TPIU", "DWT",
    # OTG_FS is one core split across four SVD entries, and the FIFO windows
    # are in none of them. `OtgFs` owns the whole aperture; see peripherals/usb.py.
    "OTG_FS_HOST", "OTG_FS_DEVICE", "OTG_FS_PWRCLK",
}


class Machine:
    """A configured STM32: CPU core state, peripherals and attached devices."""

    def __init__(self, config: Config, svd: SvdDevice):
        self.config = config
        self.svd = svd
        self.family = config.family
        self.hclk = config.cpu.hclk or 72_000_000

        self.gpio = GpioBus()
        self.devices = DeviceRegistry()
        self.bus = PeripheralBus()

        self.nvic = Nvic(
            config.vector_table,
            prio_bits=svd.nvic_prio_bits,
            has_fpu=bool(config.cpu.fpu),
        )
        self.nvic.irq_names = svd.irq_names()
        self.systick = SysTick(self.nvic, config.peripherals.systick_period)
        self.scb = Scb(self.nvic, cpuid=CPUID.get(config.cpu.core or "", 0x410F_C241))
        self.exti_cr = None
        self.software_spi: list = []
        #: DMA controllers, for dma_kick. Filled in by build().
        self.dma: list = []
        self.idcode = self._compute_idcode()
        self.framebuffers = {}

    def _compute_idcode(self) -> int:
        exact = self.config.mcu_info.get("idcode")
        if exact is not None:
            return parse_int(exact)
        name = (self.svd.name or "").upper()
        for prefix, dev_id in DEVICE_IDS.items():
            if name.startswith(prefix):
                return (0x1000 << 16) | dev_id  # revision 0x1000
        return 0x1000_0413

    # -- construction -------------------------------------------------------

    def build(self) -> None:
        """Instantiate every peripheral. Devices must already be registered."""
        config = self.config
        bus = self.bus
        disabled = {n.upper() for n in config.peripherals.disable}

        svd_peripherals = sorted(self.svd.peripherals.values(), key=lambda p: p.base)
        bus.add_debug_info(svd_peripherals)

        # EXTI's source mux must exist before EXTI itself can reference it.
        for svd_p in svd_peripherals:
            ctx = self._context(svd_p)
            cr = build_exti_cr(ctx)
            if cr is not None:
                self.exti_cr = cr
                bus.add(cr)

        claimed = {p.name for p in bus}
        for svd_p in svd_peripherals:
            name = svd_p.name
            if name in claimed or name.upper() in SVD_PERIPHERALS_TO_SKIP:
                continue
            if SCS_BASE <= svd_p.base < SCS_BASE + SCS_SIZE:
                continue  # we serve the whole System Control Space ourselves

            ctx = self._context(svd_p)

            if name.upper() in disabled:
                bus.add(StubPeripheral(name, svd_p.base, max(svd_p.size, 4), svd_p))
                log.info("%s disabled by config", name)
                continue

            periph = None
            for factory in FACTORIES:
                periph = factory(ctx)
                if periph is not None:
                    break
            if periph is None:
                periph = GenericPeripheral(name, svd_p.base, max(svd_p.size, 4), svd_p)
            bus.add(periph)

        # The Cortex-M core block.
        bus.add(SystemControlSpace(self.nvic, self.systick, self.scb))

        for periph in build_core_debug(bus):
            bus.add(periph)

        # Software SPI buses are pure GPIO constructs, not SVD peripherals.
        self.software_spi = build_software_spi(config, self.gpio, self.devices)

        self._apply_pin_config()
        bus.finish()
        from .peripherals.dma import DmaBase

        self.dma = [p for p in bus if isinstance(p, DmaBase)]

        implemented = sum(1 for p in bus if not isinstance(p, GenericPeripheral))
        log.debug(
            "machine built: %d peripherals (%d modelled, %d generic)",
            len(list(bus)), implemented, len(list(bus)) - implemented,
        )

    def _context(self, svd_p) -> PeripheralContext:
        return PeripheralContext(
            name=svd_p.name,
            base=svd_p.base,
            size=svd_p.size,
            svd=svd_p,
            config=self.config,
            family=self.family,
            devices=self.devices,
            gpio=self.gpio,
            machine=self,
        )

    def _apply_pin_config(self) -> None:
        for entry in self.config.peripherals.pins:
            port, pin = parse_pin(entry.pin)
            if entry.name:
                self.gpio.names[(port, pin)] = entry.name
            if entry.level is not None:
                self.gpio.force(port, pin, entry.level)
                log.debug(
                    "pin %s forced %s", self.gpio.label(port, pin), "high" if entry.level else "low"
                )

    def dma_kick(self, sys) -> None:
        """A peripheral's DMA request or data just changed: let every armed
        DMA channel move what it now can, rather than wait for the next pump.
        """
        for controller in self.dma:
            if controller.armed:
                controller.service(sys)

    # -- lookup -------------------------------------------------------------

    def peripheral(self, name: str) -> Peripheral | None:
        return self.bus.get(name)

    @property
    def mmio_ranges(self) -> list[tuple[int, int]]:
        """Address ranges to hand to Unicorn's MMIO mapping.

        Covers the peripheral block and its bit-band alias, the external memory
        banks, the SRAM bit-band alias, and the private peripheral bus.
        """
        return [
            (0x2200_0000, 0x2400_0000),  # SRAM bit-band alias
            (0x4000_0000, 0xB000_0000),  # peripherals, their alias, FSMC banks
            (0xE000_0000, 0xE100_0000),  # SCS, DBGMCU, debug components
        ]

# SPDX-License-Identifier: GPL-3.0-or-later
"""Board configuration: YAML schema plus the MCU database.

A board file describes the emulated machine. The minimum is an MCU part number
and a firmware image::

    mcu: stm32f103c8
    regions:
      - name: FLASH
        load: firmware.bin

Everything else (memory map, SVD file, core type, peripheral variants) is
filled in from ``data/devices.yaml``, and every field of it can be overridden.
"""

from __future__ import annotations

import logging
from collections.abc import Sequence
from pathlib import Path
from typing import Annotated, Any, Literal

import yaml
from pydantic import BaseModel, BeforeValidator, ConfigDict, Field, model_validator

from .util import parse_int

log = logging.getLogger(__name__)

DATA_DIR = Path(__file__).parent / "data"
DEVICE_DB_PATH = DATA_DIR / "devices.yaml"

#: Ints written as ``0x4000_0000``, ``64K``, ``2M`` or plain decimal.
IntLike = Annotated[int, BeforeValidator(parse_int)]


def _coerce_bytes(v: Any) -> Any:
    """Accept ``[0x70, 0x47]``, ``"7047"`` or ``"70 47"`` for byte blobs."""
    if isinstance(v, (bytes, bytearray)):
        return bytes(v)
    if isinstance(v, str):
        return bytes.fromhex(v.replace(" ", "").replace("_", ""))
    if isinstance(v, list):
        return bytes(parse_int(x) & 0xFF for x in v)
    return v


BytesLike = Annotated[bytes, BeforeValidator(_coerce_bytes)]


class Base(BaseModel):
    model_config = ConfigDict(extra="forbid")


class PathResolver:
    """How a device turns a config path into a real one.

    Reads search the whole `extends` chain, so a shared board can reference an
    image sitting beside itself. Writes always land next to the board file that
    was actually loaded, which is where you want output.
    """

    def __init__(self, base_dir: str | Path, search_dirs: Sequence[str | Path] = ()):
        self.base_dir = Path(base_dir)
        self.search_dirs = [Path(d) for d in search_dirs]

    @classmethod
    def from_config(cls, config: "Config") -> "PathResolver":
        return cls(config.base_dir, config.search_dirs)

    def resolve(self, name: str | Path) -> Path:
        p = Path(name)
        if p.is_absolute():
            return p
        for root in [self.base_dir, *self.search_dirs]:
            candidate = root / p
            if candidate.exists():
                return candidate
        return Path.cwd() / p

    def output(self, name: str | Path) -> Path:
        p = Path(name)
        return p if p.is_absolute() else self.base_dir / p


# --------------------------------------------------------------------------
# Memory
# --------------------------------------------------------------------------


class RegionConfig(Base):
    name: str
    start: IntLike | None = None
    size: IntLike | None = None
    load: str | None = None
    #: Skip this many bytes of the loaded file before writing it to `start`.
    load_offset: IntLike = 0
    #: Any of "r", "w", "x". Firmware flash is often mapped read-only to catch
    #: stray writes; default is permissive so misbehaving firmware still runs.
    permissions: str = "rwx"
    #: Byte to prefill the region with (flash erases to 0xFF).
    fill: IntLike | None = None


class PatchConfig(Base):
    start: IntLike
    data: BytesLike | None = None
    #: Convenience: `nop: 2` writes N NOP instructions; `ret: true` writes `bx lr`.
    ret: bool = False
    nop: int = 0
    comment: str = ""

    @model_validator(mode="after")
    def _resolve(self) -> PatchConfig:
        if self.ret:
            object.__setattr__(self, "data", b"\x70\x47")  # bx lr
        elif self.nop:
            object.__setattr__(self, "data", b"\x00\xbf" * self.nop)  # nop
        if not self.data:
            raise ValueError("patch needs one of: data, ret, nop")
        return self


# --------------------------------------------------------------------------
# CPU
# --------------------------------------------------------------------------


class CpuConfig(Base):
    #: SVD file name (looked up in ./svd and next to the config) or full path.
    svd: str | None = None
    family: Literal["f1", "f4"] | None = None
    core: Literal["cortex-m3", "cortex-m4", "cortex-m7", "cortex-m33"] | None = None
    fpu: bool | None = None
    #: Where the vector table lives. Defaults to the start of the flash region.
    vector_table: IntLike | None = None
    #: Initial PC/SP override; by default they come from the vector table.
    reset_pc: IntLike | None = None
    initial_sp: IntLike | None = None
    #: Reported core clock, used to convert timer periods into instruction counts.
    hclk: IntLike | None = None
    #: Mirror flash at address 0, as the silicon does when booting from flash
    #: (BOOT0 low). Off by default: without the mirror a null-pointer access
    #: raises a warning and is easy to spot, which is usually what you want
    #: while reverse-engineering. Turn it on when you need the firmware to see
    #: exactly what it would see on the real part.
    alias_flash_at_zero: bool = False
    #: ELF (or `nm` listing) to name addresses with in faults, stack dumps and
    #: disassembly. Costs nothing at run time -- it is only consulted when
    #: something is printed.
    symbols: str | None = None


# --------------------------------------------------------------------------
# Internal peripherals
# --------------------------------------------------------------------------


class SoftwareSpiConfig(Base):
    """Bit-banged SPI implemented by firmware toggling GPIO pins directly."""

    name: str
    cs: str
    clk: str
    mosi: str | None = None
    miso: str | None = None
    #: Sample on rising (False) or falling (True) clock edge.
    cpol: bool = False
    cpha: bool = False
    bits: int = 8


class PinConfig(Base):
    """Force a GPIO input pin to a fixed level, or name it for tracing."""

    pin: str
    level: bool | None = None
    name: str = ""


class AdcConfig(Base):
    """What each ADC input reads.

    The channel is taken from SQR3's first sequence slot, so this works for the
    usual "select one channel, convert, read DR" pattern.
    """

    peripheral: str = "ADC1"
    #: channel number -> 12-bit reading.
    channels: dict[int, IntLike] = Field(default_factory=dict)
    #: Reading for any channel not listed. Mid-scale by default.
    default: IntLike = 0x800


class PowerConfig(Base):
    """The self-latching power circuit found on battery-powered handhelds.

    The button only starts the board; a MOSFET then holds the regulator on
    while the MCU drives `hold_pin`. Releasing that pin is how the firmware
    switches the device off, so without this declaration a "power off" looks
    like nothing happening at all.
    """

    #: Pin the firmware drives to keep its own power on, e.g. "PA4".
    hold_pin: str | None = None
    #: Level that means "keep running". Releasing to the other level is off.
    #: The pin only counts once the firmware has driven it to this level at
    #: least once -- before that it is simply an unconfigured input, not a
    #: board that has switched itself off during boot.
    hold_level: bool = True
    #: Treat WFI with SCR.SLEEPDEEP set (Standby) as power-off too. This is
    #: what most firmware does immediately after releasing the hold pin.
    standby_is_off: bool = True


class PeripheralsConfig(Base):
    software_spi: list[SoftwareSpiConfig] = Field(default_factory=list)
    pins: list[PinConfig] = Field(default_factory=list)
    adc: list[AdcConfig] = Field(default_factory=list)
    #: Force SysTick to fire every N instructions instead of deriving it from
    #: the reload value. Useful when firmware programs an unrealistic reload.
    systick_period: IntLike | None = None
    #: Enable general-purpose timer emulation (TIM2..TIM14).
    timers: bool = True
    #: Peripherals to leave as inert read-as-zero stubs, by name.
    disable: list[str] = Field(default_factory=list)
    #: Self-latching power circuit, if the board has one.
    power: PowerConfig = Field(default_factory=lambda: PowerConfig())


# --------------------------------------------------------------------------
# External devices
# --------------------------------------------------------------------------


class SpiFlashConfig(Base):
    peripheral: str
    name: str = ""
    #: Chip-select pin, when several devices share one SPI bus (active low).
    cs_pin: str | None = None
    jedec_id: IntLike = 0xEF4016
    #: What 0x90 (manufacturer/device ID) and 0xAB (release power-down)
    #: report. Defaults to the Winbond/GigaDevice rule: the JEDEC capacity
    #: byte minus one (W25Q32, JEDEC EF4016, answers 0x15).
    device_id: IntLike | None = None
    size: IntLike = 0x400000
    file: str | None = None
    #: Persist writes back to `file` on exit.
    writeback: bool = False


class BusSpyConfig(Base):
    """A passive listener on a serial bus.

    `peripheral` is the bus name, not a pin: hardware SPI and I2C are
    modelled as controllers (`SPI1`, `I2C2`), so the MCU's pin mux does not
    come into it. A bit-banged bus is named in `peripherals.software_spi`
    and is attached to the same way.
    """

    peripheral: str
    name: str = ""
    #: Transactions kept before the oldest are dropped.
    capacity: int = 256
    #: Write each completed transaction here as it closes.
    file: str | None = None


class UsartProbeConfig(Base):
    peripheral: str
    name: str = ""
    #: Write everything received to this file as well as the log.
    file: str | None = None
    #: Feed these bytes to the firmware as if received on RX.
    input: BytesLike | None = None


class I2cEepromConfig(Base):
    peripheral: str
    name: str = ""
    #: 7-bit device address.
    address: IntLike = 0x50
    size: IntLike = 0x2000
    file: str | None = None
    #: Bytes of internal address the device expects (1 for 24C02, 2 for 24C64).
    #: With 1 byte and more than 256 bytes (24C04/08/16), the high address
    #: bits come from the device address, which then spans `address` ..
    #: `address + size/256 - 1`.
    addr_bytes: int = 2
    #: Write page size in bytes (8 for a 24C02, 16 for 24C04-16, 32 for a
    #: 24C64). A write that runs past the end of a page wraps to its start,
    #: as on the part. 0 leaves writes unbounded.
    page_size: int = 0
    writeback: bool = False


class DisplayReply(Base):
    cmd: IntLike
    data: BytesLike


class DisplayConfig(Base):
    """ILI9341-style TFT controller, on FSMC or SPI."""

    peripheral: str
    framebuffer: str
    name: str = ""
    #: For FSMC: which address bit distinguishes command from data cycles.
    cmd_addr_bit: IntLike = 0x2000
    #: For SPI: GPIO pin that selects data (high) vs command (low).
    dc_pin: str | None = None
    #: For SPI: chip-select pin, when several devices share the bus.
    cs_pin: str | None = None
    replies: list[DisplayReply] = Field(default_factory=list)
    #: Dummy bytes the controller clocks out after RAMRD (0x2E) before the first
    #: valid pixel byte. 1 for the ILI9341 over 4-line serial.
    read_dummy_bytes: IntLike = 1
    #: Whether the panel drives read data back at all. Several ST7789 wirings
    #: multiplex read data onto SDA and leave a separate MISO undriven, so a
    #: board can model a panel that simply does not answer 0x2E.
    read_supported: bool = True


class TouchscreenConfig(Base):
    """ADS7846/XPT2046 resistive touch controller."""

    peripheral: str
    framebuffer: str
    name: str = ""
    cs_pin: str | None = None
    swap_x_y: bool = False
    flip_x: bool = False
    flip_y: bool = False
    scale_down: int = 1
    #: Pin driven low while the panel is being touched.
    irq_pin: str | None = None


class LcdConfig(Base):
    """Print-head/panel driver reached over software SPI."""

    peripheral: str
    framebuffer: str
    name: str = ""
    cs_pin: str | None = None


class Lf125Config(Base):
    """A 125 kHz LF tag sitting in the reader's field.

    Modelled as ONE GPIO PIN, because that is all the firmware can see: the
    analogue front end demodulates the carrier and presents a digital level.
    There is no carrier, antenna or coil here and there does not need to be.

    `half_bit_cycles` is an OVERRIDE and normally stays 0: the bit rate is
    derived from the carrier the firmware programmed (EM4100 is 64 carrier
    cycles per bit, and the carrier period is TIM4.ARR+1), so all six
    LF bands work from one formula.  Pin it only to test the decoder
    against a rate the firmware did not choose.

    `present` false leaves the pin idle, which is how a "no card" run is
    expressed - and that is the half a read test must also assert.
    """

    pin: str = "PB5"
    #: 40-bit EM4100 id.  A string so a board can write it in hex.
    tag_id: str | int = "0x0102030405"
    present: bool = True
    half_bit_cycles: int = 0

    #: The tag's resonant frequency, in kHz.  A real LF tag answers the band it is
    #: cut for, so this decides which probe of a reader's carrier sweep wins.
    carrier_khz: float = 125.0
    #: How far off resonance the tag still answers, as a percentage of carrier_khz.
    #: The default separates the closest reader bands, 300/375 kHz, 22% apart.
    bandwidth_pct: float = 8.0
    #: Bit rate as the carrier divisor, "RF/N".  EM4100 is RF/64; SID and GID come
    #: in 64/50/40/32, all on the 125 kHz carrier.
    bit_rate_div: int = 64
    #: Which format the tag transmits: "em4100" (Manchester on a fixed
    #: half-bit grid) or "hid" (FSK - the bit is the PERIOD, RF/8 vs RF/10).
    #: The two are different waveform shapes, not different parameters of one.
    fmt: str = "em4100"

    #: REPLAY A CAPTURED ENVELOPE instead of synthesising one.  Path to a JSON
    #: file holding `widths`: alternating segment durations in TIM10 ticks
    #: (0.5 us), as captured from real hardware.
    #: Set, it overrides `fmt` and `tag_id` entirely.
    #:
    #: A REPLAY DOES NOT SCALE WITH THE CARRIER AND A SYNTHESISED TAG DOES.
    #: The generators above are written in CARRIER CYCLES, so retuning TIM4
    #: moves their bit period with it; a capture is a recording of real TIME
    #: and means nothing re-timed.  That is why this is a separate mode rather
    #: than another source of segments.
    widths_file: str = ""
    #: The level the FIRST width is held at.  A capture records durations, not
    #: polarity, so this is a CONVENTION - and the decoder settles it: get it
    #: wrong and the frame is refused rather than decoding to something wrong.
    widths_first_level: bool = True
    #: Which run to take when the file holds a `runs` list (a repeat capture)
    #: instead of a single `widths`.
    widths_run: int = 0
    name: str = ""


class BuzzerConfig(Base):
    """Piezo buzzer, driven either by bit-banging or by a timer's PWM output.

    Give it a `pin` when firmware toggles the pin itself, which is what the
    OpenKey board needs; give it `timer` and `channel` when firmware programs a
    capture/compare channel and lets the hardware generate the square wave.
    The two are genuinely different mechanisms -- one is measured from the
    pin, the other is read out of the timer's registers -- so the board has to
    say which it is rather than the emulator guessing.
    """

    pin: str | None = None
    name: str = ""
    #: Play the beeps through the sound card. Off makes them log-only.
    sound: bool = True
    #: Timer driving this buzzer in PWM mode, e.g. ``TIM3``.
    timer: str | None = None
    #: Capture/compare channel on that timer, 1-4.
    channel: int = 1

    @model_validator(mode="after")
    def _check_source(self) -> "BuzzerConfig":
        if not self.pin and not self.timer:
            raise ValueError("buzzer needs either a pin: or a timer: and channel:")
        if self.pin and self.timer:
            raise ValueError(
                "buzzer has both pin: and timer:; a buzzer is driven one way "
                "or the other, so declare only the one this board uses"
            )
        if self.timer and not 1 <= self.channel <= 4:
            raise ValueError(f"buzzer channel must be 1-4, got {self.channel}")
        return self


class Mfrc522Config(Base):
    """MFRC522-class 13.56 MHz reader, optionally with a card in the field."""

    peripheral: str
    name: str = ""
    cs_pin: str | None = None
    #: NRSTPD / reset pin, active low.
    reset_pin: str | None = None
    #: What VersionReg (0x37) reports. 0x91 = v1.0, 0x92 = v2.0.
    version: IntLike = 0x92
    #: Card UID as hex ("04a1b2c3") -- 4 or 7 bytes. Omit for an empty field.
    uid: BytesLike | None = None
    atqa: IntLike = 0x0004
    sak: IntLike = 0x08
    #: Whether the card starts in the field.
    card_present: bool = True
    #: Mifare Classic key A per sector, hex, keyed by sector number:
    #: `keys_a: {0: "a0a1a2a3a4a5"}`.  Unlisted sectors use `key_default`.
    keys_a: dict[int, BytesLike] = {}
    #: Key B per sector, same shape.
    keys_b: dict[int, BytesLike] = {}
    #: The key every unlisted sector uses.  ffffffffffff is the factory value.
    #: NOTE the default is real BYTES, not the hex string: pydantic does not
    #: run BytesLike's validator on a DEFAULT value, only on one supplied in
    #: a board file, so a str default reaches bytes() unconverted.
    key_default: BytesLike = bytes([0xFF]) * 6


class KeypadKeyConfig(Base):
    """One key of a diode matrix.

    A key bridges two lines through a series diode, so the *direction* matters:
    ``drive``/``sense`` and its reverse are two different keys. A key wired
    straight to ground instead uses ``ground``.
    """

    key: int
    drive: str | None = None
    sense: str | None = None
    ground: str | None = None
    name: str = ""

    @model_validator(mode="after")
    def _check(self) -> KeypadKeyConfig:
        if self.ground:
            if self.drive or self.sense:
                raise ValueError(f"key {self.key}: `ground` cannot be combined with drive/sense")
        elif not (self.drive and self.sense):
            raise ValueError(f"key {self.key}: needs either `ground`, or both `drive` and `sense`")
        return self


class KeypadConfig(Base):
    """A diode-matrix keypad on open-drain, pulled-up GPIO lines."""

    name: str = "keypad"
    lines: list[str]
    keys: list[KeypadKeyConfig] = Field(default_factory=list)
    #: Key pressed at reset, for scripted runs.
    pressed: int | None = None
    #: Hold an interactive press for at least this many virtual cycles, so a
    #: quick click cannot land between two firmware scans and be missed. The
    #: default covers a few scan periods on a typical handheld.
    min_hold: IntLike = 750_000
    #: Optional physical arrangement for the GUI: a list of rows. Each entry is
    #: a matrix key id, `null` for a gap, or a pin name like "PA0" for a button
    #: wired straight to a GPIO rather than into the matrix (a power key, say).
    #: Keys left out of the layout are shown afterwards in a plain grid, so
    #: nothing becomes unreachable.
    layout: list[list[int | str | None]] = Field(default_factory=list)


class ExtDevicesConfig(Base):
    spi_flash: list[SpiFlashConfig] = Field(default_factory=list)
    usart_probe: list[UsartProbeConfig] = Field(default_factory=list)
    bus_spy: list[BusSpyConfig] = Field(default_factory=list)
    i2c_eeprom: list[I2cEepromConfig] = Field(default_factory=list)
    display: list[DisplayConfig] = Field(default_factory=list)
    touchscreen: list[TouchscreenConfig] = Field(default_factory=list)
    lcd: list[LcdConfig] = Field(default_factory=list)
    keypad: list[KeypadConfig] = Field(default_factory=list)
    mfrc522: list[Mfrc522Config] = Field(default_factory=list)
    buzzer: list[BuzzerConfig] = Field(default_factory=list)
    lf125: list[Lf125Config] = Field(default_factory=list)


# --------------------------------------------------------------------------
# Framebuffers
# --------------------------------------------------------------------------


class FramebufferConfig(Base):
    name: str
    width: int
    height: int
    mode: Literal["rgb565", "rgb888", "gray8", "mono"] = "rgb565"
    #: Show a live window (needs pygame).
    window: bool = False
    #: Write a PNG here when emulation stops.
    image: str | None = None
    #: Shrink the live window by this factor (large panels don't fit on screen).
    window_scale: int = 1


# --------------------------------------------------------------------------
# Top level
# --------------------------------------------------------------------------


class Config(Base):
    #: One or more board files to inherit from, relative to this file. Later
    #: entries win over earlier ones, and this file wins over all of them.
    extends: str | list[str] | None = None
    mcu: str | None = None
    cpu: CpuConfig = Field(default_factory=CpuConfig)
    regions: list[RegionConfig] = Field(default_factory=list)
    patches: list[PatchConfig] = Field(default_factory=list)
    peripherals: PeripheralsConfig = Field(default_factory=PeripheralsConfig)
    devices: ExtDevicesConfig = Field(default_factory=ExtDevicesConfig)
    framebuffers: list[FramebufferConfig] = Field(default_factory=list)

    #: Directory the config was loaded from; relative paths resolve against it.
    base_dir: Path = Field(default_factory=Path.cwd, exclude=True)
    #: Directories to search for relative paths: this file's, then those of
    #: every file it extends. Lets a shared board file reference an image
    #: sitting next to itself.
    search_dirs: list[Path] = Field(default_factory=list, exclude=True)
    #: Merged entry from the MCU database.
    mcu_info: dict[str, Any] = Field(default_factory=dict, exclude=True)

    # -- path helpers ------------------------------------------------------

    def resolve_path(self, name: str | Path) -> Path:
        """Resolve a config-relative path.

        Searched in order: this board's directory, the directory of each file
        it extends, then the CWD.
        """
        p = Path(name)
        if p.is_absolute():
            return p
        for root in [self.base_dir, *self.search_dirs]:
            candidate = root / p
            if candidate.exists():
                return candidate
        return Path.cwd() / p

    def find_svd(self, name: str) -> Path:
        """Locate an SVD by bare name (``STM32F407``) or path."""
        p = Path(name)
        candidates = [p] if p.is_absolute() else []
        stems = [name] if name.lower().endswith(".svd") else [f"{name}.svd", name]
        # The inherited files' directories too, in the order every other path
        # is resolved: an SVD shipped beside a shared board definition
        # (`extends:`) was otherwise only found from the including board's
        # own folder.
        roots = (self.base_dir, *self.search_dirs, Path.cwd(), PROJECT_SVD_DIR, DATA_DIR / "svd")
        for root in dict.fromkeys(roots):
            for stem in stems:
                candidates.append(root / stem)
                candidates.append(root / "svd" / stem)
        for c in candidates:
            if c.is_file():
                return c
        raise FileNotFoundError(
            f"could not find SVD {name!r}; looked in {self.base_dir}, {Path.cwd()} "
            f"and {PROJECT_SVD_DIR}. Download it with "
            f"`python tools/fetch_svd.py {p.stem}`."
        )

    @property
    def family(self) -> str:
        fam = self.cpu.family or self.mcu_info.get("family")
        if not fam:
            raise ValueError("cpu.family is unset and no mcu was given")
        return fam

    @property
    def vector_table(self) -> int:
        if self.cpu.vector_table is not None:
            return self.cpu.vector_table
        flash = self.flash_region
        if flash is None or flash.start is None:
            raise ValueError("cpu.vector_table is unset and no flash region was found")
        return flash.start

    @property
    def flash_region(self) -> RegionConfig | None:
        for r in self.regions:
            if r.name.upper().startswith(("FLASH", "ROM")):
                return r
        return self.regions[0] if self.regions else None


# The repository's svd/ directory, when running from a source checkout.
PROJECT_SVD_DIR = Path(__file__).resolve().parent.parent.parent / "svd"


# --------------------------------------------------------------------------
# MCU database
# --------------------------------------------------------------------------


def load_device_db() -> dict[str, Any]:
    with open(DEVICE_DB_PATH, encoding="utf-8") as f:
        return yaml.safe_load(f)


def lookup_mcu(part: str) -> dict[str, Any]:
    """Return the merged (family-defaults + part) description for an MCU."""
    db = load_device_db()
    key = part.lower().replace("-", "").replace("_", "")
    devices = db["devices"]
    entry = devices.get(key)
    if entry is None:
        # Allow a prefix match so `stm32f103c8t6` finds `stm32f103c8`.
        matches = sorted((k for k in devices if key.startswith(k)), key=len, reverse=True)
        if not matches:
            raise KeyError(
                f"unknown MCU {part!r}. Known parts: {', '.join(sorted(devices))}"
            )
        entry = devices[matches[0]]
        key = matches[0]

    family = entry["family"]
    merged: dict[str, Any] = dict(db["defaults"][family])
    merged.update(entry)
    merged["part"] = key
    for field_name in ("flash", "ram", "ccm", "system_memory_size", "backup_sram_size"):
        if field_name in merged and merged[field_name] is not None:
            merged[field_name] = parse_int(merged[field_name])
    return merged


def default_regions(info: dict[str, Any]) -> list[RegionConfig]:
    """Build the standard memory map for an MCU from its database entry."""
    regions = [
        RegionConfig(
            name="FLASH",
            start=parse_int(info["flash_base"]),
            size=info["flash"],
            fill=0xFF,
        ),
        RegionConfig(name="SRAM", start=parse_int(info["ram_base"]), size=info["ram"]),
    ]
    ccm = info.get("ccm")
    if ccm:
        regions.append(
            RegionConfig(name="CCM", start=parse_int(info["ccm_base"]), size=ccm)
        )
    sysmem = info.get("system_memory_size")
    if sysmem:
        regions.append(
            RegionConfig(
                name="SYSTEM",
                start=parse_int(info["system_memory_base"]),
                size=sysmem,
                fill=0xFF,
            )
        )
    return regions


# --------------------------------------------------------------------------
# Loading
# --------------------------------------------------------------------------


def _read_yaml(path: Path) -> dict[str, Any]:
    with open(path, encoding="utf-8") as f:
        raw = yaml.safe_load(f) or {}
    if not isinstance(raw, dict):
        raise ValueError(f"{path}: top level of a board config must be a mapping")
    return raw


def _deep_merge(base: dict[str, Any], override: dict[str, Any]) -> dict[str, Any]:
    """Merge `override` onto `base`. Mappings merge recursively; anything else
    (including lists) is replaced outright, so a board can restate a device or
    pin list without inheriting stale entries."""
    out = dict(base)
    for key, value in override.items():
        if isinstance(value, dict) and isinstance(out.get(key), dict):
            out[key] = _deep_merge(out[key], value)
        else:
            out[key] = value
    return out


def _load_raw_with_extends(
    path: Path, seen: list[Path] | None = None
) -> tuple[dict[str, Any], list[Path]]:
    """Resolve an `extends:` chain into one merged mapping.

    Returns the merged data and the directories of every inherited file, so
    relative paths in a shared board still resolve.
    """
    seen = seen or []
    if path in seen:
        chain = " -> ".join(p.name for p in [*seen, path])
        raise ValueError(f"circular `extends` in board configs: {chain}")
    seen = [*seen, path]

    raw = _read_yaml(path)
    parents = raw.pop("extends", None)
    if not parents:
        return raw, []
    if isinstance(parents, str):
        parents = [parents]

    merged: dict[str, Any] = {}
    dirs: list[Path] = []
    for parent in parents:
        parent_path = (path.parent / parent).resolve()
        if not parent_path.is_file():
            raise FileNotFoundError(
                f"{path.name}: `extends` target not found: {parent_path}"
            )
        parent_raw, parent_dirs = _load_raw_with_extends(parent_path, seen)
        merged = _deep_merge(merged, parent_raw)
        dirs.extend([parent_path.parent, *parent_dirs])

    return _deep_merge(merged, raw), dirs


def load_config(path: str | Path) -> Config:
    """Load a board YAML (following `extends:`) and merge in MCU defaults."""
    path = Path(path).resolve()
    raw, inherited_dirs = _load_raw_with_extends(path)

    config = Config.model_validate(raw)
    config.base_dir = path.parent
    # De-duplicate while preserving order.
    config.search_dirs = list(dict.fromkeys(inherited_dirs))
    apply_mcu_defaults(config)
    return config


def apply_mcu_defaults(config: Config) -> Config:
    """Fill unset CPU/memory fields from the MCU database. Idempotent."""
    if config.mcu:
        info = lookup_mcu(config.mcu)
        config.mcu_info = info
        config.cpu.family = config.cpu.family or info["family"]
        config.cpu.core = config.cpu.core or info["core"]
        if config.cpu.fpu is None:
            config.cpu.fpu = info["fpu"]
        config.cpu.svd = config.cpu.svd or info["svd"]
        if config.cpu.hclk is None:
            config.cpu.hclk = parse_int(info.get("default_hclk", 72_000_000))

        # Merge declared regions onto the stock memory map, matching by name so
        # a board can say `- name: FLASH  load: fw.bin` and keep the DB size.
        stock = {r.name.upper(): r for r in default_regions(info)}
        merged: list[RegionConfig] = []
        for r in config.regions:
            base = stock.pop(r.name.upper(), None)
            if base is not None:
                if r.start is None:
                    r.start = base.start
                if r.size is None:
                    r.size = base.size
                if r.fill is None:
                    r.fill = base.fill
            merged.append(r)
        merged.extend(stock.values())
        merged.sort(key=lambda r: r.start or 0)
        config.regions = merged

    if config.cpu.fpu is None:
        config.cpu.fpu = config.cpu.core in ("cortex-m4", "cortex-m7")
    if config.cpu.hclk is None:
        config.cpu.hclk = 72_000_000

    missing = [r.name for r in config.regions if r.start is None or r.size is None]
    if missing:
        raise ValueError(
            f"regions {missing} need an explicit start and size "
            f"(or an `mcu:` entry that supplies them)"
        )
    return config

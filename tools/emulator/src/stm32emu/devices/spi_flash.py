# SPDX-License-Identifier: GPL-3.0-or-later
"""SPI NOR flash (Winbond W25Qxx / generic 25-series).

Boards commonly hang a serial flash off SPI for fonts, graphics and settings.
Because SPI is full duplex the device is a streaming state machine: each byte
the firmware clocks out advances the command, and the byte returned is
whatever the device happens to be presenting at that instant. Getting that
lockstep right is what makes reads work at all.
"""

from __future__ import annotations

import logging
import os
import shutil
from pathlib import Path
from typing import TYPE_CHECKING

from ..config import SpiFlashConfig
from .base import SerialDevice

if TYPE_CHECKING:
    from ..config import PathResolver
    from ..system import System

log = logging.getLogger(__name__)

# Commands
CMD_WRITE_ENABLE = 0x06
CMD_WRITE_DISABLE = 0x04
CMD_READ_STATUS1 = 0x05
CMD_READ_STATUS2 = 0x35
CMD_WRITE_STATUS = 0x01
CMD_PAGE_PROGRAM = 0x02
CMD_SECTOR_ERASE = 0x20
CMD_BLOCK_ERASE_32K = 0x52
CMD_BLOCK_ERASE_64K = 0xD8
CMD_CHIP_ERASE_60 = 0x60
CMD_CHIP_ERASE_C7 = 0xC7
CMD_READ = 0x03
CMD_FAST_READ = 0x0B
CMD_JEDEC_ID = 0x9F
CMD_MANUF_ID = 0x90
CMD_RELEASE_POWERDOWN = 0xAB
CMD_POWERDOWN = 0xB9
CMD_ENABLE_RESET = 0x66
CMD_RESET = 0x99

CMD_NAMES = {
    CMD_WRITE_ENABLE: "WREN", CMD_WRITE_DISABLE: "WRDI",
    CMD_READ_STATUS1: "RDSR1", CMD_READ_STATUS2: "RDSR2",
    CMD_WRITE_STATUS: "WRSR", CMD_PAGE_PROGRAM: "PP",
    CMD_SECTOR_ERASE: "SE", CMD_BLOCK_ERASE_32K: "BE32",
    CMD_BLOCK_ERASE_64K: "BE64", CMD_CHIP_ERASE_60: "CE",
    CMD_CHIP_ERASE_C7: "CE", CMD_READ: "READ", CMD_FAST_READ: "FAST_READ",
    CMD_JEDEC_ID: "JEDEC_ID", CMD_MANUF_ID: "MANUF_ID",
    CMD_RELEASE_POWERDOWN: "RELEASE_PD", CMD_POWERDOWN: "PD",
    CMD_ENABLE_RESET: "ENRST", CMD_RESET: "RST",
}

#: Commands that take a 3-byte address.
ADDRESSED = {
    CMD_READ, CMD_FAST_READ, CMD_PAGE_PROGRAM,
    CMD_SECTOR_ERASE, CMD_BLOCK_ERASE_32K, CMD_BLOCK_ERASE_64K,
}

PAGE_SIZE = 256
SECTOR_SIZE = 4096


def private_copy(path: Path, writeback: bool) -> Path:
    """This job's own copy of an image it may change (see tools/runjobs.py)."""
    folder = os.environ.get("STM32EMU_FLASH_DIR")
    if not folder or not (writeback or "scratch" in path.name.lower()):
        return path
    mine = Path(folder) / path.name
    if not mine.exists():
        seed = Path(os.environ.get("STM32EMU_FLASH_SEED") or path)
        if seed.is_file():
            mine.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(seed, mine)
    return mine


class SpiFlash(SerialDevice):
    FRAMED_BY_CHIP_SELECT = True

    def __init__(self, config: SpiFlashConfig, paths: "PathResolver"):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or "SPI flash"
        self.size = config.size
        self.jedec_id = config.jedec_id
        self.device_id = (config.device_id if config.device_id is not None
                          else ((self.jedec_id & 0xFF) - 1) & 0xFF)
        self.path: Path | None = None
        if self.size > 1 << 24:
            log.warning("%s: size 0x%x is beyond what 3-byte addressing reaches "
                        "(16 MB); 4-byte address commands are not modelled, so "
                        "the top 0x%x bytes cannot be read", self.name, self.size,
                        self.size - (1 << 24))
        capacity = 1 << (self.jedec_id & 0xFF) if 0 < (self.jedec_id & 0xFF) < 32 else 0
        if capacity and capacity != self.size:
            log.warning("%s: JEDEC ID 0x%06x describes a %d KiB part but size is "
                        "%d KiB", self.name, self.jedec_id, capacity // 1024,
                        self.size // 1024)

        self.data = bytearray(b"\xff" * self.size)
        if config.file:
            path = private_copy(paths.resolve(config.file), config.writeback)
            self.path = path
            if path.is_file():
                content = path.read_bytes()
                if len(content) > self.size:
                    log.warning(
                        "%s: image is 0x%x bytes, larger than the configured size 0x%x",
                        self.name, len(content), self.size,
                    )
                self.data[: len(content)] = content[: self.size]
                log.info("%s: loaded %d KiB from %s", self.name, len(content) // 1024, path.name)
            else:
                log.warning("%s: %s does not exist, starting blank", self.name, path)

        self.selected = False
        self.write_enabled = False
        self.dirty = False
        self._reset_state()

    def _reset_state(self) -> None:
        self.command: int | None = None
        self.addr = 0
        self.addr_bytes_left = 0
        self.dummy_bytes_left = 0
        self.stream_pos = 0
        self.response: list[int] = []

    # -- snapshots ----------------------------------------------------------

    #: Attributes that make up the command state machine, as opposed to the
    #: contents of the chip.
    _STATE_FIELDS = (
        "selected", "write_enabled", "dirty", "command", "addr",
        "addr_bytes_left", "dummy_bytes_left", "stream_pos", "response",
    )

    def snapshot_state(self) -> dict:
        """The command state, plus the image only if firmware changed it.

        These images run to eight megabytes, and a snapshot that carried one
        every time would cost more to write than the boot it is meant to
        replace. An untouched chip is reloaded from its file when the board is
        built, so the snapshot only has to carry the difference -- which for a
        board that has merely *read* its flash is nothing at all.
        """
        state = {name: getattr(self, name) for name in self._STATE_FIELDS}
        state["data"] = bytes(self.data) if self.dirty else None
        return state

    def restore_state(self, data: dict) -> None:
        for name in self._STATE_FIELDS:
            if name in data:
                setattr(self, name, data[name])
        image = data.get("data")
        if image is not None:
            self.data[: len(image)] = image

    # -- SPI ----------------------------------------------------------------

    #: Commands that clear WEL when they complete -- which is at CS release.
    CLEARS_WEL = {CMD_PAGE_PROGRAM, CMD_WRITE_STATUS, CMD_SECTOR_ERASE,
                  CMD_BLOCK_ERASE_32K, CMD_BLOCK_ERASE_64K}

    def chip_select(self, sys: "System", selected: bool) -> None:
        if selected == self.selected:
            return
        self.selected = selected
        if not selected:
            # A program, erase or status write ends with WEL cleared, so the
            # next one needs its own WREN. Leaving it set let firmware that
            # forgets WREN work here and fail on a real part.
            if self.command in self.CLEARS_WEL:
                self.write_enabled = False
            self._reset_state()

    def next_miso(self, sys: "System") -> int | None:
        """What `xfer` will return for the next byte, whatever it is."""
        if self.command is None or self.addr_bytes_left or self.dummy_bytes_left:
            return 0xFF
        if self.command in (CMD_READ, CMD_FAST_READ):
            return self.data[(self.addr + self.stream_pos) % self.size]
        if self.command == CMD_PAGE_PROGRAM:
            return 0xFF
        return self.response[0] if self.response else 0xFF

    def xfer(self, sys: "System", value: int) -> int:
        value &= 0xFF

        if self.command is None:
            return self._begin_command(value)

        if self.addr_bytes_left:
            self.addr = (self.addr << 8) | value
            self.addr_bytes_left -= 1
            if self.addr_bytes_left == 0:
                self._address_complete()
            return 0xFF

        if self.dummy_bytes_left:
            self.dummy_bytes_left -= 1
            return 0xFF

        return self._data_phase(value)

    def _begin_command(self, value: int) -> int:
        self.command = value
        self.addr = 0
        self.stream_pos = 0
        self.response = []
        name = CMD_NAMES.get(value, f"0x{value:02x}")

        if value in ADDRESSED:
            self.addr_bytes_left = 3
            self.dummy_bytes_left = 1 if value == CMD_FAST_READ else 0
            return 0xFF

        if value == CMD_JEDEC_ID:
            self.response = [
                (self.jedec_id >> 16) & 0xFF,
                (self.jedec_id >> 8) & 0xFF,
                self.jedec_id & 0xFF,
            ]
        elif value == CMD_MANUF_ID:
            # Manufacturer, then DEVICE ID -- not the JEDEC capacity byte,
            # which is one higher on Winbond/GigaDevice parts.
            self.addr_bytes_left = 3
            self.response = [(self.jedec_id >> 16) & 0xFF, self.device_id]
        elif value == CMD_READ_STATUS1:
            # WIP is always clear: erase/program complete instantly.
            self.response = [0x02 if self.write_enabled else 0x00] * 64
        elif value == CMD_READ_STATUS2:
            self.response = [0x00] * 64
        elif value == CMD_WRITE_ENABLE:
            self.write_enabled = True
        elif value == CMD_WRITE_DISABLE:
            self.write_enabled = False
        elif value in (CMD_CHIP_ERASE_60, CMD_CHIP_ERASE_C7):
            if self.write_enabled:
                self.data[:] = b"\xff" * self.size
                self.dirty = True
                log.info("%s: chip erase", self.name)
            self.write_enabled = False
        elif value == CMD_RELEASE_POWERDOWN:
            self.response = [0xFF, 0xFF, 0xFF, self.device_id]
        elif value == CMD_RESET:
            # 0x99 after 0x66: a software reset, which drops WEL.
            self.write_enabled = False

        log.log(5, "%s: command %s", self.name, name)
        return 0xFF

    def _address_complete(self) -> None:
        cmd = self.command
        name = CMD_NAMES.get(cmd, f"0x{cmd:02x}")
        if cmd in (CMD_READ, CMD_FAST_READ):
            log.debug("%s: %s at 0x%06x", self.name, name, self.addr)
        elif cmd == CMD_SECTOR_ERASE:
            self._erase(self.addr, SECTOR_SIZE)
        elif cmd == CMD_BLOCK_ERASE_32K:
            self._erase(self.addr, 32 * 1024)
        elif cmd == CMD_BLOCK_ERASE_64K:
            self._erase(self.addr, 64 * 1024)
        elif cmd == CMD_PAGE_PROGRAM:
            log.debug("%s: page program at 0x%06x", self.name, self.addr)

    def _erase(self, addr: int, length: int) -> None:
        if not self.write_enabled:
            log.warning("%s: erase at 0x%06x without WREN, ignoring", self.name, addr)
            return
        # The chip ignores address bits above its size, so an address past the
        # end wraps -- a slice assignment past the end of a bytearray instead
        # *grew* the image, which was then written back and snapshotted.
        start = (addr % self.size) & ~(length - 1)
        length = min(length, self.size - start)
        self.data[start : start + length] = b"\xff" * length
        self.dirty = True
        self.write_enabled = False
        log.debug("%s: erased %d KiB at 0x%06x", self.name, length // 1024, start)

    def _data_phase(self, value: int) -> int:
        cmd = self.command

        if cmd in (CMD_READ, CMD_FAST_READ):
            offset = (self.addr + self.stream_pos) % self.size
            self.stream_pos += 1
            return self.data[offset]

        if cmd == CMD_PAGE_PROGRAM:
            if self.write_enabled:
                # Programming wraps within the page, and can only clear bits.
                page = self.addr & ~(PAGE_SIZE - 1)
                offset = page + ((self.addr + self.stream_pos) % PAGE_SIZE)
                if offset < self.size:
                    self.data[offset] &= value
                    self.dirty = True
            self.stream_pos += 1
            return 0xFF

        if self.response:
            return self.response.pop(0)
        return 0xFF

    # -- lifecycle ----------------------------------------------------------

    def finish(self, sys: "System") -> None:
        if self.config.writeback and self.dirty and self.path is not None:
            self.path.write_bytes(bytes(self.data))
            log.info("%s: wrote modified contents back to %s", self.name, self.path)

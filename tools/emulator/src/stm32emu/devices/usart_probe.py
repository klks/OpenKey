# SPDX-License-Identifier: GPL-3.0-or-later
"""USART probe: prints whatever the firmware transmits.

Often the single most useful device to attach -- firmware debug ``printf``
output tells you what the code thinks it is doing, which beats inferring it
from register traces.
"""

from __future__ import annotations

import logging
from collections import deque
from typing import TYPE_CHECKING

from ..config import UsartProbeConfig
from .base import SerialDevice

if TYPE_CHECKING:
    from ..config import PathResolver
    from ..system import System

log = logging.getLogger(__name__)


class UsartProbe(SerialDevice):
    def __init__(self, config: UsartProbeConfig, paths: "PathResolver"):
        self.config = config
        self.peripheral = config.peripheral
        self.name = config.name or f"{config.peripheral} probe"
        self.line = bytearray()
        self.received = bytearray()
        self.rx: deque[int] = deque(config.input or b"")
        self._file = None
        if config.file:
            path = paths.output(config.file)
            path.parent.mkdir(parents=True, exist_ok=True)
            self._file = open(path, "wb")
            log.info("%s: logging output to %s", self.name, path)

    def xfer(self, sys: "System", value: int) -> int:
        byte = value & 0xFF
        self.received.append(byte)
        if self._file is not None:
            self._file.write(bytes([byte]))

        if byte == 0x0A:  # newline
            self._flush_line()
        elif byte == 0x0D:
            pass  # swallow CR, the LF will flush
        else:
            self.line.append(byte)
            if len(self.line) >= 512:
                self._flush_line()
        return 0xFF

    def _flush_line(self) -> None:
        if not self.line:
            return
        text = self.line.decode("utf-8", errors="replace")
        log.info("[%s] %s", self.peripheral, text)
        self.line.clear()

    def rx_pending(self, sys: "System") -> bool:
        return bool(self.rx)

    def rx_byte(self, sys: "System") -> int:
        return self.rx.popleft() if self.rx else 0

    def finish(self, sys: "System") -> None:
        self._flush_line()
        if self._file is not None:
            self._file.close()
            self._file = None
        if self.received:
            log.info("%s: %d bytes transmitted in total", self.name, len(self.received))

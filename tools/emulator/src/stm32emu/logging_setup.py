# SPDX-License-Identifier: GPL-3.0-or-later
"""Log formatting.

Every line carries the virtual clock and current PC, because when you are
reading a register trace the question is always "when did this happen, and
what code did it". Rich supplies the colour when the output is a terminal.
"""

from __future__ import annotations

import logging
import os
import sys
from datetime import datetime
from pathlib import Path

from unicorn.arm_const import UC_ARM_REG_PC

#: Below DEBUG: per-access register traffic, pin toggles, protocol bytes.
TRACE = 5
logging.addLevelName(TRACE, "TRACE")

LEVELS = {
    0: logging.INFO,
    1: logging.DEBUG,
    2: TRACE,
    3: TRACE,
    4: TRACE,
}

_LEVEL_COLOURS = {
    "ERROR": "\033[91m",
    "WARNING": "\033[93m",
    "INFO": "\033[92m",
    "DEBUG": "\033[96m",
    "TRACE": "\033[94m",
}
_DIM = "\033[90m"
_RESET = "\033[0m"

_SHORT = {
    "ERROR": "ERROR",
    "WARNING": "WARN ",
    "INFO": "INFO ",
    "DEBUG": "DEBUG",
    "TRACE": "TRACE",
}


class EmulatorFormatter(logging.Formatter):
    """``[clk=00012345 pc=0x08000abc] INFO  message``"""

    def __init__(self, colour: bool = True):
        super().__init__()
        self.colour = colour
        #: Set by the CLI once the emulator exists.
        self.emulator = None
        #: Reading the PC from a Unicorn instance that has been finished with
        #: raises, and the raise is expensive -- roughly 40 ms once the process
        #: has built up a few emulators. Probing on every record then dominates
        #: logging: it cost the test suite 230 seconds. One failure is enough
        #: to stop asking.
        self._pc_unavailable = False

    def format(self, record: logging.LogRecord) -> str:
        cycles = 0
        pc = 0
        if self.emulator is not None:
            cycles = self.emulator.cycles
            if self._pc_unavailable:
                pc = self.emulator.stats.stop_pc
            else:
                try:
                    pc = self.emulator.uc.reg_read(UC_ARM_REG_PC)
                except Exception:
                    self._pc_unavailable = True
                    pc = self.emulator.stats.stop_pc

        level = _SHORT.get(record.levelname, record.levelname[:5].ljust(5))
        header = f"[clk={cycles:09d} pc=0x{pc:08x}]"
        message = record.getMessage()
        if record.exc_info:
            message += "\n" + self.formatException(record.exc_info)

        if self.colour:
            colour = _LEVEL_COLOURS.get(record.levelname, "")
            return f"{_DIM}{header}{_RESET} {colour}{level}{_RESET} {message}"
        return f"{header} {level} {message}"


class ExceptionFilter(logging.Filter):
    """Passes only records worth keeping in the exception log."""

    def filter(self, record: logging.LogRecord) -> bool:
        return record.levelno >= logging.WARNING or record.exc_info is not None


def run_key() -> str:
    """Identifier for one run: date, time and pid.

    The pid is what keeps two emulators started in the same second from
    writing over each other.
    """
    return f"{datetime.now():%Y%m%d-%H%M%S}-{os.getpid()}"


def add_file_logging(
    directory: str | Path = "logs", verbosity: int = 0, key: str | None = None
) -> tuple[Path, Path]:
    """Tee the log to ``<directory>/`` and return (log path, exception path).

    Two files per run: everything at the console's verbosity, and a second
    holding only warnings, errors and exceptions -- the latter with full
    tracebacks, which the console deliberately keeps short.
    """
    key = key or run_key()
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)

    log_path = directory / f"stm32emu-{key}.log"
    exc_path = directory / f"stm32emu-{key}.exceptions.log"
    plain = logging.Formatter(
        "%(asctime)s %(levelname)-5s %(name)s: %(message)s", datefmt="%H:%M:%S"
    )

    root = logging.getLogger()

    handler = logging.FileHandler(log_path, encoding="utf-8")
    handler.setFormatter(plain)
    handler.setLevel(LEVELS.get(min(verbosity, 4), TRACE))
    handler.set_name("stm32emu-file")
    root.addHandler(handler)

    exceptions = logging.FileHandler(exc_path, encoding="utf-8")
    exceptions.set_name("stm32emu-exceptions")
    exceptions.setFormatter(plain)
    exceptions.setLevel(logging.WARNING)
    exceptions.addFilter(ExceptionFilter())
    root.addHandler(exceptions)

    return log_path, exc_path


def setup_logging(verbosity: int = 0, colour: str = "auto") -> EmulatorFormatter:
    """Configure root logging and return the formatter, so the CLI can attach
    the emulator to it once it is built."""
    level = LEVELS.get(min(verbosity, 4), TRACE)

    use_colour = colour == "always" or (colour == "auto" and sys.stderr.isatty())
    formatter = EmulatorFormatter(colour=use_colour)

    handler = logging.StreamHandler(sys.stderr)
    handler.setFormatter(formatter)
    handler.set_name("stm32emu-console")

    root = logging.getLogger()
    # Close what this module installed before dropping it: clearing the list
    # alone leaked the log files an earlier add_file_logging had open. Only
    # our own handlers are closed -- someone else's (pytest's capture, say)
    # is theirs to close.
    for old in root.handlers:
        if (old.get_name() or "").startswith("stm32emu-"):
            try:
                old.close()
            except Exception:
                pass
    root.handlers.clear()
    root.addHandler(handler)
    root.setLevel(level)

    # Level 2 enables TRACE for peripherals; 3+ widens it to everything.
    if verbosity == 2:
        logging.getLogger("stm32emu.emulator").setLevel(logging.DEBUG)

    return formatter


def set_register_tracing(bus, verbosity: int) -> None:
    """Register-level read/write tracing kicks in at -vvv."""
    bus.trace_level = verbosity

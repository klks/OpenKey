# SPDX-License-Identifier: GPL-3.0-or-later
"""Boot once, then start from the snapshot.  Opt-in::

    from stm32emu.bootcache import boot
    boot(target, "keypad_scan_raw", max_instructions=2_500_000_000)

The key covers the machine as it stands before the boot (flash, RAM, SPI image,
whatever the caller staged), the board configuration, the files it names, the
emulator's source and the stop address, so a changed input cannot find an old
state.  A target with hooks, coverage or a block hook is always booted for
real: those have to see the boot.
"""

from __future__ import annotations

import hashlib
import logging
import os
import sys
import tempfile
from pathlib import Path

import unicorn

log = logging.getLogger(__name__)

DEFAULT_DIR = Path(os.environ.get("STM32EMU_BOOT_CACHE")
                   or Path(tempfile.gettempdir()) / "stm32emu-boot")


def _feed(h, value) -> None:
    """Hash plain data the same way in every process (sets have no order)."""
    if isinstance(value, dict):
        h.update(b"{%d" % len(value))
        for k in sorted(value, key=repr):
            if k == "impure_callbacks":         # object ids
                continue
            if k == "__set__":
                _feed(h, sorted(value[k], key=repr))
                continue
            _feed(h, k)
            _feed(h, value[k])
    elif isinstance(value, (set, frozenset)):
        _feed(h, sorted(value, key=repr))
    elif isinstance(value, (list, tuple)):
        h.update(b"[%d" % len(value))
        for v in value:
            _feed(h, v)
    elif isinstance(value, (bytes, bytearray)):
        h.update(b"b%d:" % len(value))
        h.update(value)
    else:
        h.update(repr(value).encode() + b";")


def _files(value, config, found: dict) -> None:
    """Every file the configuration names."""
    if isinstance(value, dict):
        for v in value.values():
            _files(v, config, found)
    elif isinstance(value, list):
        for v in value:
            _files(v, config, found)
    elif isinstance(value, (str, Path)) and 0 < len(str(value)) < 260 and "\n" not in str(value):
        try:
            path = config.resolve_path(value)
            if path.is_file():
                found[str(value)] = path
        except (OSError, ValueError):
            pass


def key(target, stop_addr: int) -> str:
    from .snapshot import capture

    h = hashlib.sha256()
    package = Path(__file__).parent
    for path in sorted(package.rglob("*")):
        if path.suffix in (".py", ".yaml"):
            _feed(h, path.relative_to(package).as_posix())
            _feed(h, path.read_bytes())
    _feed(h, (unicorn.__version__, sys.version_info[:2], stop_addr))
    config = target.config
    dump = config.model_dump()
    _feed(h, dump)
    found: dict = {}
    _files(dump, config, found)
    svd = config.find_svd(config.cpu.svd or "")
    found["svd"] = svd
    for name, path in sorted(found.items()):
        _feed(h, name)
        _feed(h, path.read_bytes())
    options = vars(target.emulator.options).copy()
    for name in ("max_instructions", "stop_addr", "timeout", "skip_waits"):
        options.pop(name, None)
    _feed(h, options)
    _feed(h, capture(target.emulator))
    for device in target.machine.devices:       # an untouched flash image is not captured
        data = getattr(device, "data", None)
        if isinstance(data, (bytes, bytearray)):
            _feed(h, data)
    return h.hexdigest()[:32]


def boot(target, where, max_instructions: int = 2_500_000_000, cache_dir=None) -> bool:
    """Run to `where`, or restore the state an identical run had there.

    True if a snapshot was used.  Raises RuntimeError if `where` is not reached.
    """
    from .snapshot import apply, load_snapshot, save_snapshot

    emu = target.emulator
    stop = emu.resolve_location(where)
    if not target._reset_done:
        target.reset()
    watched = emu.tracked_hooks or emu.coverage is not None or emu._counting_blocks
    path = None
    if not watched:
        path = Path(cache_dir or DEFAULT_DIR) / f"{key(target, stop)}.snap"
        if path.is_file():
            try:
                apply(emu, load_snapshot(path))
            except Exception as exc:
                raise RuntimeError(f"bad boot snapshot {path}: {exc}; delete it") from exc
            print(f"*** boot skipped: started from snapshot {path} at "
                  f"{emu.stats.instructions:,} instructions ***", file=sys.stderr, flush=True)
            return True
    if not target.run_to(stop, max_instructions=max_instructions):
        raise RuntimeError(f"boot did not reach {where}: {target.stats.stop_reason}")
    if path is not None:
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_name(f"{path.stem}.{os.getpid()}.part")
        save_snapshot(emu, part)
        os.replace(part, path)
        print(f"boot snapshot saved: {path}", file=sys.stderr, flush=True)
    else:
        print("boot snapshot not used: hooks or coverage must see the boot",
              file=sys.stderr, flush=True)
    return False

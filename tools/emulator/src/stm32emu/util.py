# SPDX-License-Identifier: GPL-3.0-or-later
"""Small shared helpers."""

from __future__ import annotations

import hashlib
import os
from pathlib import Path


def round_up(value: int, align: int) -> int:
    return (value + align - 1) // align * align


def read_file(path: str | Path) -> bytes:
    return Path(path).read_bytes()


def read_file_str(path: str | Path) -> str:
    return Path(path).read_text(encoding="utf-8")


def sha256_file(path: str | Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_int(value: int | str) -> int:
    """Accept ints, or strings like '0x4000_0000', '0b1010', '42', '1K', '64K', '2M'."""
    if isinstance(value, int):
        return value
    s = str(value).strip().replace("_", "")
    mult = 1
    if s and s[-1] in "kKmM":
        mult = {"k": 1024, "m": 1024 * 1024}[s[-1].lower()]
        s = s[:-1]
    return int(s, 0) * mult


def cache_dir() -> Path:
    """Per-user cache directory for parsed SVD blobs."""
    override = os.environ.get("STM32EMU_CACHE")
    if override:
        d = Path(override)
    elif os.name == "nt":
        base = os.environ.get("LOCALAPPDATA") or str(Path.home() / "AppData" / "Local")
        d = Path(base) / "stm32emu" / "cache"
    else:
        base = os.environ.get("XDG_CACHE_HOME") or str(Path.home() / ".cache")
        d = Path(base) / "stm32emu"
    d.mkdir(parents=True, exist_ok=True)
    return d


def hexdump(data: bytes, base: int = 0, width: int = 16) -> str:
    lines = []
    for off in range(0, len(data), width):
        chunk = data[off : off + width]
        hexpart = " ".join(f"{b:02x}" for b in chunk).ljust(width * 3 - 1)
        text = "".join(chr(b) if 0x20 <= b < 0x7F else "." for b in chunk)
        lines.append(f"{base + off:08x}  {hexpart}  |{text}|")
    return "\n".join(lines)


def pin_name(port: int, pin: int) -> str:
    return f"P{chr(ord('A') + port)}{pin}"


def parse_pin(name: str) -> tuple[int, int]:
    """'PA5' / 'pa5' / 'A5' -> (port_index, pin_number)."""
    s = name.strip().upper()
    if s.startswith("P"):
        s = s[1:]
    if not s or not s[0].isalpha():
        raise ValueError(f"invalid pin name: {name!r}")
    port = ord(s[0]) - ord("A")
    if not 0 <= port <= 10:
        raise ValueError(f"invalid GPIO port in {name!r}")
    try:
        pin = int(s[1:])
    except ValueError as exc:
        raise ValueError(f"invalid pin number in {name!r}") from exc
    if not 0 <= pin < 16:
        raise ValueError(f"pin number out of range in {name!r}")
    return port, pin

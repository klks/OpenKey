# SPDX-License-Identifier: GPL-3.0-or-later
"""Download CMSIS-SVD files for the supported STM32 families into ./svd.

    uv run python tools/fetch_svd.py            # fetch the default set
    uv run python tools/fetch_svd.py STM32F429  # fetch specific parts
    uv run python tools/fetch_svd.py --list     # show what upstream offers
"""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request
from pathlib import Path

RAW_BASE = "https://raw.githubusercontent.com/cmsis-svd/cmsis-svd-data/main/data/STMicro"
API_URL = "https://api.github.com/repos/cmsis-svd/cmsis-svd-data/contents/data/STMicro"

DEFAULT_SET = [
    "STM32F100xx",
    "STM32F101xx",
    "STM32F102xx",
    "STM32F103xx",
    "STM32F105xx",
    "STM32F107xx",
    "STM32F401",
    "STM32F405",
    "STM32F407",
    "STM32F411",
    "STM32F429",
    "STM32F446",
]

SVD_DIR = Path(__file__).resolve().parent.parent / "svd"


def _get(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "stm32emu-fetch-svd"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        return resp.read()


def list_upstream() -> list[str]:
    entries = json.loads(_get(API_URL))
    return sorted(e["name"][:-4] for e in entries if e["name"].endswith(".svd"))


def fetch(name: str, force: bool = False) -> bool:
    dest = SVD_DIR / f"{name}.svd"
    if dest.exists() and not force:
        print(f"  skip   {name} (already present)")
        return True
    try:
        data = _get(f"{RAW_BASE}/{name}.svd")
    except urllib.error.HTTPError as exc:
        print(f"  FAIL   {name}: HTTP {exc.code}")
        return False
    except OSError as exc:
        print(f"  FAIL   {name}: {exc}")
        return False
    dest.write_bytes(data)
    print(f"  got    {name} ({len(data) // 1024} KiB)")
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("parts", nargs="*", help="part names, e.g. STM32F429 (default: the standard set)")
    ap.add_argument("--list", action="store_true", help="list parts available upstream")
    ap.add_argument("--force", action="store_true", help="re-download files that already exist")
    args = ap.parse_args()

    if args.list:
        for name in list_upstream():
            print(name)
        return 0

    SVD_DIR.mkdir(parents=True, exist_ok=True)
    parts = args.parts or DEFAULT_SET
    print(f"Fetching {len(parts)} SVD file(s) into {SVD_DIR}")
    ok = sum(fetch(p, args.force) for p in parts)
    print(f"{ok}/{len(parts)} available")
    return 0 if ok == len(parts) else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fill in the header of an OpenKey app image and make the .uf2; or verify a file.

    image.py pack app.bin --version 1.2.3 [--assets PACK] [--out PREFIX]
    image.py verify FILE.bin|FILE.uf2

With --assets the .uf2 starts with the asset pack (assets.py) under its own family ID, then the app,
and the header names that pack.
"""
import argparse
import os
import re
import struct
import sys
import time
import zlib
from pathlib import Path

import assets

COMMON = Path(__file__).resolve().parents[2] / "common"


def defines():
    text = (COMMON / "ok_layout.h").read_text() + (COMMON / "uf2.h").read_text()
    found = re.findall(r"^#define\s+((?:OK|UF2)_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b", text, re.M)
    return {name: int(value, 0) for name, value in found}


C = defines()
APP_BASE = C["OK_APP_BASE"]
APP_MAX = C["OK_APP_END"] - APP_BASE
HDR = C["OK_HDR_OFFSET"]
HEADER = struct.Struct("<IHHIIIII4x")  # ok_image_header_t
FILLED = struct.Struct("<IHHIIII")  # the fields pack() fills in
UF2 = struct.Struct("<8I476sI")
PAYLOAD = 256


class Bad(Exception):
    pass


def crc_of(image):
    """CRC-32 of the image with its own CRC field as 0."""
    field = HDR + 12
    return zlib.crc32(image[:field] + bytes(4) + image[field + 4:])


def check(image):
    if len(image) < HDR + HEADER.size:
        raise Bad("too short")
    magic, hver, board, length, crc, version, built, _ = HEADER.unpack_from(image, HDR)
    if magic != C["OK_HDR_MAGIC"] or hver != C["OK_HDR_VERSION"]:
        raise Bad("no OpenKey header at 0x%X" % HDR)
    if board != C["OK_BOARD_ID"]:
        raise Bad("made for board 0x%04X" % board)
    if length % 4 or not HDR + HEADER.size <= length <= APP_MAX or length > len(image):
        raise Bad("wrong length %d" % length)
    image = image[:length]
    if crc_of(image) != crc:
        raise Bad("CRC mismatch")
    check_vectors(image, length)
    return length, crc, version, built


def check_vectors(image, length):
    sp, reset = struct.unpack_from("<II", image)
    if not C["OK_RAM_BASE"] < sp <= C["OK_RAM_END"] or sp & 3:
        raise Bad("stack pointer 0x%08X not in RAM" % sp)
    if not reset & 1 or not APP_BASE + 8 <= reset < APP_BASE + length:
        raise Bad("reset vector 0x%08X not in the image" % reset)


def pack(image, version, built, pack_id=None):
    """pack_id: the asset pack the app needs; None keeps what the header says."""
    image = bytearray(image)
    image += b"\xff" * (-len(image) % 4)
    if len(image) < HDR + HEADER.size or struct.unpack_from("<I", image, HDR)[0] != C["OK_HDR_MAGIC"]:
        raise Bad("no header placeholder at 0x%X: not an OpenKey app" % HDR)
    if len(image) > APP_MAX:
        raise Bad("too big: %d bytes" % len(image))
    check_vectors(image, len(image))
    if pack_id is not None:
        struct.pack_into("<I", image, HDR + 24, pack_id)
    FILLED.pack_into(image, HDR, C["OK_HDR_MAGIC"], C["OK_HDR_VERSION"], C["OK_BOARD_ID"],
                     len(image), 0, version, built)
    struct.pack_into("<I", image, HDR + 12, crc_of(bytes(image)))
    return bytes(image)


def needs(image):
    """The asset id an app names in its header, 0: none."""
    return HEADER.unpack_from(image, HDR)[7]


def segment(data, family, base):
    total = (len(data) + PAYLOAD - 1) // PAYLOAD
    out = bytearray()
    for n in range(total):
        part = data[n * PAYLOAD:(n + 1) * PAYLOAD].ljust(PAYLOAD, b"\xff")
        out += UF2.pack(C["UF2_MAGIC_START0"], C["UF2_MAGIC_START1"], C["UF2_FLAG_FAMILYID"],
                        base + n * PAYLOAD, PAYLOAD, n, total, family, part.ljust(476, b"\0"), C["UF2_MAGIC_END"])
    return bytes(out)


def to_uf2(image, pack=None):
    """The app's blocks; with a pack, its blocks first. Each segment numbers its blocks from 0."""
    first = segment(pack, C["OK_UF2_ASSET_FAMILY_ID"], C["OK_UF2_ASSET_BASE"]) if pack else b""
    return first + segment(image, C["OK_UF2_FAMILY_ID"], APP_BASE)


def from_uf2(raw):
    """(app image, asset pack or None)"""
    if not raw or len(raw) % 512:
        raise Bad("not a whole number of UF2 blocks")
    bases = {C["OK_UF2_FAMILY_ID"]: APP_BASE, C["OK_UF2_ASSET_FAMILY_ID"]: C["OK_UF2_ASSET_BASE"]}
    parts, totals = {f: {} for f in bases}, {}
    for i in range(0, len(raw), 512):
        m0, m1, flags, addr, size, n, count, family, data, end = UF2.unpack_from(raw, i)
        if (m0, m1, end) != (C["UF2_MAGIC_START0"], C["UF2_MAGIC_START1"], C["UF2_MAGIC_END"]):
            raise Bad("block %d: bad magic" % (i // 512))
        if flags != C["UF2_FLAG_FAMILYID"] or family not in bases:
            raise Bad("block %d: not for OpenKey" % n)
        total = totals.setdefault(family, count)
        if count != total or n >= total or size != PAYLOAD or addr != bases[family] + n * PAYLOAD:
            raise Bad("block %d: wrong size, count or address" % n)
        parts[family][n] = data[:PAYLOAD]
    for family, got in parts.items():
        if family in totals and len(got) != totals[family]:
            raise Bad("%d of %d blocks" % (len(got), totals[family]))
    if C["OK_UF2_FAMILY_ID"] not in totals:
        raise Bad("no app in the file")
    image, pack = (b"".join(parts[f][n] for n in range(totals[f])) if f in totals else None for f in bases)
    return image, pack


def check_pack(image, pack):
    """The pack the app needs is the one given; returns its id or 0."""
    want = needs(image)
    if pack is None:
        if want:
            raise Bad("the app needs asset pack %08X: give --assets" % want)
        return 0
    pid, _ = assets.check_pack(pack)
    if want != pid:
        raise Bad("the app needs asset pack %08X, the pack is %08X" % (want, pid))
    return pid


def version_number(text):
    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", text)
    if not m:
        raise argparse.ArgumentTypeError("version is MAJOR.MINOR.PATCH")
    major, minor, patch = map(int, m.groups())
    if major > 255 or minor > 255 or patch > 65535:
        raise argparse.ArgumentTypeError("version out of range")
    return major << 24 | minor << 16 | patch


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack")
    p.add_argument("bin", type=Path)
    p.add_argument("--version", type=version_number, required=True)
    p.add_argument("--assets", type=Path, help="asset pack to send first")
    p.add_argument("--out", type=Path, help="output name without suffix (default: the input's)")
    v = sub.add_parser("verify")
    v.add_argument("file", type=Path)
    args = ap.parse_args()
    try:
        packed = None
        if args.cmd == "pack":
            built = int(os.environ.get("SOURCE_DATE_EPOCH", time.time()))
            packed = args.assets.read_bytes() if args.assets else None
            pid = assets.check_pack(packed)[0] if packed else None
            image = pack(args.bin.read_bytes(), args.version, built, pid)
            out = args.out or args.bin.with_suffix("")
            check_pack(image, packed)
            Path(str(out) + ".bin").write_bytes(image)
            Path(str(out) + ".uf2").write_bytes(to_uf2(image, packed))
        else:
            raw = args.file.read_bytes()
            image, packed = from_uf2(raw) if raw[:4] == b"UF2\n" else (raw, None)
        length, crc, version, built = check(image)
        pid = check_pack(image, packed) if packed or args.cmd == "pack" else needs(image)
    except (Bad, assets.Bad, OSError) as e:
        sys.exit("error: %s" % e)
    print("ok: %d bytes, CRC %08X, version %d.%d.%d, built %s%s" % (
        length, crc, version >> 24, version >> 16 & 255, version & 0xFFFF,
        time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(built)),
        ", asset pack %08X%s" % (pid, ", %d bytes" % len(packed) if packed else " (not in the file)") if pid else ""))


if __name__ == "__main__":
    main()

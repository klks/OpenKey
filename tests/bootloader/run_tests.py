#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the bootloader sources for the PC and run the tests.

Compiler: $CC, else cc/gcc/clang on PATH, else Visual Studio found by vswhere.
--root DIR tests another copy of the source tree.
"""
import argparse
import os
import random
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).absolute().parent  # resolve() turns a network drive into a path cl rejects
sys.dont_write_bytecode = True

SOURCES = ["common/crc32.c", "common/image.c", "common/state.c", "common/uf2.c",
           "bootloader/src/boot.c", "bootloader/src/flash.c", "bootloader/src/drive.c",
           "bootloader/src/panel_text.c"]


def make_images(root, out):
    sys.path.insert(0, str(root / "tools" / "openkey"))
    import image

    def plain(seed, size):
        rng = random.Random(seed)
        raw = bytearray(rng.getrandbits(8) for _ in range(size))
        struct.pack_into("<II", raw, 0, image.C["OK_RAM_END"], image.APP_BASE + 0x301)
        image.HEADER.pack_into(raw, image.HDR, image.C["OK_HDR_MAGIC"], image.C["OK_HDR_VERSION"],
                               image.C["OK_BOARD_ID"], 0, 0, 0, 0, 0)
        return raw

    def put(name, raw):
        (out / (name + ".bin")).write_bytes(raw)
        (out / (name + ".uf2")).write_bytes(image.to_uf2(raw))

    # "_m" images cross from sector 2 into sector 3
    for name, size, version in (("old_s", 3000, "1.0.0"), ("new_s", 2400, "1.1.0"),
                                ("older_s", 2800, "0.9.0"), ("old_m", 20000, "1.0.0"),
                                ("new_m", 18000, "1.1.0"), ("older_m", 18000, "0.9.0")):
        put(name, image.pack(plain(name, size), image.version_number(version), 0))

    other = bytearray((out / "new_s.bin").read_bytes())
    struct.pack_into("<H", other, image.HDR + 6, image.C["OK_BOARD_ID"] + 1)
    struct.pack_into("<I", other, image.HDR + 12, image.crc_of(bytes(other)))
    put("other_board", bytes(other))

    # an app with its asset pack: the pack first, the pack last, the app alone
    rng = random.Random("pack")
    pack = image.assets.make_pack([(1, bytes(rng.getrandbits(8) for _ in range(9000)))])
    raw = plain("pk_m", 18000)
    struct.pack_into("<I", raw, image.HDR + 24, image.assets.check_pack(pack)[0])
    app = image.pack(raw, image.version_number("1.2.0"), 0)
    first = image.segment(pack, image.C["OK_UF2_ASSET_FAMILY_ID"], image.C["OK_UF2_ASSET_BASE"])
    for name, data in (("pk_m", image.to_uf2(app, pack)), ("pk_m_app", image.to_uf2(app)),
                       ("pk_m_late", image.to_uf2(app) + first)):
        (out / (name + ".bin")).write_bytes(app)
        (out / (name + ".uf2")).write_bytes(data)


def image_tool(root, out):
    """image.py verify: takes the good files, refuses damaged ones."""
    tool = [sys.executable, str(root / "tools" / "openkey" / "image.py"), "verify"]
    good = (out / "new_s.bin").read_bytes()
    uf2 = (out / "new_s.uf2").read_bytes()
    two = (out / "pk_m.uf2").read_bytes()
    cases = [("good.bin", good, True), ("good.uf2", uf2, True), ("two.uf2", two, True),
             ("two_late.uf2", (out / "pk_m_late.uf2").read_bytes(), True),
             ("no_pack.uf2", (out / "pk_m_app.uf2").read_bytes(), True),
             ("pack_short.uf2", two[512:], False),
             ("pack_flip.uf2", two[:4708] + bytes([two[4708] ^ 1]) + two[4709:], False),
             ("flip.bin", good[:900] + bytes([good[900] ^ 1]) + good[901:], False),
             ("short.bin", good[:-4], False), ("short.uf2", uf2[:-512], False),
             ("other.bin", (out / "other_board.bin").read_bytes(), False)]
    bad = 0
    for name, data, ok in cases:
        (out / name).write_bytes(data)
        r = subprocess.run(tool + [str(out / name)], capture_output=True)
        if (r.returncode == 0) != ok:
            print("FAIL image.py verify", name)
            bad += 1
    print("  image.py verify: %d cases, %d failures" % (len(cases), bad))
    return bad


def build(root, out):
    sources = [str(root / s) for s in SOURCES] + [str(HERE / "fake.c"), str(HERE / "test.c")]
    includes = [str(root / "common"), str(root / "common" / "board"), str(root / "bootloader" / "src"), str(HERE)]
    exe = out / ("tests.exe" if os.name == "nt" else "tests")
    cc = os.environ.get("CC") or next((c for c in ("cc", "gcc", "clang") if shutil.which(c)), None)
    if cc:
        cmd = [cc, "-std=c11", "-O2", "-Wall", "-Wextra"] + ["-I" + i for i in includes] + \
              sources + ["-o", str(exe)]
        subprocess.run(cmd, check=True)
        return exe
    pf = os.environ.get("ProgramFiles(x86)")
    vswhere = Path(pf or "") / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not pf or not vswhere.exists():
        sys.exit("no C compiler: set CC")
    vs = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                        capture_output=True, text=True, check=True).stdout.strip()
    bat = out / "compile.bat"
    cl = 'cl /nologo /std:c11 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS %s %s /Fe"%s" /Fo"%s/"' % (
        " ".join('/I"%s"' % i for i in includes), " ".join('"%s"' % s for s in sources),
        exe, out.as_posix())
    bat.write_text('@call "%s\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul\n@%s\n' % (vs, cl))
    r = subprocess.run(["cmd", "/c", str(bat)], capture_output=True, text=True)
    if r.returncode or "warning" in r.stdout:
        print(r.stdout + r.stderr)
    bat.unlink()  # holds local paths
    if r.returncode:
        sys.exit("compile failed")
    return exe


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", type=Path, default=HERE.parents[1])
    root = ap.parse_args().root.absolute()
    out = root / "build" / "tests"
    out.mkdir(parents=True, exist_ok=True)
    make_images(root, out)
    bad = image_tool(root, out)
    exe = build(root, out)
    sys.stdout.flush()
    r = subprocess.run([str(exe), str(out)])
    sys.exit(1 if bad or r.returncode else 0)


if __name__ == "__main__":
    main()

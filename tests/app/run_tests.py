#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the app's logic and the bootloader for the PC and run the tests.

Compiler: $CC, else cc/gcc/clang on PATH, else Visual Studio found by vswhere.
--asan builds with the address sanitizer.
"""
import argparse
import contextlib
import io
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).absolute().parent  # resolve() turns a network drive into a path cl rejects
ROOT = HERE.parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools" / "openkey"))
import assets  # noqa: E402
sys.path.insert(0, str(ROOT / "app"))
import sources  # noqa: E402

FAKES = ["tests/app/fakes/" + f for f in ("fake_text.c", "fake_test_hw.c", "fake_wifi.c", "fake_freq_hw.c", "fake_rf.c",
                                         "fake_mifare.c", "fake_lf.c", "fake_hts.c", "fake_t55.c", "fake_em4305.c",
                                         "fake_nt.c", "fake_nsc.c", "fake_cm.c", "fake_felica.c")]
SOURCES = sources.LOGIC + FAKES + ["common/crc32.c", "common/image.c", "common/state.c", "common/uf2.c",
                                   "bootloader/src/boot.c", "bootloader/src/flash.c",
                                   "third-party/fatfs/ff.c", "third-party/fatfs/ffunicode.c"] + [
           "tests/bootloader/fake.c", "tests/app/fakes/fake_plat.c", "tests/app/fakes/fake_ui.c", "tests/app/core/test.c", "tests/app/core/boot_test.c", "tests/app/core/assets_test.c", "tests/app/core/text_test.c", "tests/app/core/settings_test.c", "tests/app/core/cmd_test.c", "tests/app/core/serial_test.c", "tests/app/core/golden_test.c",
           "tests/app/read/read_test.c", "tests/app/read/read_lock_test.c", "tests/app/read/read_lf_test.c", "tests/app/read/read_job_test.c", "tests/app/read/read_cmd_test.c", "tests/app/read/read_t55_test.c", "tests/app/read/read_maker_test.c", "tests/app/read/read_kind_test.c", "tests/app/read/read_gen1a_test.c",
           "tests/app/cards/cards_test.c", "tests/app/cards/cards_file_test.c", "tests/app/cards/cards_drive_test.c", "tests/app/cards/cards_edit_test.c", "tests/app/cards/cards_work_test.c",
           "tests/app/core/sound_test.c",
           "tests/app/hwtest/hwtest_test.c",
           "tests/app/hwtest/freq_test.c",
           "tests/app/write/write_test.c", "tests/app/write/write_lf_test.c", "tests/app/write/write_em_test.c",
           "tests/app/lf/sim_test.c",
           "tests/app/lf/lf_test.c",
           "tests/app/lf/hts_test.c", "tests/app/lf/hts_write_test.c",
           "tests/app/hf/keys_test.c", "tests/app/hf/capture_test.c",
           "tests/app/cards/ntag_test.c", "tests/app/cards/ntag_write_test.c",
           "tests/app/lf/lfid_test.c",
           "tests/app/write/lfx_test.c", "tests/app/write/lfx_far_test.c",
           "tests/app/write/safety_test.c",
           "tests/app/write/erase_test.c", "tests/app/write/stop_test.c", "tests/app/cards/keylist_test.c",
           "tests/app/hf/nsc_test.c", "tests/app/hf/pcraw_test.c", "tests/app/hf/cardmode_test.c", "tests/app/hf/card_nt_test.c", "tests/app/hf/card_fel_test.c", "tests/app/hf/card_mfc_test.c", "tests/app/hf/felica_test.c",
           "tests/app/net/wifi_test.c"]
INCLUDES = ["common", "common/board", "bootloader/src"] + sources.DIRS + \
    ["third-party/fatfs", "tests/bootloader", "tests/app/fakes", "build/assets"]
# the pages' tests take the place of the logic suites and of the UI's stand-in
UI_SOURCES = [s for s in SOURCES if s != "tests/app/fakes/fake_ui.c" and
              (not s.startswith("tests/app/") or s.startswith("tests/app/fakes/"))] + \
    sources.PAGES + ["app/src/hw/lcd.c"] + ["tests/app/fakes/fake_lcd.c"] + \
    [p.relative_to(ROOT).as_posix() for p in assets.sources()] + \
    ["tests/app/ui/ui_test.c",
     "tests/app/ui/ui_menu_test.c",
     "tests/app/ui/ui_settings_test.c",
     "tests/app/ui/ui_read_test.c",
     "tests/app/ui/ui_write_test.c",
     "tests/app/ui/ui_lf_test.c",
     "tests/app/ui/ui_cards_test.c",
     "tests/app/ui/ui_hwtest_test.c",
     "tests/app/ui/ui_wifi_test.c",
     "tests/app/ui/ui_fonts_test.c",
     "tests/app/ui/ui_images_test.c"]
# host first: it stands in for common/board
UI_INCLUDES = ["tests/app/host"] + ["common", "common/board", "bootloader/src"] + sources.DIRS + \
    ["third-party/fatfs", "third-party/lvgl", "tests/bootloader", "tests/app/fakes", "build/assets"]
DEFINES = ["SPI_SIZE=0x800000u", "OK_DEV"]
# known to take longest, started first
LONGEST = ["read", "freq", "write", "hts", "settings", "erase", "cards", "power"]
SUITES = ["setup", "format", "update", "assets", "texts", "power", "misc", "golden", "hostile", "settings", "read", "cards", "sound", "hwtest", "freq", "write", "simulate", "lf", "hts", "ntag", "lfid", "lfx", "keys", "capture", "erase", "keylist", "nsc", "pc", "wifi", "stop", "cardmode", "cardnt", "cardfel", "cardmfc", "felica"]


def make_images(out):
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

    for name, size, version in (("old_s", 3000, "1.0.0"), ("new_s", 2400, "1.1.0"), ("old_m", 20000, "1.0.0"),
                                ("new_m", 18000, "1.1.0"), ("older_m", 18000, "0.9.0")):
        put(name, image.pack(plain(name, size), image.version_number(version), 0))

    # two builds that differ only from 0x600 on and in the header
    first = plain("sib", 12000)
    second = first[:0x600] + plain("sib2", 12000)[0x600:]
    put("sib_a", image.pack(first, image.version_number("2.0.0"), 0))
    put("sib_b", image.pack(second, image.version_number("2.0.1"), 0))

    other = bytearray((out / "new_s.bin").read_bytes())
    struct.pack_into("<H", other, image.HDR + 6, image.C["OK_BOARD_ID"] + 1)
    struct.pack_into("<I", other, image.HDR + 12, image.crc_of(bytes(other)))
    put("other_board", bytes(other))

    # asset packs: two of the same size that share their start, a bigger one; apps that need them
    def pack(seed, size, start=b""):
        rng = random.Random(seed)
        data = start + bytes(rng.getrandbits(8) for _ in range(size - len(start)))
        return assets.make_pack([(assets.SECTION_FONTS, data[:size // 2]), (7, data[size // 2:])])

    packs = {"pk_a": pack("a", 30000), "pk_b": pack("b", 30000), "pk_c": pack("c", 70000),
             "pk_t": assets.app_pack(bytes(64), b"i" * 100, b"hello\0world %s!\0" + b"x" * 300 + b"\0")}
    packs["pk_b2"] = pack("b2", 30000, bytes(packs["pk_b"][256:20256]))
    for name, data in packs.items():
        (out / (name + ".bin")).write_bytes(data)
    for name, size, version, need in (("ap_a", 20000, "1.2.0", "pk_a"), ("ap_b", 20000, "1.3.0", "pk_b"),
                                      ("ap_c", 9000, "1.4.0", "pk_c"), ("ap_b2", 20000, "1.3.1", "pk_b2"),
                                      ("ap_t", 20000, "1.5.0", "pk_t")):
        raw = plain(name, size)
        struct.pack_into("<I", raw, image.HDR + 24, assets.check_pack(packs[need])[0])
        img = image.pack(raw, image.version_number(version), 0)
        (out / (name + ".bin")).write_bytes(img)
        (out / (name + ".uf2")).write_bytes(image.to_uf2(img, packs[need]))
        (out / (name + "_app.bin")).write_bytes(img)
        (out / (name + "_app.uf2")).write_bytes(image.to_uf2(img))
    real = assets.app_pack(*assets.write(), b"texts\0")  # the PC's texts stay in fake_text.c
    raw = plain("ui_app", 4000)
    struct.pack_into("<I", raw, image.HDR + 24, assets.check_pack(real)[0])
    img = image.pack(raw, image.version_number("0.1.0"), 0)
    (out / "ui_app.bin").write_bytes(img)  # the app the UI tests run as, with the real pack
    (out / "ui_app.uf2").write_bytes(image.to_uf2(img, real))
    (out / "assets.bin").write_bytes(real)


def check_volume(img):
    """The formatted drive, read without FatFs."""
    bad = []

    def want(cond, what):
        if not cond:
            bad.append(what)

    boot = img[:4096]
    bps, spc, reserved, fats, roots, total16 = struct.unpack_from("<HBHBHH", boot, 11)
    fat_size = struct.unpack_from("<H", boot, 22)[0]
    total = total16 or struct.unpack_from("<I", boot, 32)[0]
    want(boot[510:512] == b"\x55\xaa", "boot signature")
    want(bps == 4096 and spc == 1, "sector and cluster size")
    want(total == 1536 and len(img) == total * bps, "size %d" % total)
    want(fats == 2 and reserved >= 1 and roots >= 128, "layout")
    root_at = (reserved + fats * fat_size) * bps
    data_at = root_at + (roots * 32 + bps - 1) // bps * bps
    clusters = (len(img) - data_at) // (bps * spc)
    want(clusters < 4085 and boot[54:57] == b"FAT", "FAT12")
    fat = img[reserved * bps:(reserved + fat_size) * bps]
    want(fat == img[(reserved + fat_size) * bps:root_at], "the two FATs differ")

    def next_of(c):
        v = struct.unpack_from("<H", fat, c * 3 // 2)[0]
        return v >> 4 if c & 1 else v & 0xFFF

    entries = {}
    for i in range(roots):
        e = img[root_at + 32 * i:root_at + 32 * i + 32]
        if e[0] == 0:
            break
        if e[0] == 0xE5 or e[11] == 0x0F:
            continue
        name, ext = e[:8].decode().rstrip(), e[8:11].decode().rstrip()
        if e[11] & 0x08:
            full = (e[:11].decode()).rstrip()
        else:
            name = name.lower() if e[12] & 0x08 else name
            full = name + ("." + (ext.lower() if e[12] & 0x10 else ext) if ext else "")
        entries[full] = (e[11], struct.unpack_from("<H", e, 26)[0], struct.unpack_from("<I", e, 28)[0])

    want(sorted(entries) == ["OPENKEY", "README.TXT", "cards", "keys", "logs", "update"],
         "root folder %s" % sorted(entries))
    want(entries.get("OPENKEY", (0,))[0] & 0x08, "volume label")
    for name in ("cards", "keys", "logs", "update"):
        attr, c, _ = entries.get(name, (0, 0, 0))
        at = data_at + (c - 2) * bps
        want(attr & 0x10 and c >= 2 and next_of(c) >= 0xFF8, name + ": folder")
        want(img[at:at + 11] == b".          " and img[at + 32:at + 43] == b"..         ", name + ": dot entries")
    attr, c, size = entries.get("README.TXT", (0, 2, 0))
    text = b""
    while 2 <= c < 0xFF8 and len(text) < size:
        text += img[data_at + (c - 2) * bps:data_at + (c - 1) * bps]
        c = next_of(c)
    want(size > 0 and text[:size].startswith(b"OpenKey\r\n") and b"openkey.uf2" in text[:size], "README")
    print("  volume: FAT12, %d clusters of %d, %d entries, %d failures" % (clusters, bps, len(entries), len(bad)))
    for what in bad:
        print("FAIL volume:", what)
    return len(bad)


def msvc_env(out, arch):
    pf = os.environ.get("ProgramFiles(x86)")
    vswhere = Path(pf or "") / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if not pf or not vswhere.exists():
        sys.exit("no C compiler: set CC")
    vs = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                        capture_output=True, text=True, check=True).stdout.strip()
    bat = out / "vars.bat"
    bat.write_text('@call "%s\\VC\\Auxiliary\\Build\\vcvars%s.bat" >nul\n@set\n' % (vs, arch))
    r = subprocess.run(["cmd", "/c", str(bat)], capture_output=True, text=True, cwd=out, check=True)
    bat.unlink()  # holds local paths
    env = dict(line.split("=", 1) for line in r.stdout.splitlines() if "=" in line[1:])
    path = next(v for k, v in env.items() if k.upper() == "PATH")
    return env, shutil.which("cl", path=path)


def build(out, asan, name, sources, includes, defines, x86=False, libraries=()):
    """Compile in parallel and link. libraries: sources compiled once and kept."""
    out = out / name
    out.mkdir(parents=True, exist_ok=True)
    exe = out / ("tests.exe" if os.name == "nt" else "tests")
    includes = [str(ROOT / i) for i in includes]
    cc = os.environ.get("CC") or next((c for c in ("cc", "gcc", "clang") if shutil.which(c)), None)
    if cc:
        env, suffix = os.environ, ".o"
        extra = ["-m32"] if x86 else []
        if asan:
            extra += ["-g", "-fsanitize=address,undefined"]
        flags = [cc, "-std=c11", "-O2", "-Wall", "-Wextra"] + extra + ["-I" + i for i in includes] + \
            ["-D" + d for d in defines] + ["-c"]
    else:
        env, cl = msvc_env(out, "32" if x86 else "64")
        if not cl:
            sys.exit("compile failed: no cl for %s" % ("x86" if x86 else "x64"))
        suffix = ".obj"
        flags = [cl, "/nologo", "/std:c11", "/O2", "/W3", "/D_CRT_SECURE_NO_WARNINGS", "/c"] + \
            (["/fsanitize=address", "/Z7"] if asan else []) + \
            ["/D" + d for d in defines] + ["/I" + i for i in includes]
    conf = (ROOT / "app" / "src" / "ui" / "lv_conf.h").stat().st_mtime

    def compile_one(job):
        src, keep = job
        obj = out / (src.replace("/", "_")[:-2] + suffix)
        if keep and obj.exists() and obj.stat().st_mtime > max(conf, (ROOT / src).stat().st_mtime):
            return str(obj), ""
        target = ["-o", str(obj)] if cc else ["/Fo" + str(obj)]
        r = subprocess.run(flags + [str(ROOT / src)] + target, capture_output=True, text=True, env=env, cwd=out)
        said = r.stdout + r.stderr
        if r.returncode:
            obj.unlink(missing_ok=True)
            print(said)
            sys.exit("compile failed: " + src)
        return str(obj), "" if keep or "warning" not in said else said

    jobs = [(s, False) for s in sources] + [(s, True) for s in libraries]
    with ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as pool:
        done = list(pool.map(compile_one, jobs))
    for _, said in done:
        print(said, end="")
    rsp = out / "objects.rsp"
    rsp.write_text("\n".join('"%s"' % o.replace("\\", "/") for o, _ in done))
    if cc:
        cmd = [cc] + (["-m32"] if x86 else []) + (["-fsanitize=address,undefined"] if asan else []) + \
            ["@" + str(rsp), "-o", str(exe)]
    else:
        cmd = [flags[0], "/nologo"] + (["/fsanitize=address", "/Z7"] if asan else []) + \
            ["@" + str(rsp), "/Fe" + str(exe)]
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, cwd=out)
    if r.returncode:
        print(r.stdout + r.stderr)
        sys.exit("link failed")
    return exe, env


def icons_match():
    """app/src/ui/icons.c belongs to the SVG files and the logo; with Pillow also byte for byte."""
    import icons

    text = icons.OUT_C.read_text()
    bad = 0 if "sources: %s */" % icons.source_hash() in text else 1
    drawn = "no Pillow, pixels not compared"
    try:
        import PIL  # noqa: F401
    except ImportError:
        pass
    else:
        drawn = "pixels compared"
        bad += text.replace("\r\n", "\n") != icons.c_source()
        bad += icons.OUT_H.read_text().replace("\r\n", "\n") != icons.c_header()
    print("  icons: %d files, %s, %d failures" % (len(icons.names()), drawn, bad))
    return bad


def font_matches():
    """app/src/ui/font_big.c belongs to LVGL's font."""
    import bigfont

    bad = int(bigfont.OUT_C.read_text().replace("\r\n", "\n") != bigfont.c_source())
    print("  font_big: %d glyphs, %d failures" % (len(bigfont.CHARS), bad))
    return bad


def images_tool():
    """The images section: the pixels of icons.c one after the other, as its descriptors say; no half image."""
    found = assets.images()
    files, _, pixels = assets.generate()
    text = files["pack_images.c"].decode()
    places = [int(v) for v in re.findall(r"_at = (\d+);", text)]
    sizes = [int(v) for v in re.findall(r"\.data_size = (\d+),", text)]
    bad = int([(name, pixels[at:at + n]) for (name, _, _, _), at, n in zip(found, places, sizes)] !=
              [(name, p) for name, _, _, p in found])
    bad += len(places) != len(found) or sum(sizes) != len(pixels)
    _, table = assets.check_pack(assets.app_pack(b"f" * 8, pixels, b"t\0"))
    bad += table.get(assets.SECTION_IMAGES, (0, 0))[1] != len(pixels)
    good = assets.ICONS.read_text()
    path = ROOT / "build" / "images_tool.c"
    path.with_suffix(".h").write_text(assets.ICONS.with_suffix(".h").read_text())
    for old, new in (("    0,", "    "), ("COLOR_FORMAT_A8", "COLOR_FORMAT_L8"), ("_map[ICON", "_mop[ICON")):
        path.write_text(good.replace(old, new, 1))
        try:
            assets.images(path)
            print("FAIL images: %r taken" % new)
            bad += 1
        except assets.Bad:
            pass
    path.unlink()
    path.with_suffix(".h").unlink()
    print("  images: %d, %d bytes, %d failures" % (len(found), len(pixels), bad))
    return bad


def sources_listed():
    """Every .c in app/src is in app/sources.py, once and where it is."""
    have = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "app/src").rglob("*.c"))
    want = sorted(sources.APP + ["app/src/ui/font_big.c", "app/src/ui/icons.c"])  # these two go into the asset pack
    bad = int(have != want) + int(any(d not in sources.DIRS for d in {s.rsplit("/", 1)[0] for s in have}))
    print("  sources: %d files, %d failures" % (len(have), bad))
    return bad


def texts_tool():
    """The build's texts: taken from the ELF file, the longest checked against TEXT_MAX."""
    def elf(data):
        names = b"\0" + assets.TEXTS.encode() + b"\0.shstrtab\0"
        shoff = 52 + len(data) + len(names)
        shoff += -shoff % 4
        head = b"\x7fELF\x01\x01\x01" + bytes(9) + struct.pack("<HHIIIIIHHHHHH", 1, 40, 1, 0, 0, shoff, 0, 52, 0, 0,
                                                                   40, 3, 2)
        body = (data + names).ljust(shoff - 52, b"\0")
        sections = bytes(40) + struct.pack("<10I", 1, 1, 0, 0x91000000, 52, len(data), 0, 0, 1, 0) + \
            struct.pack("<10I", 2 + len(assets.TEXTS), 3, 0, 0, 52 + len(data), len(names), 0, 0, 1, 0)
        return head + body + sections

    bad, most = 0, assets.text_max()
    path = ROOT / "build" / "texts_tool.elf"
    fits = b"hello\0" + b"x" * (most - 1) + b"\0"
    path.write_bytes(elf(fits))
    bad += assets.texts_of(path) != fits
    _, table = assets.check_pack(assets.app_pack(b"f" * 8, b"i" * 8, fits))
    bad += table.get(assets.SECTION_TEXTS, (0, 0))[1] != len(fits)
    path.write_bytes(elf(b"x" * most + b"\0"))
    try:
        assets.texts_of(path)
        bad += 1
    except assets.Bad:
        pass
    path.unlink()
    print("  texts.py: longest %d bytes, %d failures" % (most, bad))
    return bad


def formats_known():
    """Every conversion in the app's string literals is one ok_vsnprintf() knows (app/src/core/text.h)."""
    known = re.compile(r"%[-0]*\d*(?:(?:\.(?:\*|\d*))?s|l?[duxX]|[cs%])")
    start = re.compile(r"%[-0-9.*a-zA-Z%]")
    bad = literals = 0
    for path in sorted((ROOT / "app" / "src").rglob("*.[ch]")):
        text = re.sub(r"/\*.*?\*/", "", path.read_text(encoding="latin-1"), flags=re.S)
        text = re.sub(r"'(?:[^'\\]|\\.)'", "' '", text)
        for lit in re.findall(r'"((?:[^"\\\n]|\\.)*)"', text):
            literals += "%" in lit
            at = 0
            while (m := start.search(lit, at)) is not None:
                k = known.match(lit, m.start())
                if not k:
                    print("FAIL format: %s: \"%s\"" % (path.relative_to(ROOT).as_posix(), lit))
                    bad += 1
                    break
                at = k.end()
    print("  formats: %d literals with %%, %d failures" % (literals, bad))
    return bad


def golden_matches(out):
    """Every command's answer as in tests/app/core/golden.txt; a wanted change: copy the new one there."""
    path = HERE / "core" / "golden.txt"
    want = path.read_bytes().split(b"\n") if path.exists() else []
    got = (out / "golden.txt").read_bytes().split(b"\n")
    at = next((i for i, (w, g) in enumerate(zip(want, got)) if w != g), min(len(want), len(got)))
    bad = int(want != got)
    if bad:
        print("FAIL golden: line %d is %r, wanted %r; all in %s" % (at + 1, (got + [b""])[at], (want + [b""])[at],
                                                                 out / "golden.txt"))
    print("  golden: %d lines, %d failures" % (len(got), bad))
    return bad


def misuse(exe, env, out):
    """A moved text read directly crashes the PC tests."""
    bad = 0
    for what in ("text", "table"):
        r = subprocess.run([str(exe), str(out), "misuse", what], capture_output=True, text=True, env=env, timeout=60)
        if r.returncode == 0 or "not caught" in r.stdout:
            print("FAIL misuse %s: %s" % (what, r.stdout.strip()))
            bad += 1
    print("  misuse: a direct read of a T() text and of a TEXTS table crashes, %d failures" % bad)
    return bad


def run_timer(out, asan):
    """rf_hw.c acting as a tag, on registers in memory."""
    exe, env = build(out, asan, "simhw", ["app/src/hw/rf_hw.c", "app/src/lf/sim_lf.c", "app/src/lf/lf_hid.c", "app/src/lf/lf_fdxb.c", "app/src/lf/em4100.c",
                                          "app/src/lf/t5577.c", "app/src/lf/id82.c", "app/src/lf/hitags.c", "app/src/lf/em4305.c", "app/src/lf/lf_edges.c", "app/src/hf/nsc.c", "tests/app/simhw/simhw_test.c"],
                     ["tests/app/simhw", "common"] + sources.DIRS + ["tests/app/fakes"], [])
    r = subprocess.run([str(exe)], capture_output=True, text=True, env=env, timeout=60)
    return 1 if r.returncode else 0, r.stdout + r.stderr


def run_ui(out, asan, images):
    """The pages with LVGL, 32-bit as on the unit, so that the heap figures compare."""
    lvgl = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "third-party/lvgl/src").rglob("*.c"))
    built_in = ["LV_FONT_MONTSERRAT_%d=1" % n for n in (14, 16, 24, 44)]  # to compare with the pack's
    exe, env = build(out, asan, "ui", UI_SOURCES, UI_INCLUDES, DEFINES + ["LV_CONF_INCLUDE_SIMPLE"] + built_in,
                     x86=True, libraries=lvgl)
    shots = ROOT / "build" / "shots"
    shots.mkdir(parents=True, exist_ok=True)
    try:
        r = subprocess.run([str(exe), str(images), str(shots)], capture_output=True, text=True, env=env, timeout=600)
    except subprocess.TimeoutExpired:
        r = subprocess.CompletedProcess([], 1, "  ui: no end after 600 s\n", "")
    import unit

    raws = sorted(shots.glob("*.rgb565"))
    for raw in raws:
        raw.with_suffix(".png").write_bytes(unit.png(240, 320, raw.read_bytes()))
        raw.unlink()
    return 1 if r.returncode else 0, r.stdout + r.stderr + "  %d screenshots in build/shots\n" % len(raws)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--asan", action="store_true")
    ap.add_argument("suite", nargs="*", default=SUITES + ["ui"])
    args = ap.parse_args()
    out = ROOT / "build" / ("tests_app_asan" if args.asan else "tests_app")
    out.mkdir(parents=True, exist_ok=True)
    make_images(out)
    exe, env = build(out, args.asan, "logic", SOURCES, INCLUDES, DEFINES)
    sys.stdout.flush()

    def run(suite):
        start = time.monotonic()
        try:
            r = subprocess.run([str(exe), str(out), suite], capture_output=True, text=True, env=env,
                               timeout=600)
        except subprocess.TimeoutExpired:
            r = subprocess.CompletedProcess([], 1, "  %s: no end after 600 s\n" % suite, "")
        return r, time.monotonic() - start

    bad = 0
    suites = [s for s in args.suite if s != "ui"]
    # the longest first, the ui and the timer beside the suites; printed in the usual order
    started = sorted(suites, key=lambda s: LONGEST.index(s) if s in LONGEST else len(LONGEST))
    with ThreadPoolExecutor(max_workers=max(4, min(10, (os.cpu_count() or 4) // 3))) as pool:
        ui = pool.submit(run_ui, out, args.asan, out) if "ui" in args.suite else None
        timer = pool.submit(run_timer, out, args.asan) if "simulate" in args.suite else None
        jobs = {s: pool.submit(run, s) for s in started}
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            import test_unit
            import test_keys
            pc = test_unit.run() + test_keys.run() + icons_match() + font_matches() + images_tool() + sources_listed() + texts_tool() + formats_known()
            if "texts" in args.suite:
                pc += misuse(exe, env, out)
        took = {}
        for suite in suites:
            r, took[suite] = jobs[suite].result()
            print(r.stdout + r.stderr, end="")
            if r.returncode:
                print("FAIL suite %s (%s)" % (suite, r.returncode))
                bad += 1
        print(said.getvalue(), end="")
        if "golden" in suites and not jobs["golden"].result()[0].returncode:
            bad += golden_matches(out)
        bad += pc
        for job in (timer, ui):
            if job:
                b, text = job.result()
                print(text, end="")
                bad += b
    slow = sorted(took, key=took.get, reverse=True)[:3]
    print("  slowest: " + ", ".join("%s %.0f s" % (s, took[s]) for s in slow))
    if "setup" in args.suite and (out / "setup.img").exists():
        bad += check_volume((out / "setup.img").read_bytes())
    print("app tests:", "FAILED" if bad else "passed")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()

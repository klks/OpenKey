#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the bootloader, the app and the test apps into build/.

The compiler is arm-none-eabi-gcc from PATH; set BIN to its folder otherwise.
"""
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
from pathlib import Path

ROOT = Path(__file__).absolute().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools" / "openkey"))
import assets  # noqa: E402
sys.path.insert(0, str(ROOT / "app"))
import sources  # noqa: E402
TUSB = "third-party/tinyusb/src/"
VERSION = "1.0.0"
APP_RAM_MOST = 73728  # static RAM of the app, docs/UI.md


def tool(name):
    folder = os.environ.get("BIN")
    return str(Path(folder) / name) if folder else name


USB = [TUSB + f for f in ("tusb.c", "common/tusb_fifo.c", "device/usbd.c",
                          "portable/synopsys/dwc2/dcd_dwc2.c", "portable/synopsys/dwc2/dwc2_common.c")]
CHIP = ["common/board/" + f for f in ("startup.c", "system.c", "board.c", "board_spi.c", "panel.c")]
COMMON = ["common/" + f for f in ("crc32.c", "state.c")]

TARGETS = {
    "bootloader": {
        "ld": "bootloader/bootloader.ld",
        "config": "bootloader/src",
        "src": CHIP + COMMON + ["common/image.c", "common/uf2.c", "bootloader/src/panel_msg.c",
                                "bootloader/src/panel_text.c"] +
               ["bootloader/src/" + f for f in ("main.c", "boot.c", "flash.c", "flash_stm32.c",
                                                "drive.c", "recovery.c")] +
               USB + [TUSB + "class/msc/msc_device.c"],
    },
    "testapp": {
        "ld": "tests/testapp/testapp.ld",
        "config": "tests/testapp",
        "src": CHIP + COMMON + ["tests/testapp/app.c", "bootloader/src/panel_msg.c",
                                "bootloader/src/panel_text.c"] + USB + [TUSB + "class/cdc/cdc_device.c"],
    },
}
LVGL = "third-party/lvgl/"
FATFS = ["third-party/fatfs/" + f for f in ("ff.c", "ffunicode.c")]
BOARD = ["common/board/" + f for f in ("startup.c", "system.c", "board.c", "board_spi.c", "panel.c")]

TARGETS["app"] = {
    "assets": True,  # made first, sent in the same .uf2
    "ld": "app/app.ld",
    "config": "app/src/drive",  # its tusb_config.h before the bootloader's
    "output": "openkey",
    "src": BOARD + COMMON + ["common/image.c", "common/uf2.c"] + sources.APP + FATFS +
           [p.relative_to(ROOT).as_posix() for p in assets.sources()] +
           sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / LVGL / "src").rglob("*.c")) +
           USB + [TUSB + "class/msc/msc_device.c", TUSB + "class/cdc/cdc_device.c"],
    "defines": ["-DLV_CONF_INCLUDE_SIMPLE"],
    "includes": sources.DIRS + ["third-party/fatfs", LVGL.rstrip("/"), "build/assets"],
}
TARGETS["app_bad"] = dict(TARGETS["app"], output="openkey_bad",
                          defines=TARGETS["app"]["defines"] + ["-DOK_APP_BAD"])
TARGETS["testapp_bad"] = dict(TARGETS["testapp"], defines=["-DTESTAPP_BAD"])

CPU = ["-mcpu=cortex-m4", "-mthumb", "-mfloat-abi=soft"]
CFLAGS = CPU + ["-std=c11", "-Os", "-g", "-flto", "-ffunction-sections", "-fdata-sections",
                "-fno-common", "-Wall", "-Wextra", "-DSTM32F401xE", "-DHSE_VALUE=8000000"]
INCLUDES = ["common", "common/board", "bootloader/src", TUSB.rstrip("/"), "third-party/cmsis/core",
            "third-party/cmsis/device"]


CFLAGS.append("-ffile-prefix-map=%s=." % ROOT.as_posix())


def run(cmd):
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.stdout or r.stderr:
        print(r.stdout + r.stderr, end="")
    if r.returncode:
        sys.exit("failed: " + " ".join(cmd[:1] + cmd[-3:]))
    return r


@lru_cache(maxsize=None)
def mtime(path):
    return os.stat(path).st_mtime


def compile_one(src, obj, flags):
    """Only when the source, one of its headers or the command has changed."""
    cmd = [tool("arm-none-eabi-gcc")] + flags + ["-MMD", "-c", src, "-o", obj]
    o, dep, last = ROOT / obj, (ROOT / obj).with_suffix(".d"), (ROOT / obj).with_suffix(".cmd")
    try:
        made = o.stat().st_mtime
        names = dep.read_text().replace("\\\n", " ").split(": ", 1)[1].split()
        if last.read_text() == " ".join(cmd) and all(mtime(os.path.join(ROOT, n)) < made for n in names):
            return
    except (OSError, IndexError):
        pass
    last.unlink(missing_ok=True)
    run(cmd)
    last.write_text(" ".join(cmd))


def check_one(src, stamp, flags):
    """The printf formats of one source, its texts as plain literals; only when it has changed."""
    cmd = [tool("arm-none-eabi-gcc")] + flags + ["-DOK_TEXT_CHECK", "-fsyntax-only", "-MMD", "-MF", stamp + ".d",
                                                 "-MT", stamp, src]
    o, dep = ROOT / stamp, ROOT / (stamp + ".d")
    try:
        made = o.stat().st_mtime
        names = dep.read_text().replace("\\\n", " ").split(": ", 1)[1].split()
        if o.read_text() == " ".join(cmd) and all(mtime(os.path.join(ROOT, n)) < made for n in names):
            return
    except (OSError, IndexError):
        pass
    o.unlink(missing_ok=True)
    r = run(cmd)
    if "initializer-string" in r.stderr:
        sys.exit("%s: a TEXTS row without its end" % src)
    o.write_text(" ".join(cmd))


def build(name, pool):
    t = TARGETS[name]
    out = Path("build") / name
    stem = t.get("output", name)
    (ROOT / out / "obj").mkdir(parents=True, exist_ok=True)
    flags = CFLAGS + t.get("defines", []) + ["-I" + t["config"]]
    flags += ["-I" + i for i in INCLUDES + t.get("includes", [])]
    # LVGL has files of the same name in different folders
    objs = [(out / "obj" / (s.replace("/", "_")[:-2] + ".o")).as_posix() for s in t["src"]]
    list(pool.map(lambda p: compile_one(p[0], p[1], flags), zip(t["src"], objs)))
    if "assets" in t:
        mine = [s for s in t["src"] if s.startswith("app/src/")]
        list(pool.map(lambda s: check_one(s, (out / "obj" / (s.replace("/", "_")[:-2] + ".chk")).as_posix(), flags),
                      mine))
    elf = (out / (stem + ".elf")).as_posix()
    binary = (out / (stem + ".bin")).as_posix()
    # too many objects for one Windows command line
    rsp = (out / "objects.rsp").as_posix()
    (ROOT / rsp).write_text("\n".join(objs))
    run([tool("arm-none-eabi-gcc")] + CPU + ["-Os", "-flto", "-nostartfiles", "--specs=nano.specs",
        "--specs=nosys.specs", "-Wl,--gc-sections", "-Wl,-Map=" + (out / (stem + ".map")).as_posix(),
        "-T" + t["ld"], "@" + rsp, "-o", elf])
    run([tool("arm-none-eabi-objcopy"), "-O", "binary", elf, binary])
    size = (ROOT / binary).stat().st_size
    ram = 0
    r = subprocess.run([tool("arm-none-eabi-size"), "-A", elf], cwd=ROOT, capture_output=True, text=True)
    for line in r.stdout.splitlines():
        word = line.split()
        if len(word) == 3 and word[0] in (".data", ".bss"):
            ram += int(word[1])
    app = t.get("output", "").startswith("openkey")
    print("%s: flash %d of %d bytes, static RAM %d of %d" % (
        name, size, 32768 if name == "bootloader" else 491520, ram, APP_RAM_MOST if app else 98304))
    if app and ram > APP_RAM_MOST:
        sys.exit("%s: static RAM over the budget of %d" % (name, APP_RAM_MOST))
    if name != "bootloader":
        pack = []
        if "assets" in t:
            pack = (out / (stem + "_assets.bin")).as_posix()
            try:
                data = assets.app_pack(*SECTIONS, assets.texts_of(ROOT / elf))
            except assets.Bad as e:
                sys.exit("%s: %s" % (name, e))
            (ROOT / pack).write_bytes(data)
            table = assets.check_pack(data)[1]
            print("%s: asset pack %d of %d bytes, texts %d, images %d" % (
                name, len(data), assets.C["OK_ASSET_MAX"], table[assets.SECTION_TEXTS][1],
                table[assets.SECTION_IMAGES][1]))
            pack = ["--assets", pack]
        run([sys.executable, "tools/openkey/image.py", "pack", binary, "--version", VERSION] + pack)


SECTIONS = []  # fonts and images, made before the app is compiled


def main():
    names = [a for a in sys.argv[1:] if a != "--dev"] or list(TARGETS)
    if "--dev" in sys.argv:
        TARGETS["app"]["defines"].append("-DOK_DEV")
    if any("assets" in TARGETS[n] for n in names):
        try:
            SECTIONS.extend(assets.write())
        except assets.Bad as e:
            sys.exit("assets: %s" % e)
    with ThreadPoolExecutor(max_workers=max(2, (os.cpu_count() or 4) // 2)) as pool:
        for name in names:
            build(name, pool)


if __name__ == "__main__":
    main()

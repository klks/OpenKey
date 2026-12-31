#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make the asset pack for the SPI flash and the app's sources that read from it.

    assets.py [--out DIR]       font and image sources into DIR (default build/assets)
    assets.py flash FILE [PACK] put a pack (default the app's) into slot 0 of an SPI flash image, for the emulator

The pack holds the glyph bitmaps of the app's fonts, the app's texts and the pixels of its images. The font
descriptors stay in the app and fetch each bitmap through a loader (app/src/ui/fonts.c). The texts are the
section .ok_texts of the linked app (app/src/core/text.h). The images are those of app/src/ui/icons.c, made by
icons.py; their descriptors stay in the app, which reads the pixels row by row (app/src/ui/images.c). build.py
makes the pack after linking.
Files are written only when they change.
"""
import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).absolute().parents[2]
LVGL = ROOT / "third-party" / "lvgl" / "src" / "font"
OUT = ROOT / "build" / "assets"
APP_PACK = ROOT / "build" / "app" / "openkey_assets.bin"  # build.py's, for the emulator

FONTS = [  # name in the app, source, its public name there
    ("font_14", LVGL / "lv_font_montserrat_14.c", "lv_font_montserrat_14"),
    ("font_16", LVGL / "lv_font_montserrat_16.c", "lv_font_montserrat_16"),
    ("font_24", LVGL / "lv_font_montserrat_24.c", "lv_font_montserrat_24"),
    ("font_big", ROOT / "app" / "src" / "ui" / "font_big.c", "font_big"),
]
ICONS = ROOT / "app" / "src" / "ui" / "icons.c"
SECTION_FONTS = 1
SECTION_TEXTS = 2
SECTION_IMAGES = 3
TEXTS = ".ok_texts"

BITMAP = re.compile(r"static (?:LV_ATTRIBUTE_LARGE_CONST )?const uint8_t glyph_bitmap\[\] = \{(.*?)\n\};\n", re.S)
GLYPH = re.compile(r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), "
                   r"\.ofs_x = (-?\d+), \.ofs_y = (-?\d+)\}")
IMAGE = re.compile(r"static const uint8_t (\w+)_map\[(\w+) \* (\w+)\] = \{(.*?)\n\};\n"
                   r"const lv_image_dsc_t \1 = \{\n(.*?)\n\};\n", re.S)
HEADER = struct.Struct("<IHHIII")  # ok_asset_header_t up to the sections
SECTION = struct.Struct("<III")


class Bad(Exception):
    pass


def defines():
    text = (ROOT / "common" / "ok_layout.h").read_text()
    found = re.findall(r"^#define\s+(OK_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u?\b", text, re.M)
    return {name: int(value, 0) for name, value in found}


C = defines()
HDR_SIZE = C["OK_ASSET_HDR_SIZE"]
SECTIONS = C["OK_ASSET_SECTIONS"]
HDR_BYTES = HEADER.size + SECTIONS * SECTION.size + 4


def make_pack(sections):
    """sections: [(id, bytes)] -> the pack."""
    if len(sections) > SECTIONS:
        raise Bad("%d sections, at most %d" % (len(sections), SECTIONS))
    body, table = b"", []
    for sid, data in sections:
        table.append((sid, HDR_SIZE + len(body), len(data)))
        body += data + b"\0" * (-len(data) % 4)
    length = HDR_SIZE + len(body)
    if length > C["OK_ASSET_MAX"]:
        raise Bad("pack of %d bytes, at most %d" % (length, C["OK_ASSET_MAX"]))
    pid = zlib.crc32(body, zlib.crc32(struct.pack("<I", length)))
    if pid in (0, 0xFFFFFFFF):
        raise Bad("asset id %08X cannot be told from none" % pid)
    head = HEADER.pack(C["OK_ASSET_MAGIC"], C["OK_ASSET_VERSION"], len(table), pid, length, zlib.crc32(body))
    for i in range(SECTIONS):
        head += SECTION.pack(*(table[i] if i < len(table) else (0, 0, 0)))
    head += struct.pack("<I", zlib.crc32(head))
    return head.ljust(HDR_SIZE, b"\xff") + body


def check_pack(pack):
    """(id, {section id: (offset, length)}) of a whole, sound pack."""
    if len(pack) < HDR_SIZE:
        raise Bad("pack too short")
    magic, version, count, pid, length, crc = HEADER.unpack_from(pack)
    if magic != C["OK_ASSET_MAGIC"] or version != C["OK_ASSET_VERSION"]:
        raise Bad("not an OpenKey asset pack")
    if zlib.crc32(pack[:HDR_BYTES - 4]) != struct.unpack_from("<I", pack, HDR_BYTES - 4)[0]:
        raise Bad("pack header damaged")
    if not HDR_SIZE <= length <= len(pack) or count > SECTIONS or zlib.crc32(pack[HDR_SIZE:length]) != crc:
        raise Bad("pack damaged")
    table = {}
    for i in range(count):
        sid, off, n = SECTION.unpack_from(pack, HEADER.size + i * SECTION.size)
        if off < HDR_SIZE or off + n > length:
            raise Bad("section %d outside the pack" % sid)
        table[sid] = (off, n)
    return pid, table


def text_max():
    m = re.search(r"^#define\s+TEXT_MAX\s+(\d+)u", (ROOT / "app" / "src" / "core" / "text.h").read_text(), re.M)
    return int(m.group(1))


def elf_section(path, name):
    """The contents of a section of a 32-bit little-endian ELF file."""
    raw = Path(path).read_bytes()
    if raw[:6] != b"\x7fELF\x01\x01":
        raise Bad("%s: not a 32-bit little-endian ELF file" % path)
    shoff, = struct.unpack_from("<I", raw, 32)
    size, count, names = struct.unpack_from("<HHH", raw, 46)
    entry = lambda i: struct.unpack_from("<IIIIII", raw, shoff + i * size)  # noqa: E731
    table = entry(names)[4]
    for i in range(count):
        at, kind, _, _, off, n = entry(i)
        if raw[table + at:raw.index(b"\0", table + at)].decode() == name:
            return raw[off:off + n] if kind != 8 else bytes(n)
    raise Bad("%s: no section %s" % (path, name))


def texts_of(elf):
    """The app's texts, checked against the reader's buffer."""
    data = elf_section(elf, TEXTS)
    longest = max((len(t) for t in data.split(b"\0")), default=0) + 1
    if longest > text_max():
        raise Bad("a text of %d bytes, TEXT_MAX is %d" % (longest, text_max()))
    return data


def app_pack(fonts, images, texts):
    return make_pack([(SECTION_FONTS, fonts), (SECTION_TEXTS, texts), (SECTION_IMAGES, images)])


def font(path):
    """(bitmap bytes, bpp, [raw size of each glyph]) of an LVGL C font, plain bitmaps only."""
    text = path.read_text(encoding="utf-8").replace("\r\n", "\n")
    m = BITMAP.search(text)
    bpp = re.findall(r"\.bpp = (\d+),", text)
    if not m or len(bpp) != 1 or re.search(r"\.bitmap_format = [^0]", text) or re.search(r"\.stride = [^0]", text):
        raise Bad("%s: not a plain LVGL C font" % path.name)
    data = bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{1,2})\b", re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)))
    bpp = int(bpp[0])
    sizes = []
    for at, _, w, h, _, _ in ([int(v) for v in g] for g in GLYPH.findall(text)):
        n = (w * h * bpp + 7) // 8
        if at + n > len(data):
            raise Bad("%s: a glyph reaches past the bitmaps" % path.name)
        sizes.append(n)
    if not sizes:
        raise Bad("%s: no glyphs" % path.name)
    return text, data, bpp, sizes


def one(pattern, repl, text, what):
    out, n = re.subn(pattern, repl, text)
    if n != 1:
        raise Bad("%s: %d places for %s" % (what, n, pattern))
    return out


def font_source(name, path, public, text, bpp, at, scratch):
    """The font's C source with its bitmaps taken out and a loader in their place."""
    what = path.name
    text = BITMAP.sub("", text, count=1)
    loader = ("static const fonts_loader_t loader = {.base = {.get_glyph_bitmap_cb = fonts_glyph}, "
              ".glyphs = glyph_dsc, .at = %d, .bpp = %d};\n" % (at, bpp))
    end = text.index("\n};\n", text.index("glyph_dsc[] = {")) + 4
    text = text[:end] + "\n" + loader + text[end:]
    text = one(r"\.glyph_bitmap = glyph_bitmap,",
               ".glyph_bitmap = (const uint8_t *)&loader,\n    .are_glyphs_dynamic_loaded = true,\n"
               "    .glyph_bitmap_len = %d," % scratch, text, what)
    text = re.sub(r"\.static_bitmap = 1", ".static_bitmap = 0", text)
    text = re.sub(r"\bLV_FONT_MONTSERRAT_\d+\b", "OK_PACK_FONT", text)
    text = re.sub(r"\b%s\b" % public, name + "_pack", text)
    if "const lv_font_t %s_pack = {" % name not in text:
        raise Bad("%s: no public font %s" % (what, public))
    return ("/* Made by tools/openkey/assets.py from %s. Do not edit. */\n#include \"fonts.h\"\n\n" %
            path.relative_to(ROOT).as_posix()) + text


def images(path=ICONS):
    """[(name, width, height, pixels)] of icons.c, a byte a pixel."""
    text = path.read_text(encoding="utf-8").replace("\r\n", "\n")
    size = {k: int(v) for k, v in re.findall(r"^#define\s+(\w+)\s+(\d+)\s*$", path.with_suffix(".h").read_text(), re.M)}
    out = []
    for name, w, h, data, dsc in IMAGE.findall(text):
        pixels = bytes(int(v) for v in re.findall(r"\d+", data))
        if ".cf = LV_COLOR_FORMAT_A8," not in dsc or len(pixels) != size[w] * size[h]:
            raise Bad("%s: %s is not a plain A8 image" % (path.name, name))
        out.append((name, size[w], size[h], pixels))
    if not out or len(out) != text.count("lv_image_dsc_t "):
        raise Bad("%s: %d images found" % (path.name, len(out)))
    return out


def image_source(found):
    """The descriptors, each with the place of its pixels in the images section as its data."""
    out = ["/* Made by tools/openkey/assets.py from %s. Do not edit. */" % ICONS.relative_to(ROOT).as_posix(),
           '#include "icons.h"', '#include "images.h"', ""]
    at = 0
    for name, w, h, pixels in found:
        out += ["static const uint32_t %s_at = %d;" % (name, at),
                "const lv_image_dsc_t %s = {" % name,
                "    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .flags = IMAGE_IN_PACK,",
                "               .w = %d, .h = %d, .stride = %d}," % (w, h, w),
                "    .data_size = %d," % len(pixels),
                "    .data = (const uint8_t *)&%s_at," % name,
                "};"]
        at += len(pixels)
    return "\n".join(out + [""])


def generate():
    """{file name: bytes} of the sources, the fonts section and the images section."""
    fonts, blob, scratch = [], b"", 0
    for name, path, public in FONTS:
        text, data, bpp, sizes = font(path)
        fonts.append((name, path, public, text, bpp, len(blob)))
        blob += data
        scratch = max(scratch, max(sizes))
    scratch += -scratch % 4
    out = {}
    for name, path, public, text, bpp, at in fonts:
        out["pack_%s.c" % name] = font_source(name, path, public, text, bpp, at, scratch).encode()
    out["assets_gen.h"] = ("/* Made by tools/openkey/assets.py. Do not edit. */\n"
                           "#ifndef ASSETS_GEN_H\n#define ASSETS_GEN_H\n\n"
                           "#define ASSETS_GLYPH_MAX %du /* the largest glyph bitmap */\n\n#endif\n" %
                           scratch).encode()
    found = images()
    if max(w for _, w, _, _ in found) > scratch:
        raise Bad("an image is wider than the glyph buffer of %d bytes" % scratch)
    out["pack_images.c"] = image_source(found).encode()
    return out, blob, b"".join(pixels for _, _, _, pixels in found)


def write(out=OUT):
    """Write what changed; returns the fonts and the images section."""
    out.mkdir(parents=True, exist_ok=True)
    files, fonts, pixels = generate()
    for name, data in files.items():
        p = out / name
        if not p.exists() or p.read_bytes() != data:
            p.write_bytes(data)
    return fonts, pixels


def sources(out=OUT):
    return sorted((out / ("pack_%s.c" % name)) for name in [f[0] for f in FONTS] + ["images"])


def flash(path, pack):
    """Slot 0 of ASSETS in an SPI image; made if missing, else changed in place."""
    at = None
    for line in (ROOT / "common" / "ok_layout.h").read_text().splitlines():
        m = re.match(r"\s*X\(ASSETS,\s*(0x[0-9A-Fa-f]+)u", line)
        if m:
            at = int(m.group(1), 16)
    image = bytearray(path.read_bytes()) if path.exists() else bytearray()
    end = at + C["OK_ASSET_SLOT_SIZE"] * 2
    if len(image) < end:
        image += b"\xff" * (end - len(image))
    image[at:end] = b"\xff" * (end - at)
    image[at:at + len(pack)] = pack
    path.write_bytes(bytes(image))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, default=OUT)
    sub = ap.add_subparsers(dest="cmd")
    f = sub.add_parser("flash")
    f.add_argument("file", type=Path)
    f.add_argument("pack", type=Path, nargs="?", default=APP_PACK)
    args = ap.parse_args()
    try:
        fonts, pixels = write(args.out)
        if args.cmd != "flash":
            print("assets: fonts %d bytes, images %d bytes" % (len(fonts), len(pixels)))
            return
        pack = args.pack.read_bytes()
        pid, table = check_pack(pack)
        flash(args.file, pack)
    except (Bad, OSError) as e:
        sys.exit("assets: %s" % e)
    size = [table.get(s, (0, 0))[1] for s in (SECTION_FONTS, SECTION_TEXTS, SECTION_IMAGES)]
    print("assets: pack %d bytes, id %08X, fonts %d bytes, texts %d bytes, images %d bytes" % (len(pack), pid, *size))


if __name__ == "__main__":
    main()

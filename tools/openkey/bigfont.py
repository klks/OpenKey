#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Take the glyphs of the Frequency page's number out of LVGL's Montserrat into app/src/ui/font_big.c.

The source is a font LVGL ships as C: 4 bits per pixel, not compressed. Kerning is left out.
The glyphs keep their licence, app/assets/OFL.txt.
"""
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).absolute().parents[2]
SIZE = 44  # "444.4 kHz", the widest, is 224 px: the screen less 8 on each side
SOURCE = ROOT / "third-party" / "lvgl" / "src" / "font" / ("lv_font_montserrat_%d.c" % SIZE)
OUT_C = ROOT / "app" / "src" / "ui" / "font_big.c"
CHARS = " .0123456789MHkz"  # by code point below
GLYPH = re.compile(r"\{\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), "
                   r"\.ofs_x = (-?\d+), \.ofs_y = (-?\d+)\}")


def source_hash():
    h = hashlib.sha256(SOURCE.read_bytes().replace(b"\r\n", b"\n"))
    h.update(CHARS.encode())
    return h.hexdigest()


def glyphs():
    """[(code point, adv_w, box_w, box_h, ofs_x, ofs_y, bitmap)] of CHARS."""
    text = SOURCE.read_text(encoding="utf-8")
    if "--bpp 4" not in text or "--no-compress" not in text or \
            not re.search(r"\.range_start = 32, .range_length = 95, .glyph_id_start = 1", text):
        sys.exit("bigfont: %s is not the kind of font expected" % SOURCE.name)
    bitmap = text[text.index("glyph_bitmap[] = {"):text.index("GLYPH DESCRIPTION")]
    bitmap = bytes(int(v, 16) for v in re.findall(r"0x[0-9a-f]{1,2}\b", re.sub(r"/\*.*?\*/", "", bitmap, flags=re.S)))
    table = [[int(v) for v in m] for m in GLYPH.findall(text)]
    out = []
    for c in sorted(CHARS, key=ord):
        at, adv, w, h, x, y = table[ord(c) - 31]
        size = (w * h + 1) // 2
        out.append((ord(c), adv, w, h, x, y, bitmap[at:at + size]))
    return out


def c_source():
    got = glyphs()
    drawn = [g for g in got if g[3]]
    base = max(0, -min(g[5] for g in drawn))
    line = max(g[5] + g[3] for g in drawn) + base
    first = got[0][0]
    out = ["/* SPDX-License-Identifier: OFL-1.1 */",
           "/* Glyphs of Montserrat (app/assets/OFL.txt), %d px, from LVGL's C font." % SIZE,
           " * Made by tools/openkey/bigfont.py. Do not edit.",
           " * sources: %s */" % source_hash(),
           '#include "lvgl.h"', "",
           "static const uint8_t glyph_bitmap[] = {"]
    for cp, *_, data in got:
        out.append("    /* U+%04X */" % cp)
        for i in range(0, len(data), 16):
            out.append("    " + "".join("0x%02x," % v for v in data[i:i + 16]))
    out += ["};", "", "static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {", "    {0},"]
    at = 0
    for _, adv, w, h, x, y, data in got:
        out.append("    {.bitmap_index = %d, .adv_w = %d, .box_w = %d, .box_h = %d, .ofs_x = %d, .ofs_y = %d}," %
                   (at, adv, w, h, x, y))
        at += len(data)
    out += ["};", "",
            "static const uint16_t unicode_list[] = {",
            "    " + " ".join("%d," % (g[0] - first) for g in got),
            "};", "",
            "static const lv_font_fmt_txt_cmap_t cmaps[] = {",
            "    {.range_start = %d, .range_length = %d, .glyph_id_start = 1, .unicode_list = unicode_list," %
            (first, got[-1][0] - first + 1),
            "     .list_length = %d, .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY}," % len(got),
            "};", "",
            "static const lv_font_fmt_txt_dsc_t font_dsc = {",
            "    .glyph_bitmap = glyph_bitmap,",
            "    .glyph_dsc = glyph_dsc,",
            "    .cmaps = cmaps,",
            "    .cmap_num = 1,",
            "    .bpp = 4,",
            "};", "",
            "const lv_font_t font_big = {",
            "    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,",
            "    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,",
            "    .line_height = %d," % line,
            "    .base_line = %d," % base,
            "    .static_bitmap = 1,",
            "    .dsc = &font_dsc,",
            "};", ""]
    return "\n".join(out)


def main():
    OUT_C.write_bytes(c_source().encode())
    print("bigfont: %d glyphs, %d bytes of bitmaps" % (len(CHARS), sum(len(g[6]) for g in glyphs())))


if __name__ == "__main__":
    main()

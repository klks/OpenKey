#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Draw app/assets/icons/*.svg as 32 x 32 alpha masks, and the About logo, into app/src/ui/icons.c and icons.h.
Needs Pillow. The build does not compile icons.c: assets.py takes the pixels into the asset pack.

Knows what these icons use: stroked paths (M L H V A Z), rects and circles.
"""
import hashlib
import math
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).absolute().parents[2]
SVG = ROOT / "app" / "assets" / "icons"
LOGO = ROOT / "app" / "assets" / "logo_about.png"
OUT_C = ROOT / "app" / "src" / "ui" / "icons.c"
OUT_H = ROOT / "app" / "src" / "ui" / "icons.h"
SIZE = 32
LOGO_W, LOGO_H = 127, 60
FINE = 8          # drawn this much larger, then averaged
STEP = 0.5        # between stamps, in fine pixels


def names():
    return sorted(p.stem for p in SVG.glob("*.svg"))


def source_hash():
    h = hashlib.sha256()
    for name in names():
        h.update(name.encode() + b"\0" + (SVG / (name + ".svg")).read_bytes().replace(b"\r\n", b"\n") + b"\0")
    h.update(LOGO.read_bytes())
    return h.hexdigest()


def arc(p0, rx, ry, turn, large, sweep, p1):
    """Points of an SVG elliptical arc (SVG 1.1, F.6)."""
    if p0 == p1:
        return []
    rx, ry = abs(rx), abs(ry)
    if not rx or not ry:
        return [p1]
    phi = math.radians(turn)
    cos, sin = math.cos(phi), math.sin(phi)
    dx, dy = (p0[0] - p1[0]) / 2, (p0[1] - p1[1]) / 2
    x, y = cos * dx + sin * dy, -sin * dx + cos * dy
    grow = math.sqrt(max(1.0, x * x / (rx * rx) + y * y / (ry * ry)))
    rx, ry = rx * grow, ry * grow
    den = rx * rx * y * y + ry * ry * x * x
    k = math.sqrt(max(0.0, (rx * rx * ry * ry - den) / den))
    if large == sweep:
        k = -k
    cx, cy = k * rx * y / ry, -k * ry * x / rx
    mx, my = cos * cx - sin * cy + (p0[0] + p1[0]) / 2, sin * cx + cos * cy + (p0[1] + p1[1]) / 2
    a0 = math.atan2((y - cy) / ry, (x - cx) / rx)
    span = math.atan2((-y - cy) / ry, (-x - cx) / rx) - a0
    if sweep and span < 0:
        span += 2 * math.pi
    elif not sweep and span > 0:
        span -= 2 * math.pi
    n = max(2, int(abs(span) * max(rx, ry) * 8))
    out = []
    for i in range(1, n + 1):
        a = a0 + span * i / n
        u, v = rx * math.cos(a), ry * math.sin(a)
        out.append((cos * u - sin * v + mx, sin * u + cos * v + my))
    return out


def path_lines(d):
    """The polylines of a path."""
    words = re.findall(r"[A-Za-z]|[-+]?(?:\d*\.\d+|\d+\.?)", d)
    lines, line, at, start, i, cmd = [], [], (0.0, 0.0), (0.0, 0.0), 0, ""

    def take(n):
        nonlocal i
        got = [float(w) for w in words[i:i + n]]
        i += n
        return got

    while i < len(words):
        if words[i].isalpha():
            cmd = words[i]
            i += 1
        low, rel = cmd.lower(), cmd.islower()
        ox, oy = at if rel else (0.0, 0.0)
        if low == "z":
            line.append(start)
            at = start
            continue
        if low == "m":
            x, y = take(2)
            at = start = (ox + x, oy + y)
            line = [at]
            lines.append(line)
            cmd = "l" if rel else "L"
            continue
        if low == "l":
            x, y = take(2)
            to = (ox + x, oy + y)
        elif low == "h":
            to = (ox + take(1)[0], at[1])
        elif low == "v":
            to = (at[0], oy + take(1)[0])
        elif low == "a":
            rx, ry, turn, large, sweep, x, y = take(7)
            to = (ox + x, oy + y)
        else:
            sys.exit("icons: path command %r is not supported" % cmd)
        line.extend(arc(at, rx, ry, turn, bool(large), bool(sweep), to) if low == "a" else [to])
        at = to
    return lines


def rect_lines(x, y, w, h, r):
    r = min(r, w / 2, h / 2)
    d = "M%f %f H%f" % (x + r, y, x + w - r)
    for corner_to, then in (((x + w, y + r), "V%f" % (y + h - r)), ((x + w - r, y + h), "H%f" % (x + r)),
                            ((x, y + h - r), "V%f" % (y + r)), ((x + r, y), "")):
        d += " A%f %f 0 0 1 %f %f %s" % ((r, r) + corner_to + (then,))
    return path_lines(d)


def shapes(root):
    for e in root:
        tag = e.tag.split("}")[-1]
        a = e.attrib
        if set(a) & {"transform", "style", "fill", "stroke", "stroke-width"}:
            sys.exit("icons: styles of single shapes are not supported")
        if tag == "path":
            yield from path_lines(a["d"])
        elif tag == "rect":
            yield from rect_lines(float(a["x"]), float(a["y"]), float(a["width"]), float(a["height"]),
                                  float(a.get("rx", 0)))
        elif tag == "circle":
            cx, cy, r = float(a["cx"]), float(a["cy"]), float(a["r"])
            yield from path_lines("M%f %f a%f %f 0 1 1 %f 0 a%f %f 0 1 1 %f 0" %
                                  (cx - r, cy, r, r, 2 * r, r, r, -2 * r))
        else:
            sys.exit("icons: <%s> is not supported" % tag)


def draw(path):
    """SIZE x SIZE alpha bytes. Round caps and joins: the stroke is a disc run along every line."""
    from PIL import Image, ImageDraw

    root = ET.parse(path).getroot()
    a = root.attrib
    box = [float(v) for v in a["viewBox"].split()]
    if box[:2] != [0, 0] or box[2] != box[3] or a.get("fill") != "none" or \
            a.get("stroke-linecap") != "round" or a.get("stroke-linejoin") != "round":
        sys.exit("icons: %s: square viewBox, no fill, round caps and joins expected" % path.name)
    scale = SIZE * FINE / box[2]
    r = float(a["stroke-width"]) * scale / 2
    big = Image.new("L", (SIZE * FINE, SIZE * FINE), 0)
    pen = ImageDraw.Draw(big)

    def stamp(x, y):
        # pixels whose centre lies within the disc
        for py in range(math.ceil(y - r - 0.5), math.floor(y + r - 0.5) + 1):
            half = math.sqrt(max(0.0, r * r - (py + 0.5 - y) ** 2))
            x0, x1 = math.ceil(x - half - 0.5), math.floor(x + half - 0.5)
            if x1 >= x0:
                pen.line([(x0, py), (x1, py)], fill=255)

    for line in shapes(root):
        points = [(x * scale, y * scale) for x, y in line]
        stamp(*points[0])
        for (x0, y0), (x1, y1) in zip(points, points[1:]):
            n = max(1, math.ceil(math.hypot(x1 - x0, y1 - y0) / STEP))
            for i in range(1, n + 1):
                stamp(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n)
    return big.resize((SIZE, SIZE), Image.BOX).tobytes()


def logo():
    """LOGO_W x LOGO_H alpha bytes: white on black is the mask."""
    from PIL import Image

    with Image.open(LOGO) as im:
        return im.convert("L").resize((LOGO_W, LOGO_H), Image.BOX).tobytes()


def c_image(name, pixels, width, height):
    w, h = width[0], height[0]
    out = ["static const uint8_t %s_map[%s * %s] = {" % (name, width[1], height[1])]
    for y in range(h):
        out.append("    " + "".join("%d," % v for v in pixels[y * w:(y + 1) * w]))
    out += ["};",
            "const lv_image_dsc_t %s = {" % name,
            "    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,",
            "               .w = %s, .h = %s, .stride = %s}," % (width[1], height[1], width[1]),
            "    .data_size = sizeof %s_map," % name,
            "    .data = %s_map," % name,
            "};",
            ""]
    return out


def c_source():
    out = ["/* SPDX-License-Identifier: MIT */",
           "/* Made by tools/openkey/icons.py from app/assets/. Do not edit.",
           " * sources: %s */" % source_hash(),
           '#include "icons.h"', ""]
    for name in names():
        out += c_image("icon_" + name, draw(SVG / (name + ".svg")), (SIZE, "ICON_SIZE"), (SIZE, "ICON_SIZE"))
    out += c_image("logo_about", logo(), (LOGO_W, "LOGO_W"), (LOGO_H, "LOGO_H"))
    return "\n".join(out)


def c_header():
    out = ["/* SPDX-License-Identifier: MIT */",
           "/* Made by tools/openkey/icons.py. Do not edit. */",
           "#ifndef OK_APP_ICONS_H", "#define OK_APP_ICONS_H", "",
           '#include "lvgl.h"', "", "#define ICON_SIZE %d" % SIZE,
           "#define LOGO_W    %d" % LOGO_W, "#define LOGO_H    %d" % LOGO_H, ""]
    out += ["extern const lv_image_dsc_t icon_%s;" % name for name in names()]
    out += ["extern const lv_image_dsc_t logo_about;", "", "#endif", ""]
    return "\n".join(out)


def main():
    OUT_C.write_bytes(c_source().encode())
    OUT_H.write_bytes(c_header().encode())
    print("icons: %d and the logo written" % len(names()))


if __name__ == "__main__":
    main()

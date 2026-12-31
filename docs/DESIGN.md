# OpenKey look: "Keyway"

Sources are in `app/assets/`. They are SVG, except the logo on the About page.

## Colours

Each hex value but red survives the panel's RGB565 format unchanged.

| use | hex | RGB565 |
|---|---|---|
| ground | `#101418` | `0x10A3` |
| antenna-coil lines | `#212831` | `0x2146` |
| tile | `#212429` | `0x2125` |
| text | `#EFF3F7` | `0xEF9E` |
| brass: icons, logo, selected tile | `#EFB64A` | `0xEDA9` |
| red: warnings, what forbids a start | `#E5604D` | `0xE309` |

Text and icon on a selected tile use the ground colour.

## Background

Eight nested rounded outlines in flat colour, no gradient, so there is no banding.
It can be drawn from rectangles in code, with no 150 KB picture to load.

## Icons

- Eight icons, one colour, drawn on a 24-unit grid for display at 32 x 32 px.
- White in the source so that LVGL can recolour them. As an 8-bit alpha mask one
  icon is 1 KB, and the selected state needs no second picture.
- One file per tile in `app/assets/icons/`, named after the tile. `tools/openkey/icons.py` turns
  them into a C file, whose pixels go into the asset pack (`UI.md`, "Images"); the build needs no picture tools.

## Logo on the About page

A key lying on its side, its bow an open ring, radio waves going out to the right.

- Source: `app/assets/logo_about.png`, 592 x 280, white on black, made with an image generator.
- On the unit: 127 x 60 px in brass on the ground colour, an 8-bit alpha mask of 7.5 KB made by
  `tools/openkey/icons.py`, like the icons.
- Centred below the page title, the lines of text under it.

## Main menu, 240 x 320

The eight items: `APP.md`.

- Header: 26 px, with the name on the left and the battery on the right.
- Grid: 2 columns x 4 rows from (8, 26), 224 x 286 px, 6 px gap, corner radius 6.
  All eight functions are visible, so it never scrolls.
- Tile: a 32 px icon, 4 px gap, then one label line in Montserrat 14, at most 101 px wide.
- Large numbers (Frequency page): `font_big`, Montserrat 44 with only digits, full stop, space and `kMHz`, made by
  `tools/openkey/bigfont.py` from the font LVGL ships. Licence: `app/assets/OFL.txt`.

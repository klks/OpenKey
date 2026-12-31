# OpenKey: start here

OpenKey is an open firmware for the CopyKEY X6 and X100, handheld RFID/NFC copiers. It replaces the
vendor's firmware completely: new bootloader, new app with an LVGL user interface, English only,
no cloud, no encryption or obfuscation.

## Hardware

STM32F401RE (Cortex-M4, 84 MHz, 512 KB flash, 96 KB RAM), 8 MB SPI flash, 240x320 RGB565 panel on
the same SPI bus, 13 keys, no touch, USB full speed. Debug port: SWD, 3.3 V.

Both models use the same PCB; the X6 has a few more parts fitted. X6: lithium cell, X100: four AA
batteries. One firmware serves both, so a part that is missing must be noticed at run time and only
switch off its own function.

The firmware needs the 512 KB / 96 KB processor (device ID `0x433`). The X100 comes with 512 KB of flash too, so
neither model needs another processor.

## Where things are

| path | what |
|---|---|
| `bootloader/` | OpenKey bootloader, `0x08000000`, at most 32 KB |
| `app/` | the app, from `0x08008000`; `app/src/`: a folder per area, below; `app/sources.py`: its sources, for build and tests |
| `common/` | code and data layouts shared by bootloader and app |
| `tools/openkey/` | PC scripts: images, commands and updates over USB, finding keys, icons |
| `tools/openkey/solvers/` | the built key solvers, not in git: `docs/KEYS.md` |
| `tools/solvers/` | Proxmark3's key solvers as source, and `build.py`. **GPL-3.0**, see Licences |
| `tools/tags/` | your own card dumps, not in git |
| `tools/emulator/` | STM32 emulator, reduced to this board. **GPL-3.0**, see Licences |
| `tests/` | tests that run on the PC |
| `third-party/` | LVGL, TinyUSB, FatFs, CMSIS; do not edit |
| `docs/` | design and results; `docs/spec/` holds the clean-room specifications |
| `docs/log/` | status and test logs, local; not in git |
| `build.py` | builds bootloader, app and test apps into `build/`; `BIN` = compiler folder |
| `build/` | all output; not in git |

| `app/src/` | what |
|---|---|
| `core/` | start-up, main loop, settings, texts, sound, screen times |
| `ui/` | the pages (LVGL) and the keys |
| `cmd/` | the serial commands |
| `cards/` | the card in memory, its files, edits, saved cards, key lists |
| `read/`, `write/` | READ and WRITE (with ERASE) as jobs stepped from the main loop |
| `hf/` | 13.56 MHz: reader chip, ISO 14443, Mifare Classic, NTAG, NSC, FeliCa, acting as a card |
| `lf/` | 125 kHz: tag types and formats, SIMULATE |
| `freq/` | measuring an unknown reader |
| `test/` | the hardware test and its report |
| `drive/` | the USB drive and serial port, updates, assets |
| `net/` | WiFi |
| `hw/` | drivers: all that touches the board's registers; the PC tests use `tests/app/fakes/` or registers in memory |

## What to read

| for | read |
|---|---|
| what the app does, menu, cards | `docs/APP.md` |
| look and colours | `docs/DESIGN.md` |
| main menu, settings, screen times, sound | `docs/MENU.md` |
| the card page: detect, read, edit, its keys | `docs/CARD.md` |
| reading a card: steps, commands | `docs/READ.md` |
| writing a card: steps, safeguards | `docs/WRITE.md` |
| copying a card onto a phone or wristband | `docs/PHONE.md` |
| erasing a card: what goes, what stays | `docs/ERASE.md` |
| acting as a card: page, sending | `docs/SIMULATE.md` |
| hardware test | `docs/TEST.md` |
| measuring an unknown reader | `docs/FREQUENCY.md` |
| finding Mifare Classic keys, for cards one owns or may test | `docs/KEYS.md` |
| saved cards: files, names, pages | `docs/SAVE.md` |
| UI rules, memory budget, drawing times | `docs/UI.md` |
| turning an X100 into an X6: U8, WiFi, reader chip | `docs/UPGRADES.md` |
| using WiFi: pages, password entry, commands | `docs/WIFI.md` |
| bootloader, start-up, recovery | `docs/BOOTLOADER.md` |
| SPI flash layout, updates, the USB drive | `docs/SPI_LAYOUT.md` |
| app base: drive, updates, serial commands | `docs/APP_BASE.md` |
| clean-room rules, hardware facts | `docs/spec/README.md`, `docs/spec/board.md` |

## Setting up

Developed on Windows 11 with Git Bash. Other systems are untested.

1. **Compiler:** GNU Arm Embedded Toolchain 10.3-2021.10 (GCC 10.3.1), on `PATH` or its folder in `BIN`.
2. **Python** 3.11 or newer (3.12 in use), in a virtual environment in the repo root (not in git):
   `python -m venv .venv`, then with its Python `-m pip install -e "tools/emulator[dev]" pyserial`.
3. **C compiler for the PC tests:** gcc, clang or Visual Studio.
4. **J-Link** or another SWD probe to install the bootloader; pads: `docs/BOOTLOADER.md`, "J-Link". SEGGER device name `STM32F401RE`.

Build: `python build.py`, much faster with the repo on a local disk. Tests:
`python tests/bootloader/run_tests.py` and `python tests/app/run_tests.py`. Commands, updates and
screenshots over USB: `python tools/openkey/unit.py`. The emulator comes
with step 2; its board is `tools/emulator/devices/openkey/board.yaml`.

Paths are relative to the repo.

## Rules

- MIT licence for everything new, and no absolute or personal paths.
- Clean room: hardware and card knowledge comes from the specifications in `docs/spec/`, datasheets
  and public standards, never from another firmware's code. Rules: `docs/spec/README.md`.
- No GPL code in the firmware. Check the licence before adding anything.
- Never edit `third-party/`.
- The user interface must stay reachable for a script: every page can be listed, opened, read and
  captured by command, no page blocks, every wait has a time limit.
- Test on the hardware when that is quicker or tells more; use the emulator when the hardware
  cannot show it.
- Comments short and direct. Reasons belong in the commit message or `docs/`.
- `docs/` describes how things are. No status, test dates or logs outside `docs/log/`.
- LVGL is built with `-Os`; with `-O2` it exceeds the flash budget.
- Texts for the user or the serial port are written `T("...")` (`docs/UI.md`, "Texts"). Not so: anything
  parsed or compared, page names, command names, what goes into files, what a script needs without the
  asset pack, boot, crash and SPI flash errors, texts used in interrupts.

## Before touching a unit

- Read the device ID at `0xE0042000` and the flash size at `0x1FFF7A22`: only `0x433` in the lower 12 bits
  with 512 KB fits.
- A stock X6 or X100 is read protected (RDP level 1): its internal flash cannot be read out, so there is no backup.
- Never let a probe "unlock" or "unsecure" a protected unit unless its original firmware may be lost: that erases the whole
  internal flash.
- The original firmware takes over the debug pins: a probe connects only in the first seconds after
  a restart. With OpenKey it connects whenever the WiFi module is not in use.
- OpenKey erases the original firmware's saved cards and settings from the SPI flash. It asks on
  screen first.

## Licences

`LICENSE` (MIT) covers this repo except `third-party/` (see `third-party/README.md`),
`app/src/ui/font_big.c` (Montserrat glyphs, OFL-1.1, `app/assets/OFL.txt`),
`tools/emulator/` (GPL-3.0-or-later, its `svd/` under ST's own licence) and `tools/solvers/` (Proxmark3's code,
GPL-3.0-or-later; `build.py` there is MIT). The emulator is a separate test tool; do not copy its code
into the firmware. Do not edit the solvers' source, and copy nothing from it into the firmware or the PC scripts:
the scripts only start the built programs.

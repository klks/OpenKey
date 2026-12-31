# OpenKey SPI flash layout

2 MB for the firmware and a 6 MB drive. Updates are files dropped onto the drive: checked, then
confirmed on screen. The chip is 8 MB (W25Q64 or EN25QH64, see `spec/board.md`), erased in 4 KB
sectors, and shares its bus with the panel.

## Layout

The first 2 MB belong to the firmware and are never visible to a PC. The last 6 MB are the drive.

| offset | size | content |
|---|---|---|
| `0x000000` | 8 KB | layout header, two copies: magic, version, table of areas, CRC |
| `0x002000` | 8 KB | update state, two copies |
| `0x004000` | 16 KB | settings, written as a log over 4 sectors |
| `0x008000` | 32 KB | reserved for a crash and event log |
| `0x010000` | 512 KB | new firmware, waiting to be installed |
| `0x090000` | 512 KB | previous firmware, for going back |
| `0x110000` | 448 KB | asset packs that come with the app, two slots of 224 KB |
| `0x180000` | 512 KB | journal for the unit's own changes to the drive: 4 KB record, 32 sectors; from `0x1C0000` 80 KB for the copy of the key lists and remembered keys; the rest reserved |
| `0x200000` | 6 MB | **OPENKEY drive**, FAT, 4 KB sectors |

- Everything the unit needs to start and to recover is outside the drive. A PC can wreck or
  format the drive without harming the unit.
- Two copies or a log everywhere state is kept: losing power during a write leaves the old value.
- The table is defined once and used by the bootloader, the firmware and the PC scripts.

## Asset packs

Read-only data the app needs but keeps out of its own flash: the glyph bitmaps of its fonts,
its texts and the pixels of its icons and logo. Made by `build.py` with `tools/openkey/assets.py`
after linking the app; layout in `common/ok_layout.h`.

- Two slots, `0x110000` and `0x148000`. A pack is at most 220 KB; the last 4 KB of a slot holds the
  header while the pack arrives.
- Header, 256 bytes: magic `OKAS`, version, pack ID, length, CRC-32 of the contents, a table of up
  to 8 numbered sections (ID, offset, length), CRC of the header. Sections: 1 fonts, 2 texts,
  3 images.
- Pack ID: a CRC over length and contents. The app header holds the ID of the pack it was built
  with, and the app uses only a slot with that ID and a right CRC.
- The fonts section holds the glyph bitmaps one after the other; the glyph tables stay in the app.
- The texts section is the app's linker section `.ok_texts` as it is: a text at address
  `0x91000000 + n` is at offset `n`, each ending in a zero byte (`UI.md`, "Texts").
- The images section holds the pixels of the icons and the logo one after the other, a byte each, row by
  row; sizes and places stay in the app (`UI.md`, "Images").
- No pack, or a damaged one: stand-in fonts and texts and no images, see `UI.md`.

## Settings

Records of 32 bytes, written one after the other; the newest with a right checksum counts. A byte of the data never changes
its meaning: a new setting takes a byte that was free, and a record says how many bytes its writer knew. Bytes that a
firmware does not know it ignores. Only if a meaning has to change is the record's version raised; a firmware takes the
defaults for a record of a newer version than its own.

## The drive

```
OPENKEY/
  README.TXT
  update/     drop an update file here (the top folder works too)
  cards/      one Flipper Zero file per saved card
  keys/       key lists, .txt or .dic (KEYS.md)
  logs/       reports from the unit: test.txt, captured.txt
```

FAT and not littlefs, which survives power loss better, because a PC cannot open littlefs.
Card files are written under a temporary name and then renamed. Every sector the unit changes for that goes
into the journal first; one record with checksums commits them, then they are copied into place. A power cut
before the record leaves the old state, after it the next start finishes the copy. Only one side writes at a time:
while the PC has the drive, the firmware does not touch it.

A record that could not be committed is voided, and again before its slots are reused. Every slot is checked against its
checksum before it is copied.

A PC writes the file table in place, so a cut can tear it, and the firmware reads the first copy only. When mounting, if the
first copy is not sound and the second is, the second is copied over it; not while the PC has written in the last 2 s. Sound:
the media byte and reserved entries are there, every entry is free, bad, an end or a cluster that exists, and the sector
does not end blank. Two sound copies that differ are left: the PC may be between them.

The key lists are only read (the unit writes `remembered.txt` itself, `KEYS.md`): into a copy outside the drive, once
the PC has been quiet for 2 s.

| offset | size | content |
|---|---|---|
| `0x1C0000` | 32 KB | slot 0 of the copy |
| `0x1C8000` | 32 KB | slot 1 |
| `0x1D0000` | 16 KB | scratch while a copy is made: 8192 key numbers of two bytes, to find duplicates |

- A slot is a header of 36 bytes, then six bytes a key: up to 1000 remembered keys, then up to 4000 of the lists.
- Header: magic `OKKL`, stamp of the files and limits, keys, files, bad lines, duplicates, limits hit, CRC of the keys,
  remembered keys, sequence number, CRC of the header.
- A new copy goes into the other slot, header last, then the old header is erased. Of two whole slots the one with the
  newer sequence number counts.
- A slot that is not whole counts as none. With none, the copy is made again from the drive.
- A copy of the one-slot layout (slot 0, sequence number 0, at most 1500 keys) is a slot like any other.

The USB port offers the drive and the harness commands at the same time, so that a
harness can reach every page while the drive is mounted. The chip has enough endpoints for
both.

## Updating by file

**Copy `openkey.uf2` onto the OPENKEY drive. Press OK. Done.**

- One file for every unit. Nothing is encrypted, tied to a chip or prepared per unit, and no PC
  program, driver or login is needed. A script installs in the same way: it copies the file.
- No eject needed. Every 512-byte block of a UF2 file says where it belongs and how many there
  are, so the unit knows by itself when the file is complete.
- Same file and same receiving code in the app and in the recovery drive.
- The unit watches blocks as they arrive and does not search the drive. A file left lying there
  is not offered again, and nothing has to be renamed or deleted.

`openkey.uf2` holds two parts, each with its own UF2 family and numbering: the asset pack first,
then the app. `tools/openkey/image.py` writes and checks both.

What the unit does by itself:

1. Puts the pack into the slot that does not hold its own pack, writes the header last, then checks
   it. Puts the app into the "new" area and checks board, size and checksum. The app is offered
   only when the pack it needs is there.
2. Shows the version and asks for OK. A harness can confirm by command.
3. Restarts. The bootloader keeps the running firmware as "previous" and installs the new one.
4. If the new firmware does not run, the bootloader puts the previous one back.

The same app with its pack missing: the pack goes in, the app is not installed again and the unit
does not restart. The fonts, texts and images switch at once.

If the firmware does not start at all: hold OTHER or BACK at power-on and copy the same file. The
recovery drive takes the app part only and leaves the packs alone; the app then runs with stand-in
fonts and texts and without images until `openkey.uf2` is copied again.

The checksum catches damage, not forgery: whoever can reach the drive can install firmware.

## Commands from the PC

The app shows up as the
drive plus a serial port that takes readable text lines, such as `pages` or `open home`, so a
harness, a script or any terminal program can drive it.

## Coming from the original firmware

- Its saved cards, settings and WiFi passwords are erased without a backup, over the whole chip, so
  that no password stays behind in unused sectors. Only the app's own asset pack is kept.
- The first start says so on screen and asks for OK before it erases anything.

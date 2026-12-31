# Saved cards

What "Saved cards" in `APP.md` does, in detail: saving the card just read, the list, renaming, deleting. Writing
(`WRITE.md`) and simulating (`SIMULATE.md`) start from the same card in memory.

## Files

One text file per card in `cards/` on the drive, in the format of the Flipper Zero, so that both can use it.

Mifare Classic, `.nfc`:

```
Filetype: Flipper NFC device
Version: 4
Device type: Mifare Classic
UID: BA E2 7C 9D
ATQA: 00 02
SAK: 18
Mifare Classic type: 4K
Data format version: 2
Block 0: BA E2 7C 9D B9 18 02 00 46 44 53 37 30 56 30 31
Block 1: ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??
```

- ATQA in this version has the high byte first; the card sends the low byte first.
- Every block is written; `??` stands for each unknown byte, also inside a trailer. Known keys are in the trailers.
- Types are `MINI`, `1K`, `4K`. What the format does not know goes into comment lines at the end, which start with `#` and
  which only OpenKey reads:
  - 18 sectors: type `1K` with blocks 0 to 63, then `# OpenKey type: 1K 18 sectors` and `# Block 64:` to `# Block 71:`.
  - 2K: type `4K`, blocks from 128 on unknown, then `# OpenKey type: 2K`.
- A card read with the chip maker's key (`READ.md`) has these lines at the end. The keys that are not known are `??`
  like anything unknown; a file without the lines loads as before.

  ```
  # OpenKey chip: FM11RF08S
  # Read with the chip maker's key; a sector key shown as ?? is not known.
  # OpenKey maker key sectors: 2-15
  ```

  The chip line is there if block 0 named the chip. Sectors are numbers or ranges with one space between. An unknown
  chip name or a sector the card does not have refuses the file.
- A 13.56 MHz card of another type can be saved with `Device type: ISO14443-3A`, only UID, ATQA and SAK. CPU and SM7 cards are
  saved so, and can be written from the file (`WRITE.md`).
- An ISO 14443-B card is not saved: nothing could be done with the file.

Ultralight and NTAG, `.nfc`:

```
Filetype: Flipper NFC device
Version: 4
Device type: NTAG/Ultralight
UID: 04 11 22 33 44 55 66
ATQA: 00 44
SAK: 00
Data format version: 2
NTAG/Ultralight type: NTAG213
Signature: (32 bytes)
Mifare version: 00 04 04 02 01 00 0F 03
Counter 0: 0
Tearing 0: 00
...
Pages total: 45
Pages read: 43
Page 0: 04 11 22 BF
...
Page 44: 00 00 00 00
Failed authentication attempts: 0
# OpenKey unknown: 43-44
```

- An unknown page is written as zeros and named in `# OpenKey unknown:` (ranges, or `none`). A file without that line: pages from `Pages read`
  on are unknown, and a password or PACK page of zeros.
- A type the format has no name for is saved as the nearest one, with `# OpenKey type:` (`UL Nano`, `NTAG210`, `Mikron` and so on).
- Signature or version of zeros: there was none. A file holds the password if it was known.
- Only the device type `NTAG/Ultralight` is read, not the older names with the tag's type there.

NSC, `.nfc`, a type of OpenKey; the Flipper has none for it:

```
Filetype: OpenKey NSC
Version: 1
ID: 12 34 56 78 90
```

FeliCa, `.nfc`, a type of OpenKey:

```
Filetype: OpenKey FeliCa
Version: 1
IDm: 01 14 22 33 44 55 66 77
PMm: 01 20 08 0A 00 43 43 00
IC: Standard
System 0: 0003 IDm 01 14 22 33 44 55 66 77
System 1: FE00 IDm 11 14 22 33 44 55 66 77
Service 0: 090F system 0 open 5
Service 1: 1008 system 0 locked 0
Service 2: 1A8B system 1 open 2
Block 0 0: 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10
```

- `IC` is `Lite-S` or `Standard` (any other FeliCa). Systems and services are numbered from 0, in order; a service names its system
  by that number and says how many blocks follow. A locked one has 0. `cut` behind the count: the card had more than fit, `error`:
  reading stopped at an error.
- `Block <service> <block>:` in hex, the blocks of each service from 0 on, the services in order. Missing or extra blocks refuse the file.
- A Lite-S has the two services `0009` (no blocks) and `000B`; its blocks are listed under `000B` by their own numbers, only those read.
- At most 4 systems and 160 services, and as many blocks as fit beside them: 8 bytes a service and 16 a block, 4096 together
  (24 services: 244 blocks, 160: 176). More refuse the file. That the card had more than 160 services is not in the file.

EM4100, `.rfid`:

```
Filetype: Flipper RFID key
Version: 1
Key type: EM4100
Data: 01 23 45 67 89
```

With 32 or 16 periods per bit, one more line at the end: `# OpenKey periods: 32`. A tag made for more than 125 kHz has
`# OpenKey carrier: 250` there, or behind that line: the carrier it is made for (250, 300, 375 or 500; 175 is read too). No line: 125 kHz,
or "125 or 175". The range it answered at is not kept. The format itself has no place for the carrier, so other programs take
such a card for one of 125 kHz.

HID and FDX-B, also `.rfid`, first bit sent = highest bit of the first byte:

| key type | bytes | content |
|---|---|---|
| `H10301` | 3 | facility, number high, number low; for a HID card that is exactly the 26-bit form |
| `HIDProx` | 6 | the 44 bits from the left, the last 4 bits 0; every other HID card |
| `FDX-B` | 11 | the 64 bits of the number and the 24 application bits in the order in which they are sent, without start, fixed bits and CRC |

For FDX-B that means the lowest bit of the national number is the highest bit of the first byte.

T5577 that sends no known number, `.t55`, a format of OpenKey; the Flipper has none for it:

```
Filetype: OpenKey T5577
Version: 1
Production: E0 15 0A 20 C9 B3 32 70
Block 0: 00 08 80 48
Block 1: 0F 1E 2D 3C
Block 2: ?? ?? ?? ??
```

Blocks 0 to 7, all of them written, `??` for each byte of an unknown one. The production data is for information only.

SID and GID, also `.t55`; the Flipper has no format for them:

```
Filetype: OpenKey SID
Version: 1
Periods: 32
Bytes: 4
Data: C0 DE 12 34
```

`OpenKey SID` or `OpenKey GID`; 32, 40, 50 or 64 periods per bit; 4 to 28 bytes in steps of 4, not all bits equal. `Bytes` is
the length of `Data`, so that a cut file is not a card.

### Comment lines of OpenKey

A file with any `# OpenKey` line, a `.nfc` or `.rfid`, has two more, so that a cut file is not taken for another card:

```
Filetype: Flipper RFID key
Version: 1
# OpenKey needs its end line
Key type: EM4100
Data: 01 23 45 67 89
# OpenKey periods: 32
# OpenKey carrier: 250
# OpenKey end
```

- With the first of the two and without the last, the file is refused as cut short.
- An older file, or one edited by hand, has `# OpenKey` lines without the two: accepted if its last line has its line end. A cut
  at the end of a line cannot be seen there.
- A card read with a UID that does not fit its block 0 (or pages 0 and 1) has `# OpenKey block 0 differs` behind the first of
  the two; an FDX-B tag with a country over 999 has `# OpenKey country over 999` there. Without that line such a file is refused.
- Files without `# OpenKey` lines, as other programs write them, need none of this.

**Reading files:** accept what a Flipper or a PC editor writes: `\n` or `\r\n`, comments and empty lines anywhere, other
letter case in hex, versions 2 to 4 (2 has the low ATQA byte first), a missing last line end (see above). The fields have to fit
each other: a UID of 4 or 7 bytes for Mifare Classic, 7 for Ultralight and NTAG, 4, 7 or 10 else; the UID the same as in block 0,
with 4 bytes also the check byte, or as in pages 0 and 1; an FDX-B country of 0 to 999. Anything else is refused with a
reason; a file can never crash the unit or give a half filled card. Which keys work is worked out from trailer and access bits.

## Name

- Suggested: type and UID or ID, for example `1K CC918ECD`, `CPU 4AD7CC79`, `EM4100 FF0026AD68`, `NSC 1234567890`, `FeliCa 0114223344556677`, `Lite-S 012E3D4C5B6A7988`, `HID 118 1603`, `HID 02006EC0C86`, `T5577 E0150A20`,
  `FDXB 999 123456789012`, `SID C0DE1234`, `GID 11223344`. If it exists: ` 2`, ` 3` and so on.
- Allowed: letters, digits, space, `-`, `_`, `(`, `)`; 1 to 24 characters, no space at the ends.
- In a suggested name any other character of a type's name is `_`: `UL _ 04…`, `I2C_ 1K 04…`.
- Files with other or longer names, put there by a PC, are listed, opened and deleted like the rest.

## The copy of SIMULATE

What a reader writes to a simulated card, blocks, pages or counters, is saved by itself (`SIMULATE.md`, "The copy"), and never into the original file.

- Name: that of the card's file and ` sim`, cut in front of it to 24 characters together; characters a name may not have become `_`. A card in no
  file: the suggested name and ` sim`, without a number.
- **A name that ends in ` sim`, or ` sim` and a number, is always taken for a copy, whoever gave it.** A card opened from such a file is saved
  into that same file, over what was there. So never give an original such a name; rename it before simulating.
- An existing file of that name is replaced if its UID, for FeliCa its IDm, is that of the card. One with another UID, one that is no card, a read-only file or a folder
  stays: then ` sim 2`, ` sim 3` and so on, the first that is free or this card's.
- It is written like every save, by a temporary file and the journal: after a power cut there is the old copy or the new one, whole.
- An operation of the user goes before a copy that still waits for the PC; while one is written the others are `busy`, only `load` waits for it.
- Its errors are told by SIMULATE only, not by `card`.

## Saving and the PC

Only one side writes at a time (`SPI_LAYOUT.md`).

- On battery the unit writes at once.
- With the drive on a PC: wait until the PC has not written for 2 s, at most 10 s, else "The PC is using the drive". Then report the
  medium as not present, write, and report it as changed, so that the PC reads it again. The same for renaming and deleting.
- Write to a temporary file, read it back and compare, then rename. All of it goes through the journal of
  `SPI_LAYOUT.md`: a power cut leaves the old state or the new one.
- Drive full, or unreadable: say so; the card stays in memory.
- Not during an update or a job.
- The list, the card being saved or loaded, a format and an update share the work area (`UI.md`). An update or a format takes
  it from the list, which is read again afterwards; while an update is being received, the list waits. A load then ends with
  "The PC is using the drive"; a save still waiting for the PC copies the card again, or ends so if it is another card by then.

## Pages

| page | shows |
|---|---|
| `card_name` | the suggested name to accept or change |
| `saved` | list of all cards: name and kind |
| `card` | the card in memory, `CARD.md`; OK there opens `card_menu` with Save (unless it is saved as it is), Show keys, To phone/wristband, As SID or GID, Rename file, Delete file; only what applies |
| `card_delete` | asks once, with the name |

- `card_name`: UP and DOWN change the character at the cursor, LEFT and RIGHT move it, RIGHT at the end adds one, EDIT deletes the one
  before the cursor, OK accepts, BACK leaves without saving. Holding UP or DOWN repeats.
- `saved`: the first 500 files of the folder, sorted by name; more are left out and the page says so. The kind comes from
  the first 512 bytes (BOM, empty lines and comments skipped, as in loading), so a 2K card shows as 4K there and a 1K with 18 sectors as 1K; opened, it is right. No widget and no full name in memory per file.
  Empty: "No saved cards." OK opens a card, EDIT renames, BACK leaves. The focus stays where it was.
- After saving: "Saved." with the name, then back to the result.
- Opening a saved card puts it in memory in place of the one read last. If that one is not saved, ask first.

In the result of reading:

- Result: "Keys known: 32 of 32" counts working keys and a key B that can be read together. One line, not two.
- `card_keys` shows such a key B with its value, marked as data.

## Commands

| command | does |
|---|---|
| `save [name\|replace]` | saves the card in memory; answers with the file name. `replace`: into the file it came from |
| `cards` | number, file name and kind, one line each |
| `load <file> [ok]` | into memory; without `ok` refused while the last card read is not saved; then `card`, `card keys`, `card data` as after reading |
| `rename <file> <name>`, `delete <file> ok` | as on the pages; without `ok` nothing is deleted |

No answer takes longer than 2 s. What has to wait for the PC answers `ok` at once; `card` then shows the state in a line of its
own: `file saving`, `file <name>`, `file none` or `file error <reason>`.

## Tests on the PC

- Round trip for every card type, with unknown bytes and keys: card to file to card, equal.
- The two examples above byte for byte. Files with `\r\n`, comments, other case, version 2 and 3.
- Broken files: cut at every byte, wrong hex, too many blocks, long lines, empty, 5.5 MB. No crash, no half card.
- Power cut at every write and erase while saving, renaming, deleting and saving the copy of SIMULATE: no other file is damaged.
- That copy: names of every length, files of other cards with its name, a PC that writes, a full drive, a load behind it.
- PC writing at the same time: the unit waits or gives up, and never writes while the medium is present.
- 0, 1, 500 and 501 files; names with every allowed character; foreign long names.
- Pages and commands in the `ui` suite, with pictures.

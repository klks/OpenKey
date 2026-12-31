# App base: drive, updates, commands

The base of the app: the OPENKEY drive, updating by file, commands and pages.
What the app does: `APP.md`.

## USB

One composite device: mass storage (the drive) and a serial port (the commands), both always there. USB IDs `6300:5200`,
those of the original firmware's drive; the recovery drive has `6300:1992`. The vendor number is not assigned by the USB-IF.

- 4 KB sectors, 1536 of them, straight onto the SPI area. Label `OPENKEY`.
- Without a layout, or while the firmware itself writes to the drive, the medium is reported as not
  present; afterwards as changed, so the PC reads it again.
- The firmware writes to the drive when it creates or formats it, for saved cards (`SAVE.md`), the remembered keys and captured logins (`KEYS.md`) and the test report (`TEST.md`).
- A sector is erased and written only if it differs.
- Setup and format answer "busy" while a restart or switch-off is on its way, an update arrives, a saved card, the
  test report or captured logins are written, or a write runs. A restart or switch-off waits for setup, format, the report
  or the logins, at most 10 s.
- The PC may write anything there. Nothing in the drive may crash the unit.

## First start

No layout header: page `setup` says that everything saved by the old firmware will be erased.
OK erases the whole SPI flash but the app's own asset pack, with a progress bar, then creates the drive with `README.TXT`,
`update/`, `cards/`, `keys/`, `logs/`, and the layout header **last**. A power cut in between shows
the page again. BACK leaves the flash alone; the app then runs without a drive and offers `setup`
in the settings.

## Update

- Every sector the PC writes is also looked at as eight UF2 blocks. Ours go into the "new" area,
  each 4 KB sector there erased once per file. Receiver: `common/uf2.c`, as in the bootloader.
- Blocks of the asset family go into an asset slot (`SPI_LAYOUT.md`), its header written last after
  the CRC is right. Receiver: `app/src/drive/assets.c`. A damaged pack: page `update` says so.
- Complete: check header, board, length, CRC, and that the pack the app needs is there. Good: page
  `update` with the present and the new version, OK or BACK. Bad: page `update` says why. BACK drops it.
- The running app again, with its pack: the pack is installed, the fonts switch, page `update` says
  "Fonts installed", OK closes it. No restart.
- OK sets state "waiting" and restarts. Not while on trial, not while a write or erase runs, and not on a weak battery
  (limits: `MENU.md`). Page `update` opens only when the write or erase has ended.
- The app marks itself good after 5 s with the UI, USB and the SPI flash working.
- After a restart, page `update` reports once: installed (version), or returned to the old version.
- A new file that starts while page `update` is open replaces the old one.
- No new block for 10 s: "the file is incomplete". The transfer can still go on.
- BACK while a file arrives: the rest of that file is ignored.
- A lower version number is accepted too.

## Commands

Lines of text, `\n` or `\r\n`. Every command answers with zero or more lines and then `ok` or
`error <reason>`. A line has at most 299 characters. Never silent, never longer than 2 s without output.

While an answer waits for a job (`lf`, `readers`, `nsc`, `nt magic`, `mf`, `hf raw`, `felica`, `wifi`), these still run, their
lines and `ok` coming before the pending answer: `key`, `page`, `texts`, `read stop`, `write stop`, `erase stop`,
`keys stop`, `simulate stop`, `freq stop`, `capture stop`. Any other command is run after it. During `shot`, `card keys`, `card data`,
`cards` and a file command nothing is read until the answer is out.

| command | does |
|---|---|
| `help` | lists the commands |
| `info` | version, build time, board, chip ID, reset reason, layout, asset pack (`assets ok slot N` or `assets missing`), update state, free space on the drive, battery, screen on or dim, uptime |
| `mem` | LVGL heap and stack: now and worst case |
| `pages` | every page: name, title |
| `open <page>` | open it |
| `page` | name of the present page |
| `texts` | every text on screen, the focused one marked |
| `key <name> [ms]` | press a key, all 13 plus `POWER` |
| `shot` | screenshot: line `240 320 rgb565`, then base64 lines of 240 bytes each, little-endian RGB565 |
| `update` | state of the update (`assets installed`: the pack only went in); `update ok`, `update cancel` |
| `setup ok` | the same as OK on page `setup` |
| `format ok` | the same as OK on page `format` |
| `recovery`, `reboot`, `off` | restart into the recovery drive, restart, switch off; a 125 kHz write frame is finished first, `WRITE.md`, and a format |
| `detect`, `found`, `read`, `card`, `edit` | the card page, see `CARD.md` and `READ.md` |
| `test` | hardware test, see `TEST.md` |
| `set`, `sound` | settings and sound, see `MENU.md` |
| `save`, `cards`, `load`, `rename`, `delete` | saved cards, see `SAVE.md` |
| `clone` | the step of the clone guide, see `CARD.md` |
| `write`, `erase` | writing and erasing a card, see `WRITE.md` and `ERASE.md` |
| `phone` | a card onto a phone or wristband, see `PHONE.md` |
| `wifi` | the WiFi module, see `WIFI.md` |
| `nsc raw`, `nsc listen` | the NSC signal and the ISO side of a card on the back, see `READ.md` |
| `simulate`, `freq`, `keys` | see `SIMULATE.md`, `FREQUENCY.md`, `KEYS.md`; `keys list`: the key lists; `keys memory`, `keys forget ok`: the key memory |
| `capture` | recording a reader's logins, see `KEYS.md` |
| `hf raw`, `mf block`, `mf gen1a` | single steps for a PC, see "Single steps" |
| `nt magic`, `mf magic` | what a changeable blank answers, see `WRITE.md` |
| `felica` | FeliCa measurements, see `READ.md` |
| `readers`, `lf` | the reader chips and 125 kHz measurements, see `READ.md` |
| `hang` | only in a build made with `python build.py app --dev`: stop feeding the watchdog |

`tools/openkey/unit.py` gives the same from a PC, plus `install FILE` (find the drive, copy, confirm,
wait, compare the version), `shot FILE.png`, `keys` and `capture` (`KEYS.md`).

- The PC gets 200 ms in each round of the main loop to take an answer. Then the rest is dropped, and all that
  follows at once, until the PC takes a packet or sends a command; so a stuck PC never blocks the unit. What
  was already queued still arrives, and a line cut short is ended before the next one.
- On Windows a program must read the port in blocks. Read byte by byte, single 64-byte packets get lost
  on the PC side during long answers.
- Most answer texts come from the asset pack (`UI.md`, "Texts"). Without the pack they read as stand-ins
  such as `~1A3`. What a script needs to recover stays readable: `info`, `mem`, `pages`, `open`, `page`,
  `texts`, `key`, `shot`, `update` and their errors, the command names and `ok`.

## Single steps

For a PC, not on the screen. `<b|f>`: back or front reader. Each switches its field on and off again, ends within 1 s,
and answers `error busy` while something else uses the readers. A card that answers the select is named first:
`card <uid> atqa <hex> sak <hex>`.

- `hf raw <b|f> <hex> [crc] [bits=n] [keep] [nosel] [ok]`: wakes and selects the card (`nosel`: only the field) and sends
  the bytes, at most 34. `crc` adds CRC_A, at most 32 bytes then. `bits=n`: of the last byte only `n` bits, 1 to 8.
  `keep` leaves the field on for the next `hf raw` on that reader, which then does not select again; after 10 s, or when
  anything else starts, the field goes off. Answer: `rx <bytes> bits <n> crc ok|bad|none errors <names|none>` and
  `data <hex>`, or `no answer`, then `field on` or `field off`. At most 64 bytes of a reply are kept. The CRC is judged
  on the last two bytes of a reply of 3 bytes or more. **With `ok` any frame goes out, without the safeguards of
  `WRITE.md`: it can change a card for good.**
- A frame whose first byte writes or configures needs `ok`, else `error hf raw: writes to the card: add ok`:

  | | first byte |
  |---|---|
  | Mifare Classic writes and value commands, sector select | `A0 A1 A8 B0 C0 C1 C2` |
  | Ultralight and NTAG writes, counter, password | `A2 A5 A6 1B` |
  | wake-ups of changeable cards | `20 23 40 41 43` |
  | their settings, Gen4, erase commands | `E1 E2 CF F0 F1 F6 F8 F9 FE` |
  | NSCK, Gen3, Super Gen1, Super Furui | `54 90 00 AA` |

  With `bits=n` a single byte also counts as the n bits that go out. Only the first byte is looked at: the data frame
  that follows a write (with `keep`) and commands inside an ISO 14443-4 block are not recognised.
- `mf block read <b|f> <block> <a|b> <key>`: one login and one read, `data <32 hex>`.
- `mf block write <b|f> <block> <a|b> <key> <32 hex> [force] ok`: one login and one write, `written`. Without `ok`:
  `error mf block write: writes to the card: add ok`. Block 0 and sector trailers need `force` too. Also with it, access bits that contradict themselves are not sent, nor a block 0 whose check
  byte is wrong for a 4-byte UID.
- `mf gen1a read <b|f> <block>`: the backdoor wake-up `40` (`43`) and one read, without a login. Never writes.

## Pages

`home` (the main menu, `MENU.md`), `setup`, `update`, `format` and `recovery` (both ask first), `about`
(version, drive, serial number), `card`, `card_menu`, `detect`,
`edit`, `edit_value` and `edit_access` (`CARD.md`), `clone` (`card` with the guide), `card_keys` (`READ.md`), `password` and `forget_keys` (`MENU.md`), `saved`, `card_name` and
`card_delete` (`SAVE.md`), `write` (`WRITE.md`), `phone`, `phone_card`, `phone_add` and `phone_write` (`PHONE.md`), `erase` (`ERASE.md`), `simulate` (`SIMULATE.md`), `frequency` (`FREQUENCY.md`),
`settings` (`MENU.md`), `wifi`, `wifi_scan`, `wifi_join` and `wifi_info` (`WIFI.md`), `capture` (`KEYS.md`), `test` and its pages (`TEST.md`), `power` (shown while switching off). Header as in `DESIGN.md`. The red button
held for 1 s switches off, with the panel, SPI flash and readers put to sleep.

## Structure

- Modules without hardware (receiver, setup, drive sectors, commands, page table) are apart from
  the drivers, so that the PC tests run them with the fake flash.
- One main loop: USB, keys, commands, LVGL, jobs in small steps, watchdog. No step over 0.5 s.
- LVGL draws and the drive writes on the same SPI bus: only from the main loop, never from an
  interrupt.
- Board code is shared with the bootloader: `common/board/`.

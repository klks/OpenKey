# The card page: detect, read, edit

One page, `card`, for the card in memory: read, opened from a file, or typed in. The keys of the unit do what is
printed on them. How a card is read: `READ.md`. Files: `SAVE.md`. Writing to a blank: `WRITE.md`.

A Mifare card of a Fudan chip that was read with the chip maker's key (`READ.md`) also shows "Chip: FM11RF08S", "Maker's key read
14 sectors" and, in how many of them a key is not known, "Keys unknown: 14 sectors".

A 1K whose keys were not all known and that turned out to be a Gen1a copy (`READ.md`) shows "Gen1a: read without keys"
and "Sectors 3 9", those that the keys had not opened.

## Nothing runs by itself

- Work starts only on a key press or a command. One press is one pass. No search in the background, no repeat.
- Between two presses all fields are off and both reader chips asleep. The page just waits, and the unit dims and switches off
  as usual.
- BACK during a pass cancels it within a second and stays on the page.

## Keys on `card`

| key | does |
|---|---|
| DETECT | one pass, then page `detect` |
| READ | reads one card into memory |
| LEFT, RIGHT | where to look: **everywhere**, back, front, low freq. (125 to 500 kHz, 134.2 included). Shown on the page; kept until switched off |
| EDIT | page `edit`; without a card in memory it asks for the kind of a new one |
| OK | page `card_menu`: Save, Show keys, To phone/wristband (`PHONE.md`), As SID or GID, Rename file, Delete file; only what applies |
| WRITE | the card in memory onto a blank, page `write` (`WRITE.md`) |
| SIMULATE | page `simulate` (`SIMULATE.md`) |
| BACK | to where one came from: the menu or the list of saved cards |

- On the menu READ opens `card` and reads, DETECT opens `detect` and detects. The tile "Read card" only opens it. Frequency
  has its tile and no key.
- Without a card: "Press DETECT or READ." and that low frequency tags go to the back.
- With one: the result as in `READ.md`, the file name if it has one, "changed" if it was edited and not saved.
- READ replaces the card in memory. If that one was changed and not saved, ask once.

## Clone card: the guide

The tile "Clone card" and the WRITE key on the menu open page `card` with a guide: two lines in place of the title that say
what to do next. The command `open clone` does the same. "Read card" shows no guide. DETECT, READ, EDIT and WRITE are the
ordinary keys: one press, one pass, and every question stays and is answered by the user.

The four steps: DETECT the original, READ it, EDIT it if wanted, WRITE it onto a blank.

| page | when | the guide |
|---|---|---|
| `card`, `detect` | nothing detected or read, no card in memory | "1 of 4: lay the original on and press DETECT." |
| | the same, a card in memory | "1 of 4: press DETECT, or WRITE to copy the card in memory." |
| | looking | "1 of 4: looking. Leave the original on." |
| | one card found | "2 of 4: Mifare 1K found: press READ." |
| | several found, on `detect` | "2 of 4: 2 found. Mark one and press READ." |
| | several found, on `card` | "2 of 4: 2 found: press READ, or DETECT to pick one." |
| | reading | "2 of 4: reading. Leave the original on." |
| `card` | read | "3 of 4: read. EDIT to change, or blank on and press WRITE." |
| | read, a T5577 or FeliCa Lite-S | "3 of 4: the card is read. Blank on, then press WRITE." |
| | a CPU or SM7 card | "3 of 4: only the UID copies. Blank on, then press WRITE." |
| | not all read | "3 of 4: 2 sectors missing. READ again, or WRITE a blank." (pages, blocks) |
| | a card that cannot be written | "This card cannot be copied. READ another one, or BACK." |
| `write` | no blank looked at | "4 of 4: lay the blank on and press WRITE." |
| | looking | "4 of 4: looking at the blank. Leave it there." |
| | the start is allowed | "4 of 4: check what is below, then press OK to write." |
| | forbidden | "4 of 4: not onto this one. Change it and press WRITE." |
| | writing | "4 of 4: writing. Leave the blank on." |
| | the question about the UID | "4 of 4: answer the question: OK or BACK." |
| | not finished | "4 of 4: not finished. WRITE again, or BACK." |
| | copied | "Another copy: next blank on, press WRITE. BACK ends." |

- READ at step 1 works too: it looks and reads in one pass, without DETECT.
- A tag without a number and "Several cards" are not counted as found.
- Only a DETECT or READ made in the guide counts.
- EDIT is optional; the line of step 3 stays. A later DETECT does not leave step 3.
- BACK goes one step back: from `write` to `card`, then from step 3 to 2, from 2 to 1 (from 3 to 1 if there was no DETECT),
  and from step 1 to the menu. While a pass runs, BACK only cancels it. The guide ends when the menu is reached.
- While `card` asks about a changed card, or cannot open a file, there is no guide.
- With the guide the title is not shown, so neither is the file name.

## DETECT

- One full pass over what is chosen: back reader, front reader, 125 to 500 kHz. At most 2.7 s without a card. ISO 14443-B and NSC come
  between, as in `READ.md`.
- Lists everything found, at most 8: type and UID or number, and the side. Several cards on one reader are told apart by selecting one,
  sending HALT and asking again. A card that both readers see is listed for each side.
  Cards that cannot be told apart: one row "Several cards", which READ refuses. Two with the same UID and equal answers look like one.
- Only recognises: no login. The type comes from ATQA and SAK and may be corrected by READ (names: `READ.md`). An ISO 14443-B card
  is listed with its PUPI, "14443B", a FeliCa card with its IDm, "FeliCa".
- A 125 kHz tag without an EM4100 number is listed too, recognised by its rhythm (`spec/lf_125k.md`, section 3): "Blank tag?" when
  it repeats the same bit nearly all the time, else "Unknown tag".
- SID and GID tags are listed with the first 4 bytes of their data, `..` if there are more.
- HID and FDX-B tags are listed with their number: "HID 118,1603", or 11 hex digits if it is not the 26-bit form; an FDX-B
  row shows only "999 123456789012", for which the type would leave no room.
- A tag that answers as a T5577 (`READ.md`) is listed as "T5577". Its row shows no number, for it has none.
- The card in memory stays as it is.
- `detect`: OK or READ reads the marked card, DETECT looks again, BACK returns. Nothing found: "No card found."

## READ

- From `detect`: the marked card, by its UID. Is it no longer there: "Card not found."
- From `card`: one pass in the same order; the first card found is read. If the reader sees several, page `detect` opens with
  them instead of picking one.
- A T5577: "Factory settings" or "Settings changed" with the word, "Data blocks in use: 2 of 7", maker, year and quarter, lot, wafer, die. It is a card
  in memory like others; it can be saved and written to another T5577, but not edited.
  Content that reads as SID or GID can be made into one (OK, "As SID or GID"), which can.
- Another tag without a number: "125 kHz tag without a number, probably blank." or "125 kHz tag, format unknown.". The card in
  memory stays.
- A FeliCa card: "FeliCa Lite-S" or "FeliCa", IDm, PMm, IC type, side, systems, services (the first 4, `..` for more; none of a Lite-S), and
  "Read: 12 blocks, 1 services locked". It can be saved and, a Lite-S, written; not edited ("A FeliCa card cannot be edited.").
- A card taken away while it is read: as in `READ.md`.

## EDIT

**Changes the copy in memory only.** Neither the card nor the file changes; Save stores the copy. An ISO 14443-B or FeliCa card is not edited.

Page `edit` is a list; what it holds depends on the card:

| card | rows |
|---|---|
| Mifare Classic | UID, then for each sector: its blocks, key A, key B, access |
| Ultralight, NTAG | UID (not changed), then every page |
| EM4100 | ID (hex), decimal, facility and number, periods per bit |
| NSC | ID (hex) |
| HID | the 44 bits (11 hex digits); facility and number if it is the 26-bit form |
| FDX-B | country, national number, animal yes or no |
| SID, GID | number of bytes (4 to 28), periods per bit, one row for each block of 4 bytes |
| other 13.56 MHz | UID |
| none: "New card" | Mifare 1K, Mifare 4K, EM4100, HID 26 bit, FDX-B, SID, GID, NSC |

- **Entering a value**, page `edit_value`: LEFT and RIGHT move to a digit, UP and DOWN change it, held they repeat, C sets it to 0,
  OK accepts, BACK leaves the old value. For a block also the 16 characters as text.
- **Ultralight, NTAG:** any 4 bytes for a user page (4 up to the dynamic lock bytes). The UID, lock bytes, page 3, configuration and password are
  shown; a change to them is refused. An unknown page becomes known when it is given.
- **UID:** same length as before. Block 0 follows: UID, and with 4 bytes the check byte. The rest of block 0 stays. A 4-byte UID
  that starts with `88` is refused: that value announces a longer one.
- **SAK and ATQA** are what the card's chip answers; they are not edited.
- **Block:** any 16 bytes. A block that was unknown becomes known only when all its bytes are given. Block 0 is checked: UID and
  check byte must fit, and the UID follows.
- **Keys** are part of the trailer. Keys calculated from the UID do not follow a new UID; the page says so when the card has some.
- **Access**, page `edit_access`: one row for each group of blocks and one for the trailer, each with its condition from 0 0 0 to
  1 1 1 and what it allows in words ("read A|B, write B"). LEFT and RIGHT change it. The three bytes are calculated. The
  fourth byte stays.
- A trailer typed as raw bytes is refused when its access bits and their inverted copies disagree: such a sector would be locked for
  good. Conditions that can never be changed again (all for the trailer except 0 0 1, 0 1 1 and 1 0 1) are allowed after a
  question.
- **EM4100:** the three forms of the number show the same ID and follow each other. Decimal is the lower 32 bits, 0 to
  4294967295; facility 0 to 255, number 0 to 65535; the upper bytes stay. Parity is calculated when sending.
- **FDX-B:** country 0 to 999, national number 0 to 274877906943. CRC and frame are calculated when sending. The application
  bits and the reserved ones stay as read, 0 for a new one.
- **HID:** 11 hex digits, the highest at most `F`. Facility 0 to 255 and number 0 to 65535 set both parities. Other forms than 26 bit are changed only as hex.
- **SID and GID:** 8 hex digits per block. A change that would leave all bits equal is refused. A new one has 4 bytes `01 23 45 67`
  at 64 periods per bit; more bytes are added as 0.
- **New card:** Mifare with zeros, factory keys, access `FF 07 80 69`, SAK and ATQA of the type, also in block 0, and UID `01 02 03 04` to be changed;
  EM4100 and NSC with ID 0; HID 26 bit with facility 0, number 0; FDX-B with country 0, number 0, animal no.
- Saving a changed card that came from a file: "Replace file" or "New name". Replacing goes through the journal like every change.

## Commands

| command | does |
|---|---|
| `detect [where]` | starts a pass; `everywhere`, `back`, `front`, `lf` |
| `found` | state and one line for each card found: number, type, UID or ID, side |
| `read [where]`, `read <number>` | reads, the second form from the list |
| `read stop` | cancels either |
| `read ... ok`, `edit new <kind> ok` | also if the card in memory is changed, or not saved; refused without `ok` |
| `card` | as in `READ.md`, with a line `changed yes` or `changed no` |
| `edit new <kind>` | `1k`, `4k`, `em4100`, `hid`, `fdxb`, `sid`, `gid`, `nsc` |
| `edit as id` | a T5577 whose content reads as SID or GID becomes one |
| `edit length <n>`, `edit data <hex>` | SID and GID; `edit periods <n>` too |
| `edit uid <hex>` | |
| `edit block <n> <32 hex digits>` | |
| `edit page <n> <8 hex digits>` | Ultralight and NTAG |
| `edit key <sector> a <hex>`, `edit key <sector> b <hex>` | |
| `edit access <sector> <c0> <c1> <c2> <c3> [ok]` | conditions 0 to 7 as C1 C2 C3; `ok` for one that is final |
| `edit id <hex>` | EM4100 and NSC |
| `edit periods <n>` | EM4100 |
| `edit hid <hex>`, `edit facility <n>`, `edit number <n>` | HID; the last two for the 26-bit form only |
| `edit country <n>`, `edit number <n>`, `edit animal yes`, `edit animal no` | FDX-B |
| `clone` | "guide off", or "guide step <1 to 4> page <name>"; 4 is page `write` |
| `save replace` | into the file it came from; so no card can be named "replace" by command |

## Tests on the PC

- After a pass, after cancelling and after every error: fields off, chips asleep. No command goes to a reader without a key press or
  a command, checked over 60 s on every page.
- DETECT with 0, 1, 2 and 9 cards, the same card at both readers, a card that leaves during the pass, two UIDs that share their
  first bits, 4-byte and 7-byte together.
- READ of a chosen card with a second one beside it.
- Every kind of edit by keys and by command, with the refused values. Access bits: all 4096 combinations against the table of the
  MF1S50 data sheet. 4K cards: groups of five blocks.
- Edit, save, load: equal. Editing a card with unknown blocks keeps the others unknown.
- Every page in the `ui` suite, with pictures.

# Writing a card

WRITE puts the card in memory onto a blank. It belongs to the card page (`CARD.md`). Hardware and card facts:
`spec/reader_hf.md`, `spec/mifare_blanks.md`, `spec/lf_125k.md`, `spec/em4305.md`, `spec/ql88_huid.md`, `spec/nsck.md`, `spec/felica.md`.

Covered: Mifare Classic onto the blanks of "Kinds of Mifare blanks"; Ultralight and NTAG onto a tag of the same type, with the UID onto a changeable one; EM4100, HID, FDX-B, SID, GID and
any other T5577 content onto T5577; EM4100 onto K8678, ID8211, EM4305 (EM4205), ID8265 and ID8210; NSC onto NSCK; the user blocks of a FeliCa Lite-S onto a Lite-S; of CPU and SM7 cards
the UID onto a Mifare blank. An ISO 14443-B card is refused: "An ISO 14443-B card cannot be copied." Another FeliCa card than a Lite-S: "Only a FeliCa Lite-S can be copied."
Other blanks (`APP.md`) are not written.

## Steps

One key press, one step. Nothing is searched for or repeated by itself.

| step | what happens | writes |
|---|---|---|
| 1. WRITE | one pass on the side that fits the card in memory; page `write` shows what lies there and what would happen | no |
| 2. OK | "Write" on that page starts; BACK leaves | yes |
| 3. block 0 | only when the UID has to change: a question of its own, see below | yes |
| 4. result | everything read back and compared | no |

- For Mifare, step 1 first selects what lies there. A tag with SAK `00` (Ultralight, NTAG) ends it: "Not a Mifare blank." Every other blank, QL88 and FUID
  included, then gets the wake-ups, each once after the field went off and on: `40` and `43`; only where `40` is not answered, `20` and `23`. Each
  answer must be `A`. `40` alone is a Gen1b. After both of a pair, the settings are asked for once (`E0 00`) and the field goes off at once,
  whatever comes back. Field off and on again, then the ordinary way. A blank without a wake-up is also asked `80 00` after a select. Only
  WRITE and ERASE do this, DETECT and READ never.
- Several cards on the reader: "Only the blank, please." No choice from a list here.
- A reader chip that does not start is left out, as in `READ.md`. Nothing found while one is missing, or a chip that
  no longer starts later on: "The reader does not answer."
- Step 2 selects the blank again. Another UID than in step 1: stop, nothing written.
- BACK while writing stops after the block in work and says what is on the blank now. A blank stopped so
  ("Stopped. Not finished.") adds "WRITE again to finish."
- Another job does not end a write: `lf em`, `phone add`, `setup`, `format` and the other measuring commands answer "busy".
- The power key, `off`, `reboot`, `recovery` and a changed card in memory end it, at the next safe point ("A stop from
  outside", below). Switching off and restarting wait for that, 2 s at most.
- Taken away: goes on when the same blank comes back within 5 s, as in `READ.md`. A block in work is read again first.
- The unit neither dims nor switches off meanwhile. On battery it does not start when the battery is "Low".

Onto a phone or wristband the same steps run twice with their own pages and fewer things allowed: `PHONE.md`.

## A stop from outside

Every exchange that belongs together (`A0` and its data, a wake-up pair, `A8` and its data, the seal, the UID pages of a
tag) is one step, and a stop takes effect between steps only. Nothing new is started after it.

| writing | ends |
|---|---|
| Mifare: a data block, an unlock or an M+ lock trailer | after that block and its answer |
| Mifare: all data of a sector is out | after the read back and the sector's trailer. Sector 0 with block 0 still to come: at once |
| Mifare: block 0 (also the `A8` of an M1-7B) | after block 0 is read back, sent again where it would be, and sector 0's trailer |
| Ultralight, NTAG: a user page | after that page |
| Ultralight, NTAG: the UID pages | after the UID is read back, written once more if it is wrong (not a UL-5) |
| NSCK | after the pair of halves: read back, sent again as in "NSC onto NSCK" |
| 125 kHz | after a write frame and its programming time, also the frames of an ID8265/ID8210 round and a Hitag session; a lock under HID or FDX-B is undone |

- After a stop a failing exchange of a Mifare blank is tried once more, not three times.
- A changed card in memory: nothing more is read out of it, so a Mifare job ends at once, a trailer still open. The NSCK
  pair and the UID pages are finished, they were made before.
- Result: "Stopped. Not finished." with "WRITE again to finish.", or "The card in memory changed."

## Page `write` before the start

- The blank: size, side, kind, UID, and for a QL88 or HUID the key calculated from that UID; whether it is empty or holds data.
- What would be written: "All 64 blocks", "UID and data", "Data only, the UID stays".
- Whether the UID can be changed later, and what cannot be undone.
- What does not fit, each on its own line. In red what forbids the start. More than the screen holds: DOWN shows the next part, the red lines stay.

| case | |
|---|---|
| same UID as the card in memory | "Is this the original?" The start needs a second OK |
| blank holds data | "Its data will be replaced." |
| blank is smaller | forbidden |
| a sector of the blank does not open with any known key, or its access bits forbid a block | forbidden; names the sectors. On an M+ a lock may be undone first ("M+ lock") |
| blocks unknown in memory | "Blocks 20 to 23 are unknown and stay as they are." A trailer with an unknown key is not written |
| sectors read with the chip maker's key, their keys unknown (`READ.md`) | in red "Sectors 2 to 15: keys unknown." and "The blank keeps its keys and access there." |
| access bits in memory contradict themselves | forbidden |
| access bits that can never be changed again | "Sector 5 cannot be changed again afterwards." |
| UID and check byte in block 0 do not fit; with 7 bytes, block 0 does not start with the UID | forbidden |

## Kinds of Mifare blanks

One line each in the table of `app/src/write/blank.c`: how it is told, how it is written (with keys, or after a wake-up), whether its UID can be set once or again.
Step 1 only selects, logs in and reads, apart from the wake-ups, `E0 00` and `80 00`. The first line that fits counts.

| kind on the page | told by | UID | said before the start |
|---|---|---|---|
| PFUID | a wake-up, then `E0 00` answered `A`: its read and write of the settings are swapped | again | "The UID can be changed again." |
| M1-7B | the settings have `01 02 01` in bytes 3 to 5 | again, 7 bytes | as above |
| UFUID | woken by `40`, settings with `BA FA` in bytes 8, 9 | again | as above |
| USCUID | other settings read, or `20` and `23` answered | again | as above |
| Gen1a | `40` and `43` answered, no settings | again | as above |
| Gen1b | `40` answered, `43` not | again | as above; written after `40` alone |
| QL88 | block 68 opens with the public key B of sector 17, or the QL88 key from the UID opens sector 0 | once | "The UID can be set once only." Sector 17 is never written |
| HUID | the HUID key from the UID opens sector 0 | once | as above |
| M+ | block 255, read after a login, has the marks of `spec/mifare_blanks.md` | again | "The UID can be changed again." |
| M+ for 7-byte UIDs | the same with the second mark, and a 7-byte UID | again | as above |
| FUID, not written yet | UID `AA 55 C3 96` | once | "The UID can be set once only." |
| GDM | no wake-up, `80 00` answered (GDM, GDCUID, UCUID) | again | "The UID can be changed again." |
| Kind of blank not known | none of these: ordinary card, CUID, used FUID, unused HUID with factory keys | unknown | "May take a new UID only once." |

- Gen4 blanks are not recognised: that takes commands which configure a blank. They count as what they answer to the steps above.
- A sealed USCUID, UFUID or PFUID answers no wake-up and counts as what it answers to the rest. OpenKey seals only when asked ("The seal").
- With access bits of the card that make block 0 read only, a blank whose UID could be changed again says "The card's access bits will block the UID."
- A QL88 or HUID whose block 3 forbids writing block 0 is used up: "Data only, the UID stays", and block 0 is never sent.
- Sector 0 with block 0 read only and access bits that can never change (`spec/ql88_huid.md` 4.1): its keys are written, its access bits stay as the blank has
  them ("Sector 0 keeps its access bits."). This lock is never set by OpenKey itself, unless the card's own trailer has these bits.
- **7-byte UID:** block 0 of the card is written only onto an M+ for 7-byte UIDs and an M1-7B. Onto any other blank the data only: "This blank cannot
  take a 7-byte UID." (4-byte blank) or "No known way to set a 7-byte UID here." (7-byte blank).

## Mifare Classic

- **A sector whose keys are unknown** because only the chip maker's key read it: its data blocks are written, its trailer is not.
  The blank keeps its own keys and access bits there, so the original's reader may refuse the copy. No key is made up.
  With the keys found first (`KEYS.md`, "FM11RF08S") the copy is complete.
- **Everything is checked before the first write:** each sector is opened and its access bits read. The built-in keys as in `READ.md`, then those of the card in
  memory, so that a blank that was half written or written before opens too, then the lists of `keys/` (`KEYS.md`). A list that changes between
  the look and OK asks for a new look.
- Blocks that are already equal are not written. So WRITE once more finishes an interrupted copy.
- **Order:** sectors from 1 up, in each the data, read back, then the trailer. Then blocks 1 and 2. All compared. Then block 0. The trailer of
  sector 0 last, since it may lock block 0.
- A trailer is read back by logging in with its new keys. A trailer is sent only when its access bits are consistent.
- **Block 0** is written only if it differs. Before it: "Change the UID to 11 22 33 44?" with "This blank takes it only once.", "It can be changed again."
  or "Some blanks take this only once.", by the kind of blank. It is sent a single time, never repeated.
  - After the answer, and before it is sent, all other written blocks are read and compared once more: the blank may have been exchanged while the
    question was open. A difference: "Not finished: the data differs. UID kept." Lost during this check or the send: the check starts over, at most 3 times.
  - Refused by the blank: an ordinary card. The rest stays, and the result says "Data only."
  - Afterwards the blank is selected anew and must answer with the new UID.
- UID, SAK and ATQA of the blank are compared too. A different SAK or ATQA is named; many blanks cannot change them.
  Both are taken after the comparison from a new selection, with the field off and on in between, since a blank may take them from block 0 only
  at power-up. Without that selection nothing is said about them.
- **Gen1a:** wake-up, then read and write without login. Same order, same comparison, no question for block 0, since it can be repeated. After the last block it is
  selected in the ordinary way and one sector is opened with its new key.
- **USCUID, UFUID, PFUID, M1-7B:** as a Gen1a, woken by `40` `43` or by `20` `23`, whichever answered. Settings with `69` or `87` in byte 9
  take a 4-byte UID from elsewhere: "The blank's settings keep its UID.", data only.
- **M1-7B with a 7-byte UID:** first the UID to hidden block 0 (`A8 00`: `88` U0 U1 U2 BCC `04` U3 U4 U5 U6 BCC SAK, four zeros), then block 0
  as usual. The UID is checked by selecting the blank again. Not sent if the blank has that UID.
- **GDM:** data, trailers and block 0 after the login `80` with key `00 00 00 00 00 00`, read back with the ordinary keys. Where that login or
  write is refused, the keys do it. Block 0 is asked for first, and goes by the key if the first way did not change it.
- **Field off before the comparison** for USCUID, UFUID, PFUID, M1-7B and GDM: with shadow mode on, a write lasts only until then.
- Never sent to a Mifare blank: `41`, `CF`, `F0` to `FE` as commands. `20`, `23`, `E0 00` and `80 00` only as above; `A8` only for the UID of an
  M1-7B; `E1 00`, the swapped `E0 00` of a PFUID and the sealing block only by "The seal". So a write configures and seals nothing.

## M+ lock

The setting "M+ lock" (`MENU.md`), the "anti rolling code" of `spec/mifare_blanks.md`. Only for an M+ and an M+ for 7-byte UIDs, as recognised.

| setting | read only |
|---|---|
| nothing (default) | nothing: the trailers are the card's |
| own keys | block 0, and the data blocks of each sector whose keys in the card are not both `FF..FF` |
| all | block 0 and every data block |

- On an M+ for 7-byte UIDs only block 0, whatever the choice. Of a CPU or SM7 card: block 0, and trailer 0 gets `EF 07 81`.
- Read only is condition `010` (read with A or B, never written); where the card allows reading with key B only, `101`. A block the card never
  lets be read stays so.
- **Every trailer gets C2 = 0, C3 = 1**, keys unchanged. With C1 = 0 this makes key B readable, so it no longer logs in: a reader that uses
  key B may refuse the copy. With C1 = 1 the keys can no longer be changed, the access bits only with key B.
- **Written last,** after a complete copy was read back: sectors from 1 up, sector 0 last. Each trailer is read, written and its access bits read back,
  written twice at most. Trailers of condition `011` and `101` are read with key A and written with key B; if the blank was lost or refused key B in
  between, the trailer is read again first. After 4 failures or 30 s the sector counts as not locked.
  Not after "Data only", and not when a block of the card is unknown or cannot be read back.
- The page says before the start "M+ lock: block 0 read only.", "Sectors 0 to 15 read only too.", "Sector 7 cannot be locked." (the card's
  trailer forbids writing its access bits, or a block would be lost), "Locked blocks cannot be written." and "Only their keys can unlock them.".
- Where the lock would make a secret key B readable (trailer condition `011`), the page and `write` say so first: "Locking makes key B readable in
  sector 7; a reader that logs in with key B may refuse the copy."
- A locked block refuses writes, so ERASE leaves its sector. The access bits stay writable with the key they name, so WRITE undoes the lock.
- **Undoing:** on any M+, whatever the setting, where a data block or block 0 that the copy has to write is read only and the sector's trailer can
  still be written with a known key, that trailer is written first: the card's keys and `FF 07 80 69`, or, where the card's trailer is not written,
  the blank's keys and `FF 07 80 69`, which stays. Then data and block 0 as usual, and the card's own trailer last. The page says "Lock is undone
  first: sectors 0 to 1." A trailer whose own access bits forbid the change is never written, and the start is forbidden as above. Not for a phone.
- A sector that was not locked: "Sector 7 not locked." and "Copy complete, M+ lock not finished." Taken away or stopped: WRITE again completes it.
- Whether an M+ keeps to access bits that make block 0 read only is not known.

## The seal

Switches the wake-up of a UFUID or PFUID off for good. **Never by itself:** only after "Seal this blank?" on the result page was answered twice,
or by `write seal <uid> ok`.

- Offered after "Copy complete." with every block of the card written and read back, the card's UID and block 0, onto:

| blank | settings it must have |
|---|---|
| UFUID | `7A FF 00 00 00 00 00 00 BA FA 00 00 00 00 00 08` |
| PFUID | `7A FF 00 00 00 00 00 00 BA FA 35 85 00 00 00 08` |

  Both woken by `40` `43`. No other blank: other USCUID settings, ZUID, M1-7B, and a copy of a UID only are never sealed.
- The page: OK on "Seal this blank? OK asks." shows "This cannot be undone: the blank stops answering the wake-up for good and its UID can't be
  changed again." OK again seals, BACK does not. An OK within 1 s of the question does nothing.
- Order:
  1. Every block is read back once more: the blank may have been exchanged.
  2. Only the blank on the reader, with that UID.
  3. Field off, on, `40`, `43`. The settings are read: `E0 00`, on a PFUID `E1 00`. Anything but the 16 bytes of the table, an `A` included: field
     off, nothing more.
  4. The write command: `E1 00`, on a PFUID `E0 00`. Without an `A` nothing follows.
  5. `85 00 00 00 00 00 00 00 00 00 00 00 00 00 00 08`.
  6. Every block read back with the keys. Then `40` and, in a new field, `20` must stay unanswered, and the blank must then still be found.
- Result: "Sealed. It answers no wake-up." and "64 of 64 blocks read back equal.", or "Not sealed: ..." with the reason, "Sealed, but ...", or "The
  seal was sent, not checked.".
- Choices where `spec/mifare_blanks.md` leaves it open: the settings are read and written after the wake-up, never without; `40` alone is not
  enough; the settings must match all 16 bytes, so the disputed numbering of bytes 8 to 14 does not matter; the block changes bytes 0, 1 and
  bytes these kinds do not obey, and keeps SAK `08`.

## CPU and SM7 cards: the UID only

A card without Classic sectors named "CPU card" or "SM7 card" (`READ.md`), with a 4 or 7-byte UID.

- One block is written, block 0: UID, BCC (4-byte UID), SAK, ATQA (as the card sends it), then zeros. No other block.
- The page says "Only the UID is copied; the CPU part cannot be copied."
- Everything about block 0 above applies: the blank is looked at first, BCC check, the question before the UID changes, "only once",
  the read back, and `iso_lock_block0`. A 7-byte UID only onto the blanks that take one.
- The start is forbidden, in red, where block 0 could not be written: there is nothing else to do.
- Result: "UID copied." and "The CPU part is not copied.", else not finished. There is no "Data only".

## Ultralight and NTAG

Onto a tag of the **same type**: Ultralight, EV1 (UL11, UL21), Ultralight C, NTAG213, 215, 216. Other types are named and refused.
Facts: `spec/ntag.md`, sections 7 to 9.

- **Written are the user pages, and pages 0 to 2 (the UID) of a changeable tag whose kind is recognised.** Lock bytes, page 3,
  configuration, password, signature and version never are.
- Forbidden, in red:

| case | |
|---|---|
| another type, also a larger one | the configuration lies at other pages |
| the card is not completely read: a user page, page 0 to 3 or the configuration unknown | |
| the card has an active text mirror | its memory is not the real one |
| the blank has any lock bit set | |
| the blank has a password: protection starts in the user memory, or the pages cannot be read | |
| the blank has an active text mirror | |

### Kinds of changeable tags

Step 1 asks in this order and stops at the first answer. Nothing is written. A genuine tag answers none of them.

| kind on the page | asked | told by | UID |
|---|---|---|---|
| direct write | RATS (`E0 50`) | the ATS `0A 78 00 81 02 DB A0 C1 19 40` | again |
| USCUID-UL | the same answer | 16 configuration bytes: 0 and 1 `85 00` or `7A FF`, 3 = `A0`, 6 = `0A` | again |
| NTAG21x | `30 F0`, `30 FC` | both answered, byte 0 of `FC` at most 2 and three zeros | again |
| UL-5 | READ_SIG (`3C 00`) | UID starts `AA 55`, Mikron's version of 41 pages, signature all zero | once |
| Gen1a, Gen1b | field off and on, `40`, `43` | `40` answered, `43` or not | again |
| password | PWD_AUTH with `B6 AA 55 8D` | accepted | again |

- A USCUID-UL that does not take pages 0 to 3 directly is recognised only if `40` is answered.
- **PWD_AUTH** is the last question and is asked only when nothing else forbids the write, the UID is to change and CFG1 was read with
  AUTHLIM 0. So a genuine tag without a limit gets this one wrong password, which is not counted. It is asked again while writing,
  each time after CFG1 was read once more.
- A Mikron tag of 41 pages (UL-5 and others) counts as a UL21 when it is a recognised kind, or already carries the card's UID.
- No kind: "Data only, the UID stays", as onto a genuine tag; a RATS answer that names none: "Unknown kind: its UID is not changed."
- With a kind the page says "Changeable NTAG (kind)" or "Changeable Ultralight (kind)", "The UID can be changed again." or "The UID can
  be set once only.", and "UID and data" with the new UID.

### Writing

- The page says "Not copied: lock bits, page 3, configuration, password." and names a page 3 that differs.
- Step 2 selects the blank again. A refused write: field off and on, select, at most 3 times.
- **UID first**, except on a UL-5: pages 0, 1, 2 with nothing between, both check bytes calculated, lock bytes zero, the internal byte of page 2 as the blank
  has it (NTAG21x: `48`). A UL-5 takes 2, 1, 0, and page 0 a single time. Gen1a and Gen1b get the wake-up before each page. A page that
  brings no answer does not stop the next (a UL-5 does stop); a page that is refused does.
- Then field off, on, select by the new UID, and pages 0 to 2 are read and compared. Not equal: once more (not a UL-5), then "Not
  finished"; no user page is written.
- **UL-5:** the user pages first, read back and compared. Only then the question "Change the UID to 04 11 22 33 44 55 66?" with "This
  blank takes it only once." (`write uid`, below). Yes: the pages are compared once more (a difference: "Not finished: the data differs.
  UID kept."), then the UID pages. No: "Data only.", the UID stays. No answer in 60 s: "Not finished". A copy that is not complete is
  not asked.
- Pages that are equal are not written. Then every user page is read back; what differs is written once more. At the end the UID is
  selected and read once more.
- BACK before the first UID page: the UID stays. After it, the check still runs.
- Taken away between pages 0 and 2, a tag may hold a check byte that does not fit its UID; a select may then not find it: "Not finished:
  UID may be half written."
- Result: "Copy complete." if UID and all user pages are equal, "Data only." with the UID that stays, else "Not finished".
- WRITE again on a copy whose UID is written asks "Is this the original?" and writes what differs.
- The lock opens the lowest layer for the user pages of that type on that UID; pages 0 to 2 only as the 12 bytes of the plan, with right
  check bytes and no lock bit. No other page below 4, none above the last user page and nothing to another tag can be sent.
- Never sent: `E2`, `F0 00`, `F1 00`, `F6 00`, `A2` to page `FC`, `E1`, `CF`, `20`, `23`.

## NSC onto NSCK

The blank goes on the back, where NSC is read. A blank is taken as usable once.

- **Step 1** takes up to five looks, a blank may miss one or be received badly. A look: field on, find, HALT and find again, where
  only a whole other UID counts, as a second card; field off and on, find the same UID, RATS. Nothing depends on the card obeying
  HALT. A collision or silence means another look. Several cards: two UIDs, or a collision and never a clean look. `nsc raw` looks
  the same way. An NSCK is one card with a 7-byte UID, ATQA `44 00`, SAK `20`, that answers RATS (`E0 50`) with
  the ATS `05 72 F7 60 02`, all five bytes. Anything else is shown and refused; for a card with that ATQA, SAK and UID length the
  page says what RATS brought: `ATS` and the bytes, `no ATS`, or `RATS failed` with the reader chip's error bits. Before all that the
  NSC signal is looked for on the back: an NSC card or a written blank is named and refused, also one that still answers as a card.
  The page shows UID and the ID to be written. A blank on the back is also asked for pages 3 and 4 (`51 03`): "Holds frame bytes ..."
  where they are not all zero. Where they are already the bytes to write: "Already holds this frame.", no start.
- **Step 2** is one session and no look: chip reset, field on 7 ms, REQA (once), selection, RATS; then, only for the UID of step 1
  with ATQA `44 00`, SAK `20` and that ATS, `54 03` with the frame scrambled by the UID, `A2`, 10 ms, `54 04`, `A2`, 10 ms,
  `51 03`, chip power-down. No HALT. No answer or no ATS before the first write: another session, at most 5.
- **Read-back:** pages 3 and 4 against the 8 bytes sent, each read tried twice. Equal: the pair is not sent again. Not equal or no
  clean answer, and an answer to a write missing: both again with the field left on, at most 3 times. A further session, and one after
  a step 1 that got no read, asks `51 03` before the first `54`.
- **Check:** field off 100 ms, then first the NSC signal, before anything is said to the card. "Copy complete." when the ID heard
  equals the one in memory, whether or not the blank still answers as a card; another ID ends it. Nothing heard and the read-back
  equal: the result is complete, with "Frame stored. NSCK-III: not confirmed on a reader." in place of "Copy complete." Such a blank
  stores the frame and sends none (`spec/nsck.md` section 9); only a reader can tell whether it is accepted. Otherwise a look as in
  step 1, with 15 ms of field before REQA. A blank that still answers gets both halves again, at most 3 sessions. Silent or a
  collision: the check is repeated for up to 5 s.
- Not finished with a read-back that differs: "Not finished: the blank holds other data." and "Read ..." with the 8 bytes.
  Without a clean read-back the reason says what the blank did.
- The end of the page lists what each pair of writes got back: `A2`, `no answer`, or the reader chip's error bits, the length, the
  bits of the last byte and the first two bytes.
- BACK stops before the first half only, or before a further session. An error between the halves leaves "Not finished".

## FeliCa Lite-S onto a Lite-S

On the back, with an FM17550 only ("The back reader of this unit has no FeliCa." otherwise). The IDm cannot be copied:
the copy keeps its own, and the page says so. Copied are S_PAD0 to S_PAD13 and REG, nothing else.

- **Step 1:** chip reset, 212 kbit/s, field on 21 ms, Polling for `FFFF`. A garbled answer three times: "Only the blank, please."
  Then the Lite-S check of `READ.md`; anything else, a Standard card too, is shown and refused: "Only a FeliCa Lite-S can be
  written." Then MC (block `88`) and blocks `00`-`0E` are read through `000B` and compared with memory.
- The page: IDm, "The IDm cannot be copied", the blocks to write, those unknown in memory (they stay), and "Not copied: MC, keys,
  ID, SER_C, system blocks." A block that differs and is read-only by the blank's MC forbids the write ("Read-only on the blank").
  One that is equal does not. REG (block `0E`) is written only where RegA and RegB do not grow, since a Lite-S only lets them go
  down: "REG goes down; it can never go up again." or "REG is not copied: it can only go down."
- The same IDm as the card in memory: "is this the original? again to write", OK twice.
- **Step 2:** a new session, Polling, the same IDm (else nothing is written). Then one Write Without Encryption to `0009` a block,
  each read back through `000B`. Differs: written once more, then "Not finished: a block reads back otherwise." A status other than
  `00`: "Not finished", with the block and the status. A missing answer is read back too, it may have been taken.
- **Check:** all of `00`-`0E` read again; complete when every block known in memory is equal (REG only where it was planned).
- **Never sent:** a write to MC, ID, D_ID, SER_C, SYS_C, CKV, CK, MAC, MAC_A, WCNT, RC or STATE, a write to any service but
  `0009`, more than one block a write, a write to a Standard card, Authentication1 and 2. MC is never changed, so nothing is
  locked or made read-only by a copy.
- Taken away: up to 5 s for the same IDm, then on with the block in work. BACK stops after it.

## 125 kHz tags onto T5577

- Written at 125 kHz, EM4100 also at another carrier (below). HID and FDX-B: `spec/lf_formats.md`.
- Step 1 listens at 134.2 and at 125 kHz and names what the blank sends now: EM4100, HID or FDX-B with its number, or none.
- Step 1 also asks a tag that sends a number whether it is a T5577. No answer: "Not recognised as T5577. It may have a password."
  The start is allowed; the comparison shows whether it worked.
- A T5577 answers in the coding it is set to, and only Manchester answers are understood. One that is set to HID or FDX-B
  cannot be asked: "Cannot ask if it is a T5577." The start is allowed all the same.
- A write that was broken off can leave such a chip with data that is no number. It still sends the waves of HID or FDX-B;
  they count as a blank, with "No number on it", so that WRITE can complete it.
- Data blocks first, then block 0. Lock bit always 0, never page 1. A password only as the setting "T5577 lock" says (below).

| card | block 0 | data |
|---|---|---|
| EM4100, 64, 32 or 16 periods per bit | `00 14 80 40`, `00 08 80 40`, `00 04 80 40` | blocks 1, 2 |
| HID | `00 10 70 60` | blocks 1 to 3 |
| FDX-B | `00 09 80 80` | blocks 1 to 4, application bits included |
| SID, GID, 32, 40, 50, 64 periods | `00 rr 80 n8`, `00 rr 80 n0`; rr = `08`, `0C`, `10`, `14`; n8 = 32 n + 8, n0 = 32 n | blocks 1 to n |
| T5577 content | as read, see below | blocks 1 to n, n = number of blocks in the setting |

- The lock takes only these settings, each with exactly its number of blocks.
- SID and GID are written and compared as T5577 content; their settings are among those below.
- **T5577 content:** block 0 must be known, Manchester with 16, 32, 40, 50 or 64 periods per bit, 1 to 7 blocks, with or without terminator. Forbidden, in red: password
  mode, any bit set that `spec/lf_formats.md` section 2 does not name, an unknown block among 1 to n. Blocks after n are left as they are, and the page says so if
  they were not zero in the card.
- It is compared by reading blocks 0 to n back one by one, after page 1 block 1 has given the place of the words. A block that reads
  otherwise is asked up to 3 times.
- Step 1 asks every blank for such content, also one that sends nothing. A tag that sends an even rhythm but no number may be a
  T5577 with a password: the start is allowed.
- Then field off, on, and the number is read as usual, FDX-B at 134.2 kHz with all its bits compared. Equal to before and already right at the start: nothing is written, and the page says so.

### T5577 with a password

- **Opening.** Unchanged after writing without password: the block 0 write with a password (70 bits, password bit clear), then the
  whole again and compared, once for each password: `19920427`; the own one, if the setting is "own"; `51243648`; `000D8787`
  (`spec/lf_125k.md`). A chip without password mode ignores a frame of that length. A read with password is never sent.
  The result says "Opened with password …" if a try with a password opened it.
- An unknown password: "Not finished". No frame that could lock the tag is sent.
- A tag also heard at 175 to 500 kHz (next but two sections) gets only the block 0 write (`00 08 80 E8`) per try, first
  without password, then with each one; once it answers it is written, and "Opened with password …" is said only if a
  password was needed. None opens it: "Not a T5577, or its password is not known. Not written."
- **Locking**, with the setting not "off", only after the data was compared, and said before the start ("To be locked: …"):
  1. Block 7 = the password; block 7 is read back. Under HID or FDX-B it cannot be read, so block 0 is `00 08 80 40` for this step.
  2. Block 0 with the password bit, last.
  3. The number is read again. A tag with Manchester coding must also no longer answer the T5577 question; content without a
     number must still send an even rhythm.
- "Locked with password …" only when all of that holds. Each step is sent up to 3 times. Block 7 not read back: the password
  bit is never set.
- A lock that fails under HID or FDX-B (tag taken away, block 7 not read back, password bit not proven, a stop) leaves
  block 0 as `00 08 80 40`: its value is written again, also with the password if the bit went out, up to 3 times, each
  followed by the field off and on and a listen. "Written, but not locked." only if the number is heard, else "Not
  finished. WRITE again repairs it."
- A tag without production data cannot be asked, so its block 7 cannot be read: it stays unlocked.
- Content of 7 blocks uses block 7: written without password, "Not locked: block 7 holds data." With fewer blocks the
  password takes block 7, whatever stood there.
- An unlocked tag (one that answers) that already sends the number or content is written again to lock it. HID and FDX-B cannot
  be asked: "Nothing to write."

## The blank again at step 2

Another tag may lie there that sends the same number. Before the first frame of any kind, and again when a blank that was lost is back:

| step 1 named | step 2 wants |
|---|---|
| T5577 | a T5577 answer with the same production data |
| K8678, ID8211 | the Hitag answer with the same UID, configuration and page 43 |
| EM4305 | words 0 and 1 (chip and serial number) as in step 1 |
| ID8265/ID8210 chosen | the same number, no T5577 answer, no Hitag answer |
| a blank that could not be asked: password, HID or FDX-B waves | the same number (without one, its waves or rhythm), no Hitag answer |

Where no T5577 answer is wanted, the order is: the look at 175 to 500 kHz (nothing may be heard there), the number at 125 kHz, then, last
before the frames, "no Hitag answer": 3 sessions as in step 1, nothing that is or looks like a UID. Otherwise nothing is written: "Not the blank looked at.
Press WRITE again." A blank lost while writing may be half written, so its number is not asked for then; after frames the result is "Not
finished: not the blank looked at."

## EM4100 onto K8678 and ID8211

Facts and frames: `spec/k8678.md`. At 125 kHz, and for a tag made for them at 175 to 500 kHz (next section). 64 periods per bit only; another
rate is refused for such a blank.

- Step 1 asks a tag that is no T5577 for its UID (up to 5 requests in one field), then SELECT. Only if the configuration has byte 0 with `10` in the last two
  bits and AUT set, it logs in with `BB DD 33 99`, and after a refusal, in a new field, with `AA AA AA AA`; each is tried twice, since a lost
  answer looks like a refusal. Page 43 decides: `68 04 39 E0` K8678,
  `68 06 39 E0` ID8211. Anything else is not written this way.
- No UID: asked in 3 sessions, the field off between. If one of them had an answer that did not decode (8 rising edges or more, 256 or 512 us
  apart, at least one of 256, and quiet after 20 ms, which a tag that sends by itself is not), it is a Hitag tag: nothing may be written and
  no T5577 frame is sent. "It did not answer clearly. Move it a little and press WRITE again." Only without any such answer is it treated as
  any other tag.
- The UID answer is placed by time: PB5 may stay high over the first edges, so up to 4 units of 256 us may be missing from the start mark. The
  first edge is 1622 us + k units after the frame, +-40 us, and the rest is counted from edge to edge.
- Refused, with the reason: pages 4 and 5 locked; settings that do not send pages 4 and 5 as Manchester at 64 periods. The settings are not changed.
- **Written are pages 4 and 5, nothing else.** Never page 1 (settings, locks), 2 (password), 3 or any other: no such frame can be built. The tag keeps its password and
  can be written again.
- One session, timed by the interrupt: UID, SELECT, login, page 43, then for each page: write, both `01`, read back. UID, configuration and page 43
  must be those of step 1, or nothing is written.
- A page that already holds the right word is not written.
- The carrier stays on until the last `01`: a cancel takes effect after the session. The layer that drives the carrier holds it: while such a
  session runs, switching it off or using it otherwise does nothing, and power-off and restart wait. A session takes under 0.6 s.
- A step that fails: field off at least 20 ms, the session again, 3 sessions in all. Pages 4 and 5 can be repeated. A blank that no longer answers
  is waited for 5 s.
- Then field off, on, and the number is read as usual.

## Tags for another carrier

175 to 500 kHz. Tags for these carriers may be K8678s (`spec/k8678.md`, "Other carriers"), and a T5577 works at 100 to 150 kHz only.
**Only a K8678 or ID8211 that proves to be one is written there**, pages 4 and 5. No T5577, ID8265 or ID8210 frame goes out above
134.2 kHz.

One exception to the refusals below: a tag that sends a number at 125 kHz, gives no T5577 answer there and is no Hitag at any
carrier may have a password. It is treated at 125 kHz as such ("T5577 with a password"), though heard elsewhere too, and is not
offered as ID8265/ID8210. Step 2 does not look at the other carriers for it. Its number not heard at 125 kHz, it is listened to there
up to 3 more times before it counts as heard only elsewhere.

- Step 1 looks there for every blank that answered neither as a T5577 nor as a Hitag at 125 kHz, whatever the card: passworded T5577,
  read-only tag, HID or FDX-B waves, the blank offered as ID8265/ID8210. Heard at 175 to 500 kHz and not excepted above: it gets no 125 kHz frame either. A blank
  heard nowhere at 125 kHz is looked for there with an EM4100 card of 64 periods only. Tried in turn: the carrier the card is made for,
  then 175, 250, 300, 375, 500 kHz. Nothing heard anywhere there: back to what was heard at 125 kHz.
- A tag for one of these carriers may be half heard at 125 kHz: it answers as a Hitag there and cannot be made out, or its password
  seems wrong. It is looked for at these carriers too, all five asked, and written where it proves. Proven nowhere: what 125 kHz said
  stands ("It did not answer clearly.").
- Where a K8678 would prove at several carriers, the first in the order above is taken: nothing measured tells which is its own.
- A 125 kHz tag may answer at 175 kHz too (`spec/lf_125k.md`). A K8678 that proves to be one at 125 kHz is written there; another tag
  heard at 175 kHz falls under the exception above or is refused like the others. A blank whose T5577 answer is heard at 125 kHz is a T5577 and is not looked for.
- At each carrier where a tag is heard it is asked as in step 1 at 125 kHz, then pages 4 and 5 are read too. The answers are decoded
  leniently there (a data bit without a rising edge counts as 1, the CRC decides), so **two whole sessions** must give the same UID,
  configuration, page 43 and pages 4 and 5, all with a right CRC. The first carrier with that proof counts, whatever was heard before:
  a failed proof does not end the look. A tag heard somewhere and proven nowhere in that order is then asked at the carriers where it
  was not heard too, so all five have been asked.
- At these carriers the UID request is sent up to 8 times.
- Proven: "K8678 at <n> kHz, back", and the start as for a 125 kHz blank. Heard but proven nowhere: "Tag at <n> kHz" (the first where it
  was heard), "No K8678 at 175, 250, 300, 375 or 500 kHz. Not written.", no start, and `write go` refuses.
- GO is one session as at 125 kHz, at that carrier: the same UID, configuration and page 43, or nothing is written.
- Frame times: `spec/k8678.md` "Other carriers". The listening after a frame is shorter by the carrier's ratio. After data (the password,
  a page) it is 8 ms, since it is not known whether the programming time is in periods of the carrier or fixed; the `01` is taken at
  either place.
- PB5 stays high after a long frame for a time that is long against a fast answer, so the `01` after the password, after a write command
  or after its data may not be heard. None is needed there. Page 43 is read in any case and only a login gives it; a step 1 that heard no
  `01` and reads nothing tries the other password. The data follows the write command in any case (a tag that did not take the command
  takes no data), and **a page counts as written only if it reads back right**. The first read after the password often comes while PB5 is still high, so a read of a page, page 43 included, is tried 3 times in the same field. GO has 5 sessions.
- Then field off, on, and the number is read as EM4100 at the same carrier.
- **500 kHz is different:** the pages cannot be read there (`spec/k8678.md`, "500 kHz on this board"), so none is read and none is a proof.
  - Step 1 takes a tag only if its UID decodes, SELECT answers with a right CRC and configuration `DAA40000`, the login gets its `01`, twice
    the same, **and** the EM4100 number it sends is heard at 500 kHz. The page says "Pages not readable: checked by number."
  - GO first hears that same number again. Then UID, SELECT (the same), login, password, and the two pages: command, data, without
    waiting for an `01`. Nothing is read.
  - **Complete only when the new number is heard 3 times**, each after its own field off and on. Anything else: the session again, with the
    other known password, 5 in all; then "Not finished".
  - Selected there but login or number not heard: "K8678 at 500 kHz", "Its pages cannot be read, and its login or number was not heard. Not
    written."
  - A tag left with one page written sends no number that decodes, and step 1 then refuses it at 500 kHz.
- `lf hts ... khz <n>` measures such a tag without writing.

## EM4100 onto EM4305 and EM4205

Facts, frames and test values: `spec/em4305.md`. At 125 kHz, 64 periods per bit, EM4100 only.

**Look.** A tag that answered neither as a T5577 nor as a Hitag, also one that sends nothing, is asked for word 0: carrier off 20 ms, on,
100 ms, then the read command, twice. No answer: the same after a login with `00000000`, then with `84AC15E2`. Reads and logins only.
The answer comes in the coding and rate of word 4, which cannot be read yet: Manchester and biphase (a 0 changes in the middle of
its bit), 64 and 32 periods per bit, are all decoded at once. A new blank is as a rule in biphase at 32 periods.
It is taken for one if the answer has the preamble and all parities, word 0 names a chip of the family and word 1 is another word. Then
words 1 and 4 are read, and the other carriers are not searched.

- The page says "EM4305 blank, back" (or EM4205), the number it sends, the new one, "Written: words 4, 5 and 6." and "Stays: password,
  other words.". If word 4 asks for a login: "Its need for a login is removed."
- EM4469 and EM4369 are named and not written. A card that is not EM4100 with 64 periods is refused.
- **Answered but not read:** at least twice an answer to word 0 began with the preamble in the same coding and rate, or word 0 was read
  and word 1 not. Word 2 is then asked, which the chip refuses; a tag that only starts over after a command begins that answer the same
  way and does not count. Else: "It answers like an EM4305, but was not read. Not written.", no start, no T5577 frame.
- One whose login is neither of the two, with reading behind it, is not recognised and is treated as an unrecognised tag.

**Frames.** Start gap 55 periods, gaps of 14, a 0 is 18 periods of carrier before its gap, a 1 is 32 with none. 20 ms of carrier after a
login or write. Only these can be built: login with `00000000` or `84AC15E2`, read word 0 to 15, and, behind the lock, write words 5 and 6
with the frame of the plan and word 4 with `0001805F` (for ERASE `0002008F`). There is no frame for protect or disable, none that writes word 2 (the password),
14 or 15, and none that writes a setting which needs a login.

**Write.** Words 0 and 1 again, then words 6 and 5, then word 4; a word that already holds the right value is left. Then words 4 to 6 are
read back. Not equal: field off and on and once more, after a login with `00000000`, then `84AC15E2`. A tag that no longer answers is
waited for 5 s; another serial number ends it. BACK takes effect after the frame in work.

**Check.** Words 4 to 6 read back equal, then field off, on, and the number is read as EM4100. "Copy complete" only if both agree.

**Measuring** (script only, reads and logins, never a write): `lf em4305 info` prints the chip type, the login that was needed, every word
but 2 and what word 4 says. `40` asks with the shorter start gap of 40 periods (default 55); `raw` adds up to 400 edges after the first
question, `+` or `-` for the level after the edge, then us, and for each coding and rate the most bits in a row and where the preamble
ended.

## EM4100 onto ID8265 and ID8210

Facts, frames and test values: `spec/id8265_id8210.md`. At 125 kHz, 64 periods per bit only.

- Such a blank cannot be recognised without writing to it. It is offered, never chosen by itself: for a blank that sends an EM4100 number
  and did not answer as a T5577, RIGHT on the page (or `write as id82`) chooses it, LEFT (`write as t55`) goes back. The page says that this
  cannot be checked first, and that a real Hitag µ tag would be overwritten.
- GO listens again, asks the T5577 and the Hitag question (an answer to either: nothing is written), then sends rounds: field off 10 ms, on, 3 ms later the
  login, then block 0, block 1 and the configuration `05 80 00 00`, 20 ms of carrier after each frame. Then field off, on, and the number is
  read and compared.
- Passwords `00000000` and `9AC4999C` in turn, at most 4 rounds. **The password block is never written** and there is no frame for it; the
  tag keeps its password. No lock bits.
- BACK takes effect after the round, so that no block is left out.
- A T5577 write that left such a blank unfinished ends with "ID8265/ID8210: WRITE again, then RIGHT." Not after a
  stop, and not for a blank step 1 named T5577, EM4305 or Hitag.

## Result

| result | sound |
|---|---|
| "Copy complete. 64 of 64 blocks equal, same UID." | good |
| "Data only. The UID stays 64 77 8B 80." | question |
| "Not finished: sector 7 refused." and what is on the blank | bad |

Where trailers were left out for unknown keys, the page says "Data copied, not the keys." in place of "Copy complete." and
"Keys unknown: its reader may refuse this copy." (`card` and `write` commands still call the result complete).

Only what was read back counts as written.

## The lock against accidental writing

- The lowest layers refuse every write command. Step 2 opens them for one blank, by its UID, and for the blocks of the plan; step 3 for block 0,
  one time. The end of the job, a cancel or an error closes them.
- The sealing block is in the lowest layer, which sends it only when opened for it, once, and only after it has read the expected settings. The
  M+ lock opens for the trailers alone. Undoing a lock adds those sectors' trailers to the plan of step 2.
- NSCK: the two commands go out only to the blank of the UID of step 1, after it has answered RATS with that ATS since it was
  selected, and only to pages 3 and 4. Step 1 opens the lock for its `51 03` alone and closes it at once.
- The login `80`, `A8` and `20` `23` while writing: only for a plan of that kind, to its blank. `E0 00` and `80 00` belong to step 1; after `E0 00`
  the lowest layer drops the field itself.
- For the 125 kHz side the same: only the frames of the plan, built by the hardware layer from block or word and data.
- FeliCa (`felica.c`): Write Without Encryption is the only write it builds, to `0009`, one block, and only for the IDm and
  the blocks `00`-`0E` of the plan that step 2 opened. Every other command but Polling, Request Service, Request Response,
  Read Without Encryption and Request System Code is refused before it is sent.
- DETECT, READ, EDIT and the hardware test never open the lock.

## Commands

| command | does |
|---|---|
| `write look` | step 1 |
| `write look khz <n>` | step 1 at this carrier only (125, 175, 250, 300, 375, 500), with an EM4100 card: the K8678 proof there, whatever answers elsewhere. Anything but a K8678 or ID8211 proven there is refused. `write go lf` then writes and checks at that carrier. For a script only; the pages have no such choice |
| `write` | state, blank, plan, one line for each point of the table above, progress, result. After a K8678 or ID8211 was written also "trace" lines, kept until the next write: each answer about pages 4 and 5 and each that did not do, with the session, `ok` or `no`, and its edge distances; the last 16 |
| `nt magic` | what an Ultralight or NTAG answers to each question of "Kinds of changeable tags" but PWD_AUTH: UID, ATQA, SAK, version, pages 0 to 3, RATS, `30 F0`, `30 FC`, signature, wake-up, kind. Both readers; writes nothing |
| `write as id82`, `write as t55` | the choice for an ID8265 or ID8210 blank |
| `write go <uid>` | step 2; the UID as given by `write look`, for 125 kHz `lf` |
| `write uid <uid>` | step 3; without it block 0 is left alone. `write uid no` keeps the old UID and finishes, as BACK on the page. No answer in 60 s ends the job |
| `write seal <uid> ok` | "The seal", after a copy that `write` shows as "seal possible"; `<uid>` is the blank's. Without `ok` refused |
| `write stop` | cancels; before the sealing block, nothing is sealed |
| `mf magic` | for measuring, no card in memory needed, never writes: the blank's UID, what `40` `43` and `20` `23` answered, the settings after each (with the PFUID case named), what `80 00` answered, and the kind those alone give |

## Tests on the PC

- EM4305: the frames and test values of `spec/em4305.md`; blanks open, locked and silent; told apart from T5577, K8678, ID8265 and plain
  EM4100 tags; taken away, swapped, stopped, a word it does not take; a setting that would lock is refused. No frame of it may read as a
  T5577 write.
- FeliCa Lite-S (`tests/app/fakes/fake_felica.c`): write with read-back, again with nothing to write, REG that would grow, a read-only
  block that differs and one that is equal, the same IDm, a Standard card as blank or in memory, an FM17580, a refused write, lost
  answers, taken away and back, taken away for good, stopped. The lock outside the plan. A write to a system block, another service, a
  Standard card, or Authentication ends the run.
- NSC: a model of card and blank (`tests/app/fakes/fake_nsc.c`); the test values of `spec/nsck.md`, section 6; a write to anything that
  has not shown itself as an NSCK fails the test; the blank taken away at each exchange.
- Ultralight and NTAG: each type, each kind of changeable tag, every refusal, taken away and stopped at every step; no page outside the
  user memory and pages 0 to 2 changes, and a tag with AUTHLIM gets no password. A forbidden command ends the run.
- USCUID by either wake-up, UFUID, PFUID, M1-7B with a 7-byte UID, GDM and GDCUID, shadow mode, a login `80` that reaches no block: look,
  write, erase, taken away, `mf magic`. A frame to a PFUID after its `A`, a write of settings or a sealing block ends the run; only the tests of
  the seal allow the latter.
- The seal and the M+ lock: each kind offered or not, every refusal, taken away at each exchange, no other step reaching the seal; each setting of
  the lock, and `none` changing nothing. Undoing: each setting, a trailer the card does not have, a UID only, a trailer that protects itself,
  taken away at each exchange.
- Models of blanks: ordinary card, Gen1a, Gen1b, changeable UID, UID changeable once, QL88, HUID, M+, FUID, used QL88 and HUID, 7-byte UIDs, T5577 with and without
  password. The model fails the test on a write outside the plan, a second write of block 0, contradictory access bits, a lock bit, page 1. A command that must never be
  sent ends the whole run, in every suite.
- Another blank of the same kind and UID in place of the first at every single step: it never gets the UID without the data.
- Taken away and cancelled at every single step, then WRITE once more: the copy is complete, no sector is locked out.
- Suite `stop`: each outside stop and BACK during a Classic, Gen1a, phone, NTAG, NSCK write and an erase; no half-written
  block, nothing new after it, and the same step again completes. The models fail a test on a field off or another frame
  between `A0` and its data or inside a magic sequence.
- Every line of the table before the start. The original on the reader: nothing written.
- No write command from any page or command without `go` or OK.

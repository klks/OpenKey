# Acting as a card

SIMULATE makes the unit answer a foreign reader in place of the card in memory. For 125 kHz tags: EM4100 at all six carriers,
HID, SID and GID at 125 kHz and FDX-B at 134.2 kHz. Hardware and frames: `spec/lf_imitate.md`, `spec/lf_formats.md`. The antenna for it is on the **back**.

An NSC card only repeats its frame and is imitated too ("NSC" below). ISO 14443-A cards (Mifare Classic, Ultralight, NTAG and others
with a UID) need reader 1 to be a chip with card mode, an FM17550 answering `88` (`spec/card_mode.md`, `UPGRADES.md`); then
the unit answers up to the selection ("ISO 14443-A" below), an Ultralight or NTAG also serves its pages ("Ultralight and NTAG" below), and a
Mifare Classic its sectors ("Mifare Classic" below). A reader may write to both.
A FeliCa card needs the same chip; the unit answers with its IDm and serves its open blocks, those that need no key; to some of them a reader may write ("FeliCa" below).

## Page `simulate`

Opened by the tile, by SIMULATE on the menu and by SIMULATE on the card page. It shows the card in memory and the carrier.

| card in memory | |
|---|---|
| EM4100 | ID, decimal, carrier, periods per bit; "Antenna on the back." |
| FDX-B | country, number, "134.2 kHz" |
| HID | the 44 bits, facility and number if it is the 26-bit form, "125 kHz" |
| SID, GID | the data, the number of bytes, periods per bit, "125 kHz" |
| NSC | "NSC", ID, "13.56 MHz"; "Not tested on a real reader." unless reader 1 is known to have card mode |
| ISO 14443-A, reader 1 with card mode or not yet known | the type, UID, ATQA and SAK, "13.56 MHz", "Up to the selection only." |
| Mifare Classic with at least one key known that opens a sector for reading | the same, but "Sectors served, a reader may write." and, if some are missing, "14 of 16 sectors known.": sectors whose data blocks and access bits are known, as on the card page |
| Ultralight or NTAG with at least one page known | the same, but "Pages served, a reader may write.", or "Pages served, read only." for a type whose rules for writing are not known ("Writing" below), and, if some are missing, "43 of 45 pages known." |
| FeliCa, reader 1 with card mode or not yet known | "FeliCa" or "FeliCa Lite-S", IDm, PMm, the first three system codes (`..`: there are more), "13.56 MHz", "Blocks served, a reader may write.", or "Blocks served, read only." where nothing can be written ("Writing blocks" below), or "IDm only, no blocks." if no block of it is known |
| ISO 14443-A or FeliCa, reader 1 without card mode | "Needs a reader chip with card mode." |
| ISO 14443-A, UID of other than 4, 7 or 10 bytes | "This UID cannot be simulated." |
| T5577 without a number, other tags | "This tag cannot be simulated." |
| none | "Read a card first, or make a new one with EDIT." |

An NSC, ISO 14443-A or FeliCa start whose reader chip stays silent ends with "The reader does not answer." An ISO 14443-A or FeliCa start on a chip
without card mode ends with "Needs a reader chip with card mode."

| key | does |
|---|---|
| OK or SIMULATE | starts; again: stops |
| LEFT, RIGHT | carrier, 125 to 500 kHz, EM4100 only. At first the one the tag was made for, else 125. While running it stops first |
| EDIT | page `edit`, only while stopped |
| BACK | stops, or leaves when stopped |

- Opening the page starts nothing. SIMULATE on the menu opens it only.
- BACK, when stopped, leads to the card page if the page was opened from there.
- A change of the card in memory, a job (setup, format), an update arriving or switching off stops it. `edit` commands answer
  "busy" while it runs.
- While running: "Sending", in large type the ID, number or UID, the time since the start; for ISO 14443-A also "Selected:", how often a
  reader selected it, where pages or sectors are served "Reads:", how many READ and FAST_READ were answered, for a Mifare Classic "Logins:", how
  often a reader proved a key, and where a reader may write "Written:", how many writing commands were taken; for FeliCa "Polled:", how many Pollings were answered, and where blocks are served "Reads:" and "Written:" as above. The unit neither switches off nor dims. It ends by itself after 5 minutes; the page then says so.
- While a reader writes: "Saved:" and the name of the copy once there is one, or "Not saved:" and why ("The copy", below).
- After a run in which a reader wrote: "Reader changed 3 blocks.", the number of different blocks, or "3 pages." with the counters counted
  as pages, and the same lines.
- Before a start: "A newer copy exists:" with its name, if the card in memory is not from the copy but there is one of the same UID beside its
  file: this card may hold an old code, and what a reader writes now replaces that copy. "A copy exists:" for a card that is in no file.
- Whether a reader is there is not known, and the page does not claim it.
- Leaving the page by a command or an error stops it too. DETECT, READ, WRITE, Frequency and the hardware test never start while it runs.

## Sending

- Own carrier off before the switches change, both reader chips asleep. Pins, order and end: `spec/lf_imitate.md`, section 2.
- The frame is made of distances between edges, first into a buffer (a bit each: the short or the long one of two), then the timer runs from it
  without the main loop. The pin is toggled by the timer's compare itself, so a late interrupt does not move an edge. The next edge is
  added to the compare value. Repeated without a gap.
- Half bit of EM4100: periods per bit / 2 / carrier. Below 60 us it is refused: "Too fast for this carrier."
- HID: a 0 is waves of 32 + 32 us, a 1 of 40 + 40 us, 400 us per bit. A 0 has 6.25 waves: only whole waves are sent and the rest is carried over, so that
  the frame of 96 bits is 38.4 ms long, 540 waves.
- EM4100 is sent with the levels opposite to those that PB5 shows when such a tag is read; `inverted` turns them over. For HID and FDX-B it does not matter.
- SID and GID: Manchester, levels opposite to PB5's as for EM4100, half bit = periods per bit / 2; a SID pass starts with the
  terminator, 8 half bits, at PB5 `H L H H H L H H`, whose run of three is the only distance that is neither short nor long.
- A late interrupt (the next edge already passed) is counted, and the number is shown by the command. It must be 0.
- The app never programs the internal flash; settings and state go to the SPI flash, which holds up the main loop, not the
  interrupt. `loop` shows such rounds. Saved cards, the remembered keys and the test report are written while it sends: the
  SPI flash is on SPI1, the readers on SPI2, and no driver masks the interrupt.
- The rest of the app goes on: screen, keys, USB.

## NSC

- `spec/nsck.md` 6.1, as the original firmware does it: PC9 is TIM3_CH4, toggling at each compare, 42 MHz, a half bit of 99 ticks.
  The frame is that of section 2.1, sent for any NSC card in memory: read, typed or from a file.
- Reader 1 (back) is held in reset for 6 ms and tried as READ does (version, FIFO; 20 ms). No answer: nothing is sent,
  the page says "The reader does not answer."
- With card mode (above): TxMode `12`, RxMode `00`, the frame 3 times (24 bytes) into the FIFO and Transmit, again from the
  interrupt as soon as one ends, about 1.3 ms each. PC9 is not used.
- Without: it is soft reset, set as 6.1 says, given the frame 8 times and told to Transmit; after
  every 9 frames of PC9 once more, the timer standing meanwhile (inside the interrupt).
- PC9 is forced high (`inverted`: low) for the first 10 ticks only; the first distance has the other level.
- End: PC9 low, timer off, reader 1 in reset.
- Whether a reader hears it by PC9 is not known; a stock X6 imitating NSC is read by the X100 (`spec/nsck.md` 6.1, item 8). By card mode an X6
  reads it (`spec/card_mode.md`, section 9).
- Reading NSC uses PA8 and TIM1 and is not touched.

## Card mode of reader 1

- Found by step 6 of `spec/card_mode.md` section 3: ready within 64 reads (an FM17550 at the first, an FM17580 never), then a soft reset.
  Known until the unit restarts, as yes or no.
- Looked at by `readers` (READ's check of the chips), when the page opens with an NSC, ISO 14443-A or FeliCa card in memory, and at a start
  if not yet known. The look on opening waits while DETECT, READ, WRITE or another job uses the readers.
- With card mode: set up as section 3, steps 2 to 18, register `26` = `55`; own field off throughout, the field bit never waited for.
- A timer interrupt (TIM3 compare 1, every 20 us, the highest priority) reads register `01` and does all the answering, so long
  main-loop rounds do not matter. TIM3 counts microseconds meanwhile. The main loop leaves SPI2 alone while it runs.
- End: the interrupt off, reader 1 powered off. A Transmit that does not end within 5 ms is counted (`unsent`) and dropped.

## ISO 14443-A

- `spec/card_mode.md` section 4, done in software: Receive (`01` = `08`); when the chip leaves it, the frame is read from the FIFO,
  the answer written, Transmit (`04`), and after its end Receive again. `13` bit 7 (CRC check) is set after a part of the UID and cleared
  after ATQA.
- REQA or WUPA: ATQA. `93`/`95`/`97` with NVB `20`: the part of the UID of that level and its BCC; with NVB `70` and the same 5 bytes: the
  SAK with CRC_A. A 7-byte UID has two levels and a 10-byte UID three, each but the last starting with the cascade tag `88` and answered
  with SAK `04`. The last SAK is the card's, bit 2 cleared.
- A part of the UID (NVB `21` to `6F`) is not answered; the card stays ready for the whole level.
- After the selection anything but REQA, WUPA or HLTA (`50 00`) is not answered and the card goes back to idle: no login, no
  read, no RATS. HLTA: halted, then only WUPA wakes it. An Ultralight, an NTAG and a Mifare Classic go on as below.
- Nothing heard for 10 ms counts as the field gone: idle, the halt forgotten.
- Time from the frame seen to Transmit: under 45 us; with the 20 us tick about 60 us from the frame's end, the chip wants the answer
  within about 80 us. Each tick costs one register read on SPI2, about a fifth of the processor.

## Ultralight and NTAG

For a card in memory with at least one known page, `card_nt.c` answers after the selection (`spec/ntag.md`, sections 2, 3 and 5).
A reader may write: the card in memory changes.

| command | answer |
|---|---|
| READ `30` | 4 pages; after the last page, and where a protected or unread page begins, it goes on with page 0. Refused if it starts at such a page |
| FAST_READ `3A` | all pages asked for; refused if one of them is protected, unread or not there |
| GET_VERSION `60`, READ_SIG `3C 00` | as read from the card; refused if it had none |
| READ_CNT `39` | the stored value, never counted up: 0 to 2 on Ultralight EV1; 2 on NTAG21x if the configuration has it on, and only after the password if it says so |
| PWD_AUTH `1B` | the PACK if the password is known and right, else refused. Wrong ones are not counted and lock nothing |
| WRITE `A2`, page, 4 bytes | the 4 bits `A`, or refused ("Writing" below) |
| COMPAT_WRITE `A0`, page, then 16 bytes with CRC | `A` after each; the first 4 bytes count. Refused at the command. A wrong CRC of the data: `1`, nothing stored. Data of another length: none |
| INCR_CNT `A5`, counter, 4 bytes | Ultralight EV1 only: `A`, the first 3 bytes are added. Beyond `FFFFFF`: `4`, the counter stays. Never behind the password |
| `1A` (Ultralight C), sector select `C2` | refused |
| anything else | none |

- A refusal is the 4 bits `0`, or `1` for a wrong CRC, and what the table says. After it, and after an unknown command, the tag is idle, or halted if a WUPA woke it from there.
- Password and PACK are read as `00`, also when they are known. "Known" is a password the user gave, a file holds or a reader wrote, not the `00` a tag shows.
  A PACK that is not known is sent as `00 00`.
- Protected for reading: from AUTH0 on, if PROT is set or its byte could not be read. If AUTH0 is not known: from the first unread page
  on. After the right password the pages there that are known can be read, until the next selection. The key of an Ultralight C (44 to 47) is never read.
- Number of pages and the places of password and counters are taken at the start, and addresses made from them only: the card in memory may
  change up to a main-loop round before the simulation stops.
- **Silence does not end the selection**, nor what the password opened. A phone waits far longer than 10 ms between two READs, and the unit cannot see whether
  the field is there. The price: after a reader's field was off, the tag is still selected. That does no harm to a reader that starts
  as the standard says, since REQA and WUPA are taken in that state too and a new selection closes the protected pages. A halt is
  forgotten after 10 ms as above.
- So that a REQA (7 bits, no CRC) gets through while selected, `13` bit 7 stays off there and the CRC of commands is checked by the program.
- The CRC of answers is calculated by the program while they go out; the manual of the FM17550 allows `12` bit 7 only above 106 kbit/s.
- A refusal is sent with `0D` = 4 (bits of the last byte), put back to 0 when it has gone out.
- Long answers: 8 bytes before Transmit, then 8 more at a tick whenever 40 or fewer are left in the FIFO. A byte takes 85 us on air, so a
  tick may be 3 ms late; the first may be 0.7 ms late. While it goes on, a tick reads register `0A` instead of `01`. If the
  FIFO did run empty, the answer is broken off and counted (`unsent`).
- On the PC's model (2 us a byte on SPI2 and 2 a transfer): 46 us from the frame seen to Transmit, 52 us the longest tick; 64 and 70 us for
  the 18 bytes of a COMPAT_WRITE.

### Writing

Rules: the data sheets NTAG213/215/216 (8.5, 8.8, 10.4, 10.5), MF0ULX1 (8.5 to 8.7, 10.4, 10.5, 10.7), MF0ICU1 (6.5) and MF0ICU2 (7.5, 9.3).
Types: Ultralight, Ultralight EV1, Ultralight C, NTAG213, 215 and 216. All others refuse every WRITE.

| page | written |
|---|---|
| 0, 1 | never |
| 2 | bytes 2 and 3, the lock bytes: bits are only set. Bytes 0 and 1 stay |
| 3 | bits are only set |
| dynamic lock page | the same, bytes 0 to 2 with their reserved bits; byte 3 stays. Ultralight C: bytes 0 and 1 |
| user pages | as sent |
| CFG0, CFG1 | as sent, unless CFGLCK is set or not known |
| password, PACK | as sent, also with CFGLCK |
| Ultralight C, 41 | a counter: any value onto 0, after that the lower half of byte 0 is added; refused beyond `FFFF`. The new value shows at once |
| Ultralight C, 42 to 47 | as sent |

- Lock bits: page 2 has one for each page from 3 to 15. The dynamic ones close 2 pages each from 16 on for NTAG213 and Ultralight EV1 128, 16 pages for
  NTAG215 and 216, 4 pages for Ultralight C, which has more for its pages 41, 42, 43 and 44 to 47. A closed page is refused.
- Block-locking bits: a lock bit they hold is not set any more; the WRITE itself is answered with `A`.
- Lock bits count at once on Ultralight EV1 and NTAG, from the next selection on Ultralight and Ultralight C. The data sheet of the NTAGs does
  not say when; they are taken as the EV1.
- From AUTH0 on writing needs the password, whatever PROT says. If AUTH0 is not known: from the first unread page on. Ultralight C has
  no way in there, its login is refused.
- New AUTH0, PROT, CFGLCK, counter bits, password and PACK count from the next selection on. The data sheets want the field off for CFGLCK, which the
  unit cannot see.
- Refused too: a page with bits that are only set, if it is not known, and every page whose lock bytes are not known.
- A page that was not read is known once a reader has written it.
- "What a reader writes" and "The copy" below hold for pages and counters as for blocks; the queue is 16 long, and if it is full the
  refusal is `5`. A mirror (`spec/ntag.md`) that a reader switches on has no effect.

## Mifare Classic

For a card in memory with at least one key that opens a sector for reading, `card_mfc.c` answers after the selection. The cipher, Crypto1, is calculated
in `crypto1.c`. A reader may write: the card in memory changes. Rules: data sheet MF1S50yyX/V1 (NXP), sections 8.7 and 9 to 12.

| command | answer |
|---|---|
| login `60` (key A), `61` (key B), in clear or inside a session | the card's number, 4 bytes; after the reader's right {nr}{ar} the last 4 bytes, and a session with the block's sector. A wrong {ar}, or a key that is not known: none |
| READ `30` | the block, if it is in the session's sector, known, and the access bits allow it to the key of the login; else refused |
| WRITE `A0`, then 16 bytes with CRC | `A` after each, the 4 bits encrypted. Refused, at the command, if the block is not in the session's sector, is block 0, or the access bits do not allow it to the key of the login. A wrong CRC of the data: `5`, nothing stored. Data of another length: none |
| INCREMENT `C1`, DECREMENT `C0`, RESTORE `C2`, then 4 bytes with CRC | `A` to the command; to the operand nothing if it is right. The result, value and address byte, goes into the transfer buffer only |
| TRANSFER `B0` | `A`: the transfer buffer goes into a block of the sector, in the value format, with the address byte of the block it came from |
| HLTA `50 00` | none, halted |
| anything else, and every command but a login or HLTA before the first login | none |

- A refusal is the 4 bits `4`, encrypted. After it, after a failed login and after an unknown command the card is idle, or halted if a
  WUPA woke it from there. What a card answers to a READ before the first login the data sheet does not say; this one is silent.
- Access bits: data blocks can be read by either key with `000`, `010`, `100`, `001` and `110` (C1 C2 C3), by key B only with `011` and `101`, never with `111`.
  Access bits that contradict themselves or are not known: every READ of the sector is refused.
- Writing data blocks: `000` either key, `011`, `100` and `110` key B, else never. A trailer: key A and key B with `000` and `001` by key A, with `011` and
  `100` by key B; the access bits with `001` by key A, with `011` and `101` by key B. Where only a part may be written, the rest stays.
- Value commands: INCREMENT with `000` by either key, `110` by key B; DECREMENT, RESTORE and TRANSFER with `000`, `110` and `001` by either
  key. Never on block 0 or a trailer. Refused too: a block that is not in the value format or not known, a result beyond 32 bits with sign
  (the operand has a sign as well), TRANSFER with nothing in the buffer.
- The transfer buffer outlives READ, WRITE and a TRANSFER, so that one result can go into several blocks. It is empty after a login, a
  selection, a halt or a refusal; about the login the data sheet says nothing.
- With something in the transfer buffer a refusal is `0` and a wrong CRC `1`, without `4` and `5` (data sheet, table 10).
- New keys and access bits count from the next login on. Access bits that contradict themselves are stored and close the sector.
- A trailer shows key A as `00`, key B as `00` unless it is readable (`000`, `010`, `001`). Bytes of it that are not known are `00` too.
- A readable key B still logs in, but the session reads nothing, as on a genuine card; a login out of it works. A card of which only such keys
  are known is answered up to the selection only.
- The card's number is one of the 65,535 of a genuine card's 16-bit generator: a new one for every login, a fixed step behind the last; the first one is
  taken from the time.
- **Silence does not end the session**, as with an Ultralight; REQA and WUPA are taken in it too.
- An encrypted answer carries encrypted parity bits, so it goes out with `1D` bit 4 set, 9 bits a byte packed one after the other, `0D` = the
  bits of the last byte. For receiving `1D` is `00`: the chip finds parity errors in every encrypted frame but delivers it whole.
- After a login up to 23 bytes of key stream (command and answer) are made ahead, a byte a tick, while the chip sends or waits. A
  byte takes about 6 us of the processor. What is still missing when the frame comes is made then. What is not used stays for the next frame.
  Behind an answer of 4 bits, or an operand that gets none, the next frame is encrypted from the middle of a byte on.
- 4 bytes of an answer are in the FIFO at Transmit, the rest follows at once.
- On the unit: 41 to 46 us from the frame seen to Transmit in the selection, up to 146 us after it.

### What a reader writes

The same for Mifare Classic, Ultralight, NTAG and FeliCa.

- The interrupt never touches the card in memory while the main loop may be looking at it. It puts a written block into a queue of 8 and answers
  READs, WRITEs and logins from there first. The main loop takes the blocks into the card once a round, whole, and with them the keys of a
  trailer (`cm_settle()`); so nothing in the main loop, no page, command or file, meets half a block.
- While the main loop is in LVGL or in the SPI flash for a save, both of which use copies of their own, the interrupt does it instead
  (`cm_card_aside()`). So the queue is not needed for long. If it is full with 8 other blocks, the data are refused.
- At the end the interrupt goes off first, then the rest of the queue goes into the card. `load` ends the simulation before it reads the file, and
  nothing else replaces the card while it runs, so no block gets into another card.
- After it the card in memory counts as changed (`changed yes`): replacing it asks first. A WRITE that repeats what the block holds is answered
  and counted, but changes nothing.
- **An old card stays old.** Some readers write a new code at every visit. Once the simulated card has taken one, the original card holds
  the old code and may be refused, and so may a file saved before. Until it is saved, the new code is in the card in memory only: if the
  unit loses its power then, it is gone.

### The copy

What a reader wrote is saved by itself (`sim_save.c`), never into the card's own file but into a copy beside it: `backup.nfc` gives
`backup sim.nfc`. Names and rules: `SAVE.md`, "The copy of SIMULATE".

- When: something changed and nothing more was written for 1 s; and at every end: stop, page left, 5 minutes, switching off, restart, before
  another card is loaded. Switching off and `load` wait for it, at most 15 s. An update that arrives ends the simulation; then it is saved
  once the update is there, a format once the drive is new.
- The simulation goes on meanwhile. The card being saved is a copy in the work area; what is written during the save is saved in the next one.
- Then the card in memory belongs to the copy, `changed no`.
- It fails (drive full, the PC is using the drive, no drive): the card stays changed, "Not saved:" says why, and it is tried again every 5 s,
  after the end 12 times at most. A card edited after the end is not saved by itself any more.
- With the drive on a PC each save hides the drive there for a moment, as every save does.

## FeliCa

`spec/felica.md`, sections 3 to 5, at 212 kbit/s only. Done in software, not by the chip's AutoColl, which would force an IDm beginning with `01 FE`.
`card_fel.c` makes the answers. PMm, up to four systems and their IDms, Lite-S or not and what MC says are copied at the start; services and blocks
are looked up in the card in memory.

| command | answer |
|---|---|
| Polling `00` | IDm and PMm, if the system code asked for fits; `FF` in either byte fits any, and the first system that fits answers with its own IDm. Request code `01` adds the system code, `02` adds `00 01` (212 kbit/s only) |
| Read Without Encryption `06` | the blocks, in the order asked for, or a refusal ("Reading blocks" below) |
| Write Without Encryption `08` | status flags `00 00`, or a refusal ("Writing blocks" below) |
| Request Service `02` | per node `00 00` if the system has it, `FF FF` if not. Not on Lite-S |
| Request Response `04` | mode 0, to one of the card's own IDms; not on Lite-S |
| Request System Code `0C` | the codes, the same way; not on Lite-S |
| anything else | none; counted, and the last one's code kept |

- All but Polling carry an IDm, and it chooses the system. To another card's IDm, and to a command that is too short, there is no answer. Bytes behind the
  end of any command are ignored. Real cards do the same.
- A Lite-S has the system `88B4`, and `12FC` too (NDEF, what phones ask for) if its MC is known and says so. `FFFF` gets `88B4`. A Standard card whose systems were not
  read answers a Polling for `FFFF` only, without a code. A system whose IDm was not read gets the card's IDm with the system's number in
  the upper half of the first byte.
- Request Service: **the key versions are not known**, READ does not keep them. So every node that is there has `0000`: the services found, open or locked, area
  `0000` and the system, `FFFF`. A real card gives numbers: a Standard card had `0003` for every node of two of its systems, `0000` in the
  third. Other areas are not known and get `FF FF`. At most 26 nodes, more do not fit the FIFO; none, or fewer codes than their number says: no answer.
- Set up as above, then `12` and `13` = `92`: FeliCa framing, the chip's CRC both ways. The first byte in the FIFO is LEN. A frame with a wrong LEN
  or CRC, a protocol error or too long is dropped and counted (`bad`); CollErr, always set at 212, is ignored.
- A Polling is always answered in the first time slot, which is there for any number of slots: 2.417 to 3.625 ms after the
  command, and the answer takes up to 1.13 ms. The answer waits in the FIFO; Transmit is written by the first tick 2.39 ms after the frame
  was seen; with the chip's own delay the answer begins 2.44 to 2.47 ms after the command's end. The others go out 0.3 ms after it, refusals too.
- Answers over 20 bytes, up to 253: 20 before Transmit, then 8 more at a tick whenever 40 or fewer are left in the FIFO, as for "Ultralight and NTAG". A byte
  takes 38 us on air, so a tick may be 1.5 ms late, the first 1 ms. LEN is right from the start, the chip adds the CRC. If the FIFO did run empty, the
  answer is broken off and counted (`unsent`).
- If the card in memory changes during an answer (up to a main-loop round before the simulation stops), it ends at the first block that is gone; LEN and
  CRC then do not fit, and a reader drops it.
- On the PC's model (as above) the longest command, 63 bytes with 11 services and 15 blocks: 212 us for the tick that takes it, so the 0.3 ms
  hold for every command, also for the longest write.
- Nothing is received while an answer is due.
- Receiver settings for a reader's frames (`18`, `19`, `1C`, `26`): `cm_fel_rx` in `cardmode.c`. `felica listen` (`READ.md`) tries others.

### Reading blocks

- Standard card: 1 to 16 services of the system, 1 to 15 blocks, any of them again, elements of 2 and 3 bytes mixed. A service is looked for in the
  system of the IDm only.
- Lite-S: service `0009` or `000B`, 1 to 4 blocks. `000B` reads every block that is known, `0009` those that MC makes RW; if MC is not
  known, as from the factory. RC and CK read as `00`, as on the card, also if a file holds something else.
- **Nothing is made up:** a block of which any byte is not known is refused.

A refusal has the two status flags and no data. The two counts are checked first, then the length, then **the block list entry by entry**; the first entry
with a fault is told, with the first cause in this order. Flag 1 is a bit for that entry: `01`, `02`, `04` to `80`, and `01` again for the ninth.

| cause | flags |
|---|---|
| number of services: 0, over 16; Lite-S: not 1 | `FF A1` |
| number of blocks: 0, over 15; Lite-S: over 4 | `FF A2` |
| access mode other than 0 | entry, `A7` |
| index beyond the list of services | entry, `A3` |
| the service it uses is not in the system, or was not found by READ | entry, `A6` |
| the service needs a key, or its code is an area's (attribute `00`), there or not | entry, `A5` |
| the block is beyond the service, or not known; Lite-S: no such block, one that is not RW by `0009` | entry, `A8` |
| Lite-S: MAC behind a block that is not MAC | entry, `A8` |
| Lite-S: MAC_A with MAC in front of it | entry, `B0` |
| Lite-S: S_PAD or REG that MC lets be read after authentication only | entry, `B1` |
| Lite-S: MAC_A, since no RC can have been written | entry, `B2` |

- All of this is how a real Standard card and a real Lite-S answer (`spec/felica.md`, sections 3 and 4), but for the key versions above and MAC
  behind other blocks: a card calculates it from its card key, which is not known here. MAC alone, or behind MAC only, is `00` on the card too.
- A service in the list that no entry uses is not checked: it may need a key or not be there.
- A Standard card answers `FF A2` also to a command that ends with the number of blocks, 0; a Lite-S only from one element on.
- A service of which READ did not get all blocks (`cut`, `error` in `SAVE.md`) seems to end where they end.
- A Lite-S answers to the service number 0 only, whatever SER_C holds.

### Writing blocks

By Write Without Encryption `08`: services as for reading, the block list, 16 bytes a block. Its answer has the two status flags only. "What a reader writes" and "The
copy" above hold for it; the queue has 16 places.

- **Length:** a command is at most 63 bytes, so 2 blocks fit, no more. A longer frame is dropped and counted (`bad`), without an answer.
- All blocks of a command are taken or none. The same block twice: the last one stays.
- **Standard card:** services with the attribute `09` (random, read/write, no key).
- **`xx09` and `xx0B` of one system show the same blocks** (a conclusion, `spec/felica.md`, "Service code"). The card in memory and the file have the blocks of each of the two; a write changes both,
  and `changed` counts it once.
- **Cyclic (`0D`) and purse (`11`, `13`, `15`) services refuse every write.** How a card moves its blocks and values is not described in a document at hand, and
  nothing is guessed. Read only services (`0B`, `0F`, `17`) and those with a key refuse it too.
- A block that is not known may be written; it is known then.
- **Lite-S:** service `0009`, one block. It needs MC; if that is not known, only RC is taken.

| Lite-S block | written |
|---|---|
| S_PAD0 to 13 | as sent, where MC allows it without authentication and without MAC |
| REG | the same; bytes 0 to 3 and 4 to 7, little endian, may not become larger. Refused if it is not known |
| ID | bytes 8 to 15, while MC byte 2 is `FF`. Bytes 0 to 7 are answered as done but stay; a real card shows the new ones until it loses the field |
| RC | answered as done, not kept: it reads as `00` anyway |
| MC, CK, CKV, SER_C, STATE | refused. A real card takes them: they lock it, are keys or change what it answers to |
| two blocks, the second MAC_A | refused: the MAC needs the card key |
| WCNT | by the card itself: one more at each write but RC, also if the data are the same. Up to `FFFFFF`, once MC byte 2 is not `FF` up to `FFFE00`. Not among `changed`; not counted if it is not known |

Refusals as for reading: the counts, the length, then entry by entry with its bit in flag 1, services that no entry uses not checked. The data are
the bytes directly behind the list, what follows them is ignored. That a card does the same for a write is a conclusion from its reads.

| cause | flags |
|---|---|
| number of services; of blocks (Lite-S: more than 2); access mode; index | as for reading |
| a service that the system does not have; Lite-S: any but `0009` | entry, `A6` |
| a service with a key, or with another attribute than `09`; an area | entry, `A5` |
| a block beyond the service; Lite-S: no such block, read only, needs MAC, or refused above | entry, `A8` |
| Lite-S: REG would grow | entry, `A9` |
| Lite-S: needs authentication | entry, `B1` |
| Lite-S: MAC_A as the second block | `02 B2` |
| no place in the queue | `FF 70` |

- Not a refusal: `FF 71`, a warning. The data are written, but WCNT was beyond `002710` before it, on a Lite-S whose MC byte 2 is not `FF`.
- For a Standard card `A5` for the read only, cyclic and purse services is a choice; `FF 70` is the code for a memory error, since none says "again later".
- A reader gets the newest data, also while they wait in the queue, and each block of an answer is whole: old or new.

## FDX-B in memory

- A card kind of its own: country 0 to 999, number 0 to 274877906943, animal bit. CRC and frame are calculated when sending.
- Read (`READ.md`), from a file (`SAVE.md`) or from `edit` "New card".
- EDIT: country, number, animal yes or no.

## Commands

| command | does |
|---|---|
| `simulate` | state (`idle`, `sending`, `ended`, `no reader`, `no card mode`), card, carrier, polarity, frames sent, late edges, seconds, `rate` (frames a second), `loop` (longest main-loop round, ms). NSC, ISO 14443-A and FeliCa add `chip` (`unknown`, `no card mode`, `card mode`) and `unsent`; ISO 14443-A also `heard` (frames received), `selects` and `react` (longest time from a frame seen to Transmit, us), and where pages or sectors are served `reads` (READ and FAST_READ answered) and `refused` (refusals sent). Where a reader may write, also `writes` (WRITE, TRANSFER, COMPAT_WRITE, INCR_CNT and Write Without Encryption taken), `changed` (different blocks, or pages and counters, changed), `saved` (the file they are in, or `-`) and `not saved:` with the reason after a failure. A Mifare Classic adds `logins`, `wrong` (logins that failed) and `slow` (as `react`, for the frames after the selection). `card iso14443a <UID>` for such a card; `frames` counts answers, by NSC frames sent. FeliCa: `card felica <IDm>`, `heard`, `polls` (Pollings answered), `answers` (all), `other <n> last <code>` (commands not simulated; `-`: none), `bad` (frames dropped), `react`, with a Polling's wait in it, `reads` (Read Without Encryption answered with blocks) and `refused` (reads and writes answered with an error) |
| `simulate start [kHz] [inverted]` | opens the page and starts; the levels turned over with `inverted`, for finding out which one readers want. FDX-B takes 134 only, HID, SID and GID 125 only, NSC, ISO 14443-A and FeliCa none |
| `simulate stop` | |
| `edit new fdxb`, `edit country <n>`, `edit number <n>`, `edit animal yes`, `edit animal no` | |

## Tests on the PC

- The distances of the test values in `spec/lf_imitate.md` and `spec/lf_formats.md`, one by one. For 1000 random numbers each: frame made,
  then decoded by the app's own readers of EM4100, HID and FDX-B.
- Two frames in a row: the join is right, the polarity of an EM4100 stays.
- All six carriers and all periods per bit; the ones that are too fast are refused.
- After stop, BACK, leaving the page, 5 minutes and every error: PB4 low, timer off, switches low.
- NSC: the distances of `spec/nsck.md` section 6; PC9's changes on the timer model, decoded by the app's NSC decoder; an NSC
  read afterwards.
- No start without OK, SIMULATE on the page, or a command.
- Card mode (`tests/app/hf/cardmode_test.c`, a chip model in `tests/app/fakes/fake_cm.c`): found on an FM17550-like model and not on
  an FM17580-like one, by `readers`, the page and a start, never beside another radio job. The ISO 14443-A side alone: 4, 7 and 10-byte
  UIDs, cascade, SAK CRCs, partial NVB, HLTA and WUPA, commands after the selection. With a reader that answers each answer:
  thousands of selects, every answer within 80 us of the frame's end, a select out of turn, a reader that goes away. NSC: the bursts'
  bytes and registers, the gap between them, a Transmit that does not end. 5 minutes, stop, off, restart, format, a card change.
- Ultralight and NTAG (`tests/app/hf/card_nt_test.c`): `card_nt.c` alone, for every type each READ and FAST_READ against the rules above, all
  places of AUTH0, unread pages, passwords, counters, refusals, random cards and frames. Through the chip model: a reader dumps NTAG213, 215 and 216 by
  READ, by FAST_READ of 15 pages and of all at once, with ticks 200 us late; 2 s of silence, field off and on, halt, a FIFO that
  ran empty, a Transmit that hangs, a change of the card. The card in memory is the same byte for byte afterwards. Writing: every page of every type with
  each lock bit alone, any lock bytes written onto any others, against tables of the test's own; every AUTH0 with PROT, CFGLCK and password; the
  ends of the counters, COMPAT_WRITE with every length, a full queue; each time the whole card compared. 1000 visits that write a code
  behind a password, and 1000 that count, visits during a save, each found in the copy.
- Mifare Classic (`tests/app/hf/card_mfc_test.c`): the cipher against its definition bit by bit. `card_mfc.c` alone, with a reader that checks every parity
  bit: every block of every size by both keys, all access conditions, readable key B, nested logins, wrong and unknown keys, every
  command code, unknown bytes, random cards and frames. Writing: every pair of access conditions with both keys against a table of the test's own, the whole card compared;
  READ, WRITE, READ and login in one session, wrong CRC and length, a full queue, a card half written by the main loop. Through the chip model: a 1K and a 4K
  read whole, with ticks 200 us late too, 2 s of silence, REQA in a session, halt, a Transmit that hangs; 1000 visits that read a code, write the next and
  read it back, visits during a save, stop and another card between command and data. Value blocks: the access conditions in the same
  way, every order of commands in one session, each bit of the format, the ends of 32 bits; as counters, 1000 visits each: down, up, with a backup block,
  a reader that leaves before the TRANSFER, all with visits during the save and the value in the file compared each time. The copy: 1000 visits, each found in the file, half of them during a save, with no
  answer later than else and no space lost; every end of a run, load, format, full drive, a PC that writes.
- FeliCa (`tests/app/hf/card_fel_test.c`): `card_fel.c` alone, for every system code, request code, command code and length, random cards and packets.
  130 commands that a real Standard card and a real Lite-S were asked, against their answers.
  Reading against a second set of the rules in the test: every service code in every system, all counts, lengths and first bytes of an element, every block of a Lite-S by
  both services for each bit of MC, blocks known in part, random cards and packets; the card changed at every byte of an answer. A Standard
  card with 2 and 3 systems and 24 and 160 services and a Lite-S are read by the app's READ from the card side and come back the same; the same commands then go through
  the chip model. There also 1 to 15 blocks, the longest commands, thousands of rounds of Polling and reading with ticks 200 us late, a FIFO that
  ran empty, another card in the middle of an answer. Through the chip model: a Polling every 5 ms for thousands of rounds, each answer within the first time
  slot, also across the counter's wrap; with ticks 200 us late it still begins in the slot but ends up to 0.17 ms after it. Wrong CRC and LEN, a Transmit that hangs, stop, 5
  minutes, a card change; `felica listen`.
  Writing, against a second set of the rules, the whole card compared each time: every service, block, length and first byte of an element, each block of a Lite-S for every
  bit of MC, the ends of REG and WCNT, a full queue, random cards and packets, the file made and read back. The main loop taking a block at every byte of an answer, and stopped in the middle of it. By
  the app's own WRITE of a Lite-S. Through the chip model: 1500 visits each to an overlapping pair and to a Lite-S that write a code and read it back, a third during a save,
  each found in the copy, the original as it was; 2000 writes as fast as a reader can, with a queue that is full; another card in memory before the block was taken.
- `rf_hw.c` itself on registers in memory (`tests/app/simhw/`): switches per carrier, the timer's setting, every edge with a
  late interrupt, a missed edge, the end state; the 20 us tick of card mode, a late tick, its end.

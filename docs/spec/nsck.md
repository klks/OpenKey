# NSC cards and NSCK blanks

Written by the reference session. How to read an NSC card, and how to detect, write and check an NSCK blank.

How sure a fact is:

| mark | meaning |
|---|---|
| **S** | public standard, or arithmetic from one |
| **P** | public: Proxmark3 (Iceman fork), `doc/magic_cards_notes.md`, section "NSCK-II" |
| **V** | only seen in the reference firmware, never confirmed with a card |
| **PV** | seen in the reference firmware, and it agrees with the public trace in 5.1 |
| **U** | measured with this board on sample blanks and a card (section 9 only) |
| **?** | guess or uncertain; the text says why |

Nothing here was measured on a card or a unit by the author. Section 7 lists which values come only
from the vendor's program, section 8 what is not yet confirmed.

All numbers with `0x` or in byte lists are hexadecimal. Bytes are written in the order they are sent.

## 1. The two kinds of card

**NSC card** (shown by the vendor as "NSC/BS-CPU"): a 13.56 MHz card that only holds a 5-byte ID. It
has no commands and no anticollision. As long as it is in the field it repeats one 8-byte frame (V).

**NSCK blank**: a card that starts as an ISO 14443-A card and becomes an NSC card when written.

| property of the blank | value | sure |
|---|---|---|
| ATQA | `0x0044` (bytes `44 00`) | PV |
| SAK, after the last cascade level | `0x20` | PV |
| UID | 7 bytes, two cascade levels | PV |
| ATS | `05 72 F7 60 02` on the one card in the public notes | P |
| UID of that card | `1D 94 CE 25 84 00 00`: not an NXP number, ends in two zero bytes | P |

What the ATS says (S): frames up to 32 bytes to the card, 212, 424 and 848 kbit/s offered, frame
waiting time code 6 = 19.3 ms, no extra guard time, CID supported.

**ATQA and SAK do not identify an NSCK.** Other cards with a 7-byte UID and ISO 14443-4 can answer the
same. The reference firmware checks only ATQA, SAK, and that the first ATS byte equals the ATS length (V). Comparing the
whole ATS as well would be safer, once it is known that the sample blanks all send the same one (?).

After writing, the card no longer answers REQA, and sends its NSC frame instead. That it stops
answering is how the reference firmware recognises success (V); that it then reads as an NSC card is the purpose of the
product, but was not observed by the author.

## 2. The NSC frame

### 2.1 Content

| byte | content | sure |
|---|---|---|
| 0 | `5A`, fixed | PV |
| 1 | `69`, fixed | PV |
| 2 to 6 | the ID, 5 bytes, in order | PV |
| 7 | CRC-8 over bytes 0 to 6, so the two fixed bytes are included | PV |

CRC-8 (PV):

| parameter | value |
|---|---|
| polynomial | x^8 + x^7 + x^6 + x^4 + x^2 + 1 = `0xD5` |
| start value | `0x00` |
| bit order | reflected, input and output (least significant bit first; `0xAB` in that form) |
| final XOR | none |
| check value for the ASCII text `123456789` | `0x7C` |

There is no length, no address and no parity.

**ID and printed number.** Not known for real cards. The reference firmware treats byte 2 as the most significant byte and
can show the ID in three ways (V):

- hexadecimal, bytes 2 to 6 in order;
- the last three bytes (4 to 6) as a decimal number with 8 digits;
- the last four bytes (3 to 6) as a decimal number with 10 digits.

### 2.2 On air, card to reader

| property | value | sure |
|---|---|---|
| bit rate | 13.56 MHz / 64 = 211.875 kbit/s, 4.720 µs per bit | V |
| coding | Manchester, no subcarrier | V |
| bit order | most significant bit of byte 0 first | V |
| repeat | without end, no gap, no start mark: bit 0 follows directly after bit 63 | V |
| one frame | 302.1 µs | S |

The bit rate and coding are those of NFC-F at 212 kbit/s, but not its frame: no `00` preamble, no
sync bytes, no length (S).

Every bit has a change of level in its middle. Between two equal bits there is one more at the bit
border. So only two distances between level changes exist:

| from the middle of one bit to the middle of the next | distances |
|---|---|
| the two bits differ | one long, 4.720 µs |
| the two bits are equal | two short, 2.360 µs each |

If a frame has L places where a bit differs from the next one (bit 63 counted against bit 0), it
gives L long and 2 × (64 − L) short distances. Which level means 1 is not known, and need not be:
decode with one assumption, and if no valid frame appears, invert all bits.

Finding the frame: any 64 bits in a row contain it, rotated. It is valid when at some rotation it
starts with `5A 69` and the CRC fits. A random 64-bit pattern passes in about 1 of 130,000 cases
(both polarities, all rotations; S), so ask for two equal reads in a row (?).

## 3. Reading with this board

The reader chip is not used as a decoder. It makes the field and passes its received signal to a pin,
and the MCU times the edges (V).

- Reader chip 1: chip select PB10, reset PB2. Signal: PA8, TIM1 channel 1, see `board.md`.
- Timer at 84 MHz: short = 198, long = 396 counts. The reference firmware separates them at 300 counts (3.57 µs); the
  middle is 297. It treats more than 588 counts (7.0 µs) as "no signal".
- Both edges must be captured. The reference firmware uses an input filter of about 190 ns.
- 256 distances always contain at least 128 bits, so two whole frames.
- Edges come every 2.4 µs. An interrupt per edge leaves about 200 CPU cycles; DMA is safer (?). If the
  counter is reset by software at each edge, the time until the reset is missing from every value
  and must be added.
- Field on, then 20 ms before the first try (V). The reference firmware tries up to 250 times, about 1 ms each.

Reader chip register values for receiving (V; register numbers as for MFRC522 / FM17580). Only the
readings of the first two columns are certain; the meanings are from memory of the MFRC522 and PN512
data sheets.

| register | value | meaning |
|---|---|---|
| `0x01` Command | `0x08` after setup | receive |
| `0x0C` Control | `0x10` | |
| `0x12` TxMode | `0x00` | 106 kbit/s, no CRC |
| `0x13` RxMode | `0x16` | 212 kbit/s, receive continuously, NFC-F framing |
| `0x14` TxControl | `0x83` | both antenna drivers on |
| `0x15` TxASK | `0x40` | 100 % ASK |
| `0x16` TxSel | `0x1A` | output pin carries a receiver signal; on PN512 this is the demodulator comparator (?) |
| `0x18` RxThreshold | `0x84` | |
| `0x19` Demod | `0x41` | |
| `0x26` RFCfg | `0x79` | highest gain |
| `0x27` GsN | `0xF4` | |
| `0x28` CWGsP | `0x3F` | |
| `0x38` AnalogTest | `0xCD` | |

`0x16` is what puts the signal on the pin. Without it PA8 stays silent.

NSC cards do not answer REQA, so they can be searched before or after ISO 14443-A and B.

A sample original card (ID `58 00 85 66 DB`) with this board (U):

- It sends the same frame on every listen, after short and long rests, heard within the first tries.
- REQA is unanswered or looks like a collision, at 2 to 500 ms of field: no ISO side. Its signal can pass for several cards.
- So DETECT listens a second time before it reports several cards.
- Each wake-up sent alone (a probe tool): WUPA, REQA, `40`/`43` and `20`/`23` unanswered after 5 ms; after 20 ms only stray 5–6 bit fragments,
  mostly flagged as collisions. No hidden ISO or magic side, so no pages to read.

## 4. Detecting, writing and checking a blank

### 4.1 Before writing

After select, ATQA must be `44 00` (0x0044) and SAK `20`; only then RATS, the frame and the two `54` commands (V). This is the reference firmware's blank gate.

The card must be selected and must have answered RATS (PV). RATS is `E0 50` (frame size code 5 = 64
bytes, CID 0) (V). ISO 14443-A at 106 kbit/s, normal parity.

The 7-byte UID read during the selection is needed for the scramble. Keep it: after writing it cannot
be read any more.

### 4.2 The two write commands

| command | bytes | sure |
|---|---|---|
| first half | `54 03` + scrambled bytes 0 to 3 + CRC_A | PV |
| second half | `54 04` + scrambled bytes 4 to 7 + CRC_A | PV |
| answer to each | `A2` + CRC_A, a full byte, not a 4-bit acknowledge | PV |

CRC_A is the CRC of ISO 14443-A: 2 bytes, low byte first (S). The commands go out as they are, without
the block header of ISO 14443-4 (PV).

| timing | value | sure |
|---|---|---|
| field on, before the first REQA | 7 ms | V |
| wait for an answer | the reference firmware gives up after about 7.6 ms (calculated from its timer settings) | V |
| the same, from the ATS | the card may take 19.3 ms; use at least that | S |
| pause after each `A2` | 10 ms | V |

Other values of the second byte are unknown; do not try them on a card that is needed. `03` and `04`
look like page numbers of 4 bytes each (?).

### 4.3 Checking

1. Both commands were acknowledged.
2. Field off for 100 ms, on again, at least 15 ms later REQA: the card must **not** answer (V).
3. Read it as an NSC card (section 3) and compare the ID. The reference firmware does not do this (V). It should be done,
   because step 2 alone also passes when the card was taken away.
4. Before field off, `51 03` (9.1) reads pages 3 and 4 back: it shows that the bytes are stored, not that the card sends them (U).

### 4.4 Interruption and repeating

| question | what is known |
|---|---|
| Can a finished card be written again? | Unknown. It no longer answers REQA, and the reference firmware has no way to bring it back (V). Treat a blank as usable **once**. |
| An NSCK-III written again | One blank written three times (other ID, then the first again): each time `03 A2, 04 A2`, pages 3 and 4 read back as the new frame, and it still answered REQA and RATS (U). Afterwards it still sent no NSC frame: each listen one 64-bit word over and over, another in each listen, and DETECT saw a CPU card (U). Whether a reader hears the new frame is not known. |
| First half written, second not | Unknown. Whether the card changes after the second command, or at the next field start, is not visible in the reference firmware. |
| What to do then | Do not switch the field off at once. If the card still answers, send both halves again with the same UID and ID (?). |
| Wrong scramble | Unknown whether the card checks anything. It may accept the bytes and send a wrong frame for good (?). Check the calculation with section 6 on a PC first. |

## 5. The scramble

**The method and all constants in 5.2 come only from the vendor's program.** They agree with the
public trace.

### 5.1 Names

- F0 to F7: the NSC frame of 2.1.
- U0 to U6: the UID in the order it is read, without cascade tag and check bytes.
- B = `88` ⊕ U0 ⊕ U1 ⊕ U2. This is the first check byte of the selection (S).
- S0 to S7: the scrambled bytes. S0 to S3 go into the first command, S4 to S7 into the second.
- ⊕ is XOR. x' is x with its upper and lower four bits exchanged: `3C`' = `C3`.

### 5.2 Relations

Each scrambled byte depends on one frame byte, one UID byte and one constant.

| to write | to undo |
|---|---|
| S0 = (F0 ⊕ B ⊕ `3D`)' | F0 = S0' ⊕ B ⊕ `3D` |
| S1 = (F1 ⊕ U4 ⊕ `26`)' | F1 = S1' ⊕ U4 ⊕ `26` |
| S2 = F2 ⊕ U5 ⊕ `87` | F2 = S2 ⊕ U5 ⊕ `87` |
| S3 = F3 ⊕ U3 ⊕ `E4` | F3 = S3 ⊕ U3 ⊕ `E4` |
| S4 = (F4 ⊕ U2 ⊕ `BB`)' | F4 = S4' ⊕ U2 ⊕ `BB` |
| S5 = F5 ⊕ U6 ⊕ `AA` | F5 = S5 ⊕ U6 ⊕ `AA` |
| S6 = (F6 ⊕ U0 ⊕ `55`)' | F6 = S6' ⊕ U0 ⊕ `55` |
| S7 = F7 ⊕ U1 ⊕ `F0` | F7 = S7 ⊕ U1 ⊕ `F0` |

There is no secret key: whoever knows the UID can go both ways.

The relations are complete and exact (V): the reference firmware treats the UID as the 8 bytes of Ultralight pages 0 and 1, U0 U1 U2 B U3 U4 U5 U6. The reference
session recalculated case 2 of section 6 from the reference firmware's mapping and got the same commands.

## 6. Test values

Case 1 is the public trace; its source does not print the CRC_A bytes or the frame, these are
calculated. The other cases are made up and calculated from the relations above, so they test a
program against this text, not against a card.

| case | UID | ID | frame F0 to F7 |
|---|---|---|---|
| 1, public | `1D 94 CE 25 84 00 00` | `58 00 00 00 00` | `5A 69 58 00 00 00 00 B9` |
| 2 | `04 11 22 33 44 55 66` | `12 34 56 78 90` | `5A 69 12 34 56 78 90 CD` |
| 3 | `04 99 A1 B2 C3 D4 E5` | `00 A5 F0 0F C3` | `5A 69 00 A5 F0 0F C3 60` |
| 4 | `04 7F 00 FF 10 EF 80` | `FF FF FF FF FF` | `5A 69 FF FF FF FF FF 2B` |
| 5 | `04 00 00 00 00 00 00` | `00 00 00 00 00` | `5A 69 00 00 00 00 00 3A` |

Commands with CRC_A:

| case | first | second |
|---|---|---|
| 1 | `54 03 8A BC DF C1 E5 AF` | `54 04 57 AA 84 DD 30 52` |
| 2 | `54 03 8D B0 C0 E3 2E 49` | `54 04 FC B4 1C 2C 0D 94` |
| 3 | `54 03 3D C8 53 F3 1C 4D` | `54 04 AE 40 29 09 8D 29` |
| 4 | `54 03 49 F5 97 E4 90 D5` | `54 04 44 D5 EA A4 40 6F` |
| 5 | `54 03 BE F4 87 E4 D7 3A` | `54 04 BB AA 15 CA 35 15` |

Other CRC_A values: `E0 50 BC A5`, `A2 E6 D7`.

Reading, distances in one frame:

| case | long | short |
|---|---|---|
| 1 | 22 | 84 |
| 2 | 38 | 52 |
| 3 | 26 | 76 |
| 4 | 18 | 92 |
| 5 | 16 | 96 |

Case 1 in full, one group per frame byte, from the middle of bit 63 of the frame before. L = long,
s = short:

`LLLLssLLL ssLssLLLssL LLLLssLssss ssssssssssssssss ssssssssssssssss ssssssssssssssss ssssssssssssssss LLLssssLssL`

A decoder must find the ID from this row at any starting point, in both polarities.

## 6.1 Imitating NSC (V)

From the reference session, read in the reference firmware's code. **Never measured**: section 3 of `abilities.md`.

1. **Gate:** a stored record of type `4169` with a 5-byte ID; started only right after reading or typing an NSC card (V).
2. **Frame:** `5A 69` ID0–ID4 CRC-8, as 2.1 (V).
3. **Wave on PC9** = TIM3 channel 4, output compare in toggle mode, preload off. Timer clock 42 MHz (APB1 timer clock 84 MHz, prescaler 1),
   ARR `FFFF`. Quantum q = 99 ticks = 2.357 µs; bit cell 2q = 4.714 µs = 212.1 kbit/s, fc/64 within 0.12 % (V, S).
   - Manchester, 64 bits, highest bit first. A bit equal to the one before gives two intervals of q; a different bit makes the interval before one
     q longer and adds one q (V).
   - After bit 63, if it differs from bit 0, the last interval is dropped and q is added to the first, so the table loops without a seam. 65 to 128
     intervals per frame (V).
4. **Start:** build the table; repeat counter 8, index 0. Reader chip: soft reset, then TxMode `12` (212 kBd, no CRC), RxMode `00`, WaterLevel
   32, RxThreshold `85`, Demod `61`, register `1C` = `92`, `23` = `2F`, `25` = `87`, RFCfg `59`, ComIEn `AA`, DivIEn `80`; the 8-byte frame 8
   times = 64 bytes into the FIFO, command Transmit (`04`). Set the "NSC imitation" flag; force PC9 active; toggle mode, CCR4 = 10, CC4 interrupt
   on, start (V).
5. **Each compare interrupt:** CCR4 += table[index], index + 1. At the end of the table: repeat `FF` → from the start again; repeat > 0 →
   index 0, repeat − 1; repeat 0 with the flag set → stop the timer, load the same 64 bytes into the FIFO again, Transmit again, repeat 8, index 0,
   restart (V). So the table plays 9 times per FIFO load against 8 frames in the FIFO; probably an off-by-one of the maker's (S).
6. **Stop:** PC9 forced inactive, timer stopped, flag cleared, reader chip powered down (V).
7. **What the reader sees: ?** PC9 as the load switch gives the timing above. The chip's path: the reference firmware never turns its TX drivers on in this setting
   (TxControl not written after the soft reset), so on an MFRC522-like chip the FIFO probably sends nothing (S).
8. **Measured (U):** a stock X6 imitating NSC `58008566DB` on the X100's back: the X100 heard the frame in 2 of 3 listens and DETECT
   found the NSC card. The X100 (FM17580, `card_mode.md` 8) imitating the same card as 6.1, normal and inverted: the X6 read nothing.
   The X100's back antenna was not connected then (reported), so this does not tell whether it sends. With it connected, a
   Proxmark5 on the X100's back sees the field load drop by about 0.95 V of 39 V while it runs; its raw HF capture shows nothing usable.
   Whether a reader hears the X100's imitation is not known (?).
9. **With an FM17550 in U5 (U):** the method of 6.1 is still not heard by a stock X6, normal or inverted. Heard by it (READ shows NSC
   `58008566DB`): the chip set up for card mode (`card_mode.md` section 3), then `26` = `55`, TxMode `12` (212 kbit/s, FeliCa framing,
   no CRC), RxMode `00`, the frame three times (24 bytes) into the FIFO and Transmit, again each 1.3 ms, for a minute. PC9 not used.
   The chip puts its FeliCa preamble and sync before each burst (D17550); the reader finds the frame in the bits after it (S).

OpenKey's implementation: `../SIMULATE.md`, "NSC".

- 2.2 gives 4.720 µs per bit and 2.360 µs short; the imitation makes 4.714 and 2.357 (S).
's program

| value | confirmed by the public trace |
|---|---|
| the scramble: byte order, constants, exchange of half bytes (5.2) | yes, one trace, all 8 bytes |
| fixed bytes `5A 69`, place of the ID, CRC-8 parameters (2.1) | yes, same trace |
| bit rate, coding, bit order, endless repeat (2.2) | no |
| reader chip register values, limits and waits (3, 4) | no |
| check by silence after REQA (4.3) | no |

One trace proves the scramble only for that UID and ID. A mistake in a UID byte that is zero there
(U5 and U6) would not show.

## 8. Not yet confirmed

In this order. Nothing before step 5 changes a card.

1. An original NSC card: does it read as in section 3? Do its bit rate, frame and CRC fit? Which part
   of the ID is printed on it?
2. Every blank: ATQA, SAK, UID, ATS. Are ATQA, SAK and ATS the same on all of them?
3. PA8 with a scope or a capture while an NSC card lies on the antenna: levels and distances.
4. The calculation against section 6, on a PC.
5. Write one blank with an ID that is not needed, then check it as in 4.3.
6. The written blank: does it still answer REQA or WUPA in any way, at once or after a longer time
   without field? This decides whether it can be written again.
7. Only with a spare blank: what happens after the first command alone.

## 9. Measured on sample NSCK-III blanks (U)

The sample blanks are sold as NSCK-III. The reference firmware knows one write method and does not tell generations apart (V).

- Two blanks: UIDs `1D .. .. .. .. 00 00`, ATQA `44 00`, SAK `20`, ATS `05 72 F7 60 02`. They ignore HALT.
- Write as in 4.2, with the bytes of section 5 (equal to the reference firmware's calculation for the same UID) and the reference firmware's waits: both commands answer
  `A2` every time. The blank still answers REQA and RATS as before and sends no NSC frame. Four sessions on one blank, the same.
- With the field on and nothing said to the card, after 3.5 s without field: written and unwritten blanks alike send a 64-bit
  word in Manchester at 212 kbit/s, repeated while the field stays on. It is a new word at each power-up and never fits 2.1.
  After a short time without field (100 ms) it is mostly not heard.
- The reference firmware's bytes are stored: blank A's pages 3 and 4 held them (9.2). The blank still sends no frame, so the reference firmware's method does not
  make these blanks send. How an NSCK-III is made to send is not known (?).
- A Proxmark3 does not find these blanks at all (`hf 14a info`: nothing). This board selects them after 6–7 ms of field.
- REQA answered only early after field-on: at 2–5 ms yes, from about 7 ms mostly not (once a collision). A REQA 15 ms after
  field-on, as in the reference firmware's check (4.3), is not answered by an unwritten blank either, so it reports success falsely here.
- Variants of 4.2, each one session, all answered `03 A2, 04 A2` and changed nothing: 50 ms after each `A2` and 500 ms field
  before power-down; 20 ms between RATS and `54 03`; the pair three times; WUPA; REQA after 5 ms. Without RATS neither `54`
  is answered.
- `A2` is also the ISO 14443-4 R(ACK) with block number 0; whether it means the content was taken is not known (?).
- The reference firmware selects for its write 7 ms after field-on (4.2), when these blanks mostly no longer answer REQA, so the reference firmware's write would
  usually stop at the selection (S); its check at 15 ms passes on them either way (S).
- The reference firmware knows no other NSCK generation, no other word than the frame of 2.1 and no second set of constants; the vendor's newer
  build has the same NSC code (V).
- Three listens in a row on a written blank: one 64-bit word, caught at different starts and in either polarity (U).

A probe tool sent each ISO 14443-A wake-up alone and printed the raw answer, to show whether a
card has an ISO side.

### 9.1 Commands after RATS (U)

All with CRC_A, to the selected blank after RATS. Replies are one byte unless said.

| sent | reply |
|---|---|
| `54` page + 4 bytes, page `00`–`02` | `B2` |
| `54` page + 4 bytes, page `03`–`0F` | `A2`; the bytes are stored (9.2) |
| `54 03` alone | none |
| `51` page | 16 bytes, pages page to page + 3, + CRC_A: a read |
| `C2` | `C2` |
| `00`; `30 xx` to `3F xx`; `02 00 A4 04 00 00` | none |
| `50 00`, `52 00`, `53 00`, `55 00` to `5F 00` | `B2` |

So `54` writes a page, `A2` means taken and `B2` refused or unknown (?, from the cases above). Page `03`–`0F` is the range
tried, not a known limit. The blank ignores HALT (`50 00`) yet answers it with `B2`.

### 9.2 Pages (U)

Read with `51` in steps of 4. Lines of 4 pages; lines not shown are all zero.

Blank A, UID `1D 67 8F ED 8B 00 00`. It got the reference firmware's write many times (ID `58 00 85 66 DB`, bytes `A1 4C DF 09` / `1B CC 39 79`
in pages 3 and 4), then a scan wrote zeros to pages `03`–`0F`. What pages 5 to 15 held before is lost.

```
00: 1D 67 8F 7D ED 8B 00 00 66 A2 00 00 00 00 00 00
E8: 44 00 04 20 00 00 00 00 00 00 00 00 00 00 00 00
EC: 05 72 01 57 F7 60 02 00 00 00 A2 B2 00 00 00 00
FC: 00 00 00 00 00 00 00 00 00 00 C2 0B 00 A8 D8 27
```

Blank B, UID `1D 10 F0 23 84 00 00`, never written:

```
00: 1D 10 F0 75 23 84 00 00 A7 A2 00 00 21 BC DF C7
04: 17 B0 9F 13 00 00 00 00 00 00 00 00 D0 82 DE 51
08: BF 55 02 4F 00 00 00 00 00 00 00 00 01 90 A2 00
E8: 44 00 04 20 00 00 00 00 00 00 00 00 00 00 00 00
EC: 05 72 01 57 F7 60 02 00 00 00 A2 B2 00 00 00 00
FC: 00 00 00 00 00 00 00 00 00 00 C2 02 00 A8 D8 27
```

### 9.3 What the pages say

| pages | content | sure |
|---|---|---|
| 0, 1 | U0 U1 U2 B U3 U4 U5 U6, the layout of 5.2; B fits on both | U, S |
| 2 | byte 0: U3 ⊕ U4 ⊕ U5 ⊕ U6, the second check byte of the selection, on both; then `A2 00 00` | U, S; `A2` here ? |
| 3, 4 | the scrambled frame of 5.2 | U, S on blank B |
| 7, 8, `0B` | unknown; on blank B only | ? |
| `E8` | `44 00 04 20`: ATQA, SAK of level 1 (`04`, cascade bit), SAK `20`; what the selection answers | U; that the chip takes them from here ? |
| `EC`, `ED` | `05 72 01 57 F7 60 02`: the ATS `05 72 F7 60 02` with `01 57` after T0 | U; meaning of `01 57` ? |
| `EE` | bytes 2, 3: `A2 B2`, the two reply codes of 9.1 | U; that they come from here ? |
| `FE` | byte 2: `C2`, the reply to `C2`; byte 3: `0B` on A, `02` on B | U; meaning ? |
| `FF` | `00 A8 D8 27` on both | ? |

**Blank B's pages 3 and 4** undone by 5.2 with its pages 0 and 1: `5A 69 58 00 3A 1A B1 F3`. Both fixed bytes and the CRC-8
fit (S, arithmetic on U data); random bytes do so in 1 of 2^24 cases. So the blank came with a frame for the ID
`58 00 3A 1A B1`, and 5.2 is how these blanks store it. It still sends no such frame (9, the 64-bit words), so a frame in
pages 3 and 4 is not enough to make it send (U). What else is needed is not known (?). The ID begins `58 00` as the sample
card (`58 00 85 66 DB`) and the public trace of 6 (`58 00 00 00 00`).

**Pages 7, 8 and `0B`** of blank B: no relation found to pages 3 and 4 or to the UID (?). Tried: 5.2 undone with the UID
(`45 8A 59 96 B0 FF 68 AF`, no `5A 69`, CRC-8 does not fit) and with pages 3 and 4 in place of the UID; XOR with pages 3 and 4,
and with pages 0 and 1; CRC_A of every byte range in pages 0 to 11 against any two bytes of pages 7, 8, `0B`, `FE`, `FF`.
Blank A's are zero now, so there is no second sample.

**The 64-bit words** of 9 (U): 6 from blank A while its pages 3 and 4 held the reference firmware's bytes, 2 from blank B.

- None contains `5A 69` and a fitting CRC-8 at any turn, in either polarity (S).
- At the best turn and polarity, each differs from pages 3 and 4, pages 7 and 8, both frames and both UIDs in 15 to 25 of 64
  bits; also after taking the changes of the word (w ⊕ w turned by one) or their running sum. Between the words: 19 to 24.
- For random words the best of 128 alignments differs in 22 bits (median), in 17 or fewer in 1 % of cases (S). Two
  comparisons came to 15, both against the reference firmware's bytes for blank A; one of them is a word of blank B, which never held them. Taken
  as chance (?).
- So no simple relation between the words and the pages was found. The words look random (?).

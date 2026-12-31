# 13.56 MHz side: reader chips, ISO 14443-A and B

Written by the reference session. Only what the public data sheets do not say, or where this board differs.
Pins and wiring are in `board.md`, section 1.

How sure a fact is:

| mark | meaning |
|---|---|
| **D** | data sheet, looked up: FM17580, version 0.8 (Fudan, Chinese). The MFRC522 data sheet (NXP) for everything the first one shares with it |
| **P** | public: source and key lists of Proxmark3 (Iceman) |
| **U** | measured on the one unit of `board.md` |
| **W** | the reference firmware uses it this way and reading and writing cards works on the unit |
| **V** | only seen in the reference firmware |
| **S** | arithmetic |
| **?** | uncertain; the text says why |

All register numbers and values are hexadecimal.

## 1. The chips

Two **Fudan FM17580**, each with its own antenna, on one SPI bus. The register map is that of the MFRC522
with the exceptions in section 7. ISO 14443-A, ISO 14443-B and Mifare Classic login in hardware; reader mode
only (D).

| | reader 1 | reader 2 |
|---|---|---|
| chip select | PB10 | PA2 |
| reset / power-down (NPD), low = off | PB2 | PA3 |
| antenna | **back**, where the 125 kHz antenna is too | **front**, by the screen and keypad |
| chip on the unit | FM17580 | FM17580 |

- One of the two was replaced later with a new one of the same type; which one is not certain (?).
- Both read cards on the unit (U). Which side is which: a card on the back was seen by reader 1
  10 of 10 times, on the keypad side by reader 2 9 of 9 times (U).
- The antennas are separate: a card on one is not seen by the other (U). **Ask both, one after the other.**
- The reference firmware stays on the reader that answered last and changes to the other one when no card answers (V).
- Never have both fields on: not tested (?). Keep the other chip in reset.
- The interrupt pins are not known to be connected. The reference firmware only polls (V).

### Recognising a chip

| step | value | sure |
|---|---|---|
| reset, section 3 | | |
| read VersionReg `37` | **`A1`** = FM17580 | D, U on both |
| `91`, `92` | MFRC522 | D |
| `88` | FM17522 | P |
| `00` or `FF` | no chip answers | see below |
| FIFO test: write `5A A5` to `09`, FIFOLevel `0A` must be 2, read `5A A5` back | the bus works in both directions | U |

- A chip that is still in reset also reads `00` or `FF`: on the unit reader 1 gave `00` and reader 2 gave
  `FF` before the reset, `A1` after it (U). So reset first, then judge.
- Read the version several times. A loose bus gives changing values.
- Which chips other units carry is not known. An unknown version is no reason to refuse: the FIFO test
  decides whether something answers (?).
- If one chip is missing, go on with the other one.

After a reset, these registers read as follows (D, U):

| `11` | `14` | `18` | `1F` | `24` | `26` | `27` | `0B` | `0C` | `0E` |
|---|---|---|---|---|---|---|---|---|---|
| 3F | 80 | 84 | EB | 26 | 48 | 88 | 08 | 10 | A0 |

## 2. Bus

SPI2, mode 0, MSB first, 8 bit, chip select by software.

| item | value | sure |
|---|---|---|
| clock, data sheet limit | **10 MHz** | D |
| clock used by the reference firmware | 21 MHz (42 / 2), works on the unit without a read error seen | U |
| advice | 5.25 MHz is inside the limit, 10.5 MHz slightly above it. 21 MHz is far outside, and other units may not manage it | S, ? |
| write | byte 1 = register x 2, byte 2 = value | D |
| read | byte 1 = register x 2 + `80`, then clock out one more byte | D |
| write several bytes to the FIFO | address once, then the bytes, chip select low all the time | W |
| read several bytes from the FIFO | the address byte again for every byte, chip select low all the time | W |

**Reading the FIFO: use one burst.** Reading `5A A5` with two separate single reads gave a wrong second byte
on the unit (`5A 44` or `5A A0`) at 21 MHz; one burst was always right (U). Whether a slower clock cures it was
not tested.

FIFOLevel `0A`: only bits 0 to 6 are the count. Limit it to the size of the buffer (D).

### Long answers

| fact | sure |
|---|---|
| the FIFO holds 64 bytes | D |
| a byte that arrives with the FIFO full sets BufferOvfl, bit 4 of ErrorReg `06`; a FIFO flush clears it | D |
| with RxCRCEn set, the two CRC bytes of an answer are not left in the FIFO: a block read gives 16 bytes | U |
| with TAuto at 106 kbit/s and RxMultiple off, the timer stops at the 5th bit of the answer: a long answer is not cut by it | D |

(D: FM17580 data sheet, version 0.8, sections 3.2.1.7, 3.2.1.11, 3.2.2.4, 3.2.3.11 and 7.)

RATS `E0 50` allows a frame of 64 bytes, CRC included (FSD, ISO 14443-4): an ATS of at most 62. The
whole frame fits the FIFO, also with RxCRCEn off, so it is read after the end of reception.

## 3. Reset, start and sleep

| item | value | sure |
|---|---|---|
| NPD low | the reference firmware: 1 ms; the data sheet recommends **more than 5 ms** | W / D |
| crystal start | typically 0.5 to 0.6 ms | D |
| wait after NPD high | 2 ms | W |
| advice | 5 ms low, then read the version every 1 ms until it is right, give up after 20 ms | ? |
| soft reset | command `0F` in register `01` | D |
| wait after the soft reset | the reference firmware does not wait and writes the registers at once | W |

- **Sleep: keep NPD low.** The chip then needs about 50 nA (D) and forgets all registers. Do it whenever no
  card function runs, and before switching the unit off.
- After every NPD low, load all registers of section 4 again.
- Soft power-down (bit 4 of register `01`) keeps the registers and needs 25 to 60 µA (D). The reference firmware does not use it.

## 4. Registers for ISO 14443-A, 106 kbit/s

The same for both readers. Written after the soft reset, field last. These are the values the
unit reads and writes cards with (W); the meanings are D.

| reg | name | value | meaning |
|---|---|---|---|
| 15 | TxASK | 40 | 100 % modulation |
| 0C | Control | 10 | as after reset |
| 12 | TxMode | 00 | 106 kbit/s, no CRC |
| 13 | RxMode | 08 | 106 kbit/s, no CRC, frames with fewer than 4 bits are ignored |
| 19 | Demod | **4D** | the chips read 5D after reset (U); bit 4 is a setting for type B |
| 28 | CWGsP | 3F | strongest carrier, P side |
| 27 | GsN | **F4** | strongest carrier, N side; modulation 4 |
| 18 | RxThreshold | 84 | as after reset |
| 26 | RFCfg | 48 | receiver gain 33 dB, as after reset |
| 16 | TxSel | 10 | as after reset |
| 38 | AnalogTest | CD | the reference firmware sets it; effect unknown, RFU in the data sheet |
| 2A, 2B | timer prescaler | 00, 43 | prescaler 67 |
| 2C, 2D | timer reload | 02, FF | 767 |
| 02, 03 | interrupt enable | 80, 80 | none |
| 04, 05 | interrupt flags | 7F, 7F | clear all |
| 0A | FIFOLevel | 80 | flush |
| 01 | Command | 00 | idle, receiver on |
| 14 | TxControl | **83** | **field on**, both antenna pins, TX2 inverted |

- Only `15`, `27`, `28`, `13`, `19`, the timer and `14` differ from the reset values in a way that matters.
  ModWidth `24` stays at 26 (D).
- **Timer:** ((2 x 67 + 1) x 767 + 1) / 13.56 MHz = 7.64 ms (S). It starts by itself after sending when
  bit 7 of `2A` is set; the reference firmware sets this bit before every exchange (W).
- Second limit in software, in case the chip does not answer at all: about 25 ms is ample (?).
- A gain of 38 or 43 dB (`58`, `68`) may help weak cards. Not tried on this board for ISO 14443-A (?).

### Field

| step | time | sure |
|---|---|---|
| field on (`14` = 83), then first command | 5 ms | W |
| the same when a card is hard to read | 20 ms more before the main reading | V |
| field off | `14` = 80, or NPD low | D |
| card really without power, before a new try | 35 ms off | V |
| another card type after ISO 14443-A, with other registers | 10 ms after field on | V |

ISO 14443-3 wants 5 ms of field before the first command (from memory).

## 5. Exchanges

Everything here is MFRC522 practice (D); listed are the points that matter on this chip (W).

| exchange | TxCRC (bit 7 of `12`) | RxCRC (bit 7 of `13`) | bits in the last byte (`0D`) | answer |
|---|---|---|---|---|
| REQA `26`, WUPA `52` | off | off | 7 | 2 bytes |
| anticollision `93 20`, `95 20` | off | off | 8 (`00`) | 5 bytes |
| select `93 70`, `95 70` | on | on | 8 | 1 byte SAK, CRC checked by the chip |
| Mifare login, command `0E` | | | 8 | none, see below |
| Mifare read `30` | on | on | 8 | 16 bytes |
| Mifare write `A0`, both parts | on | **off** | 8 | 4 bits, `A` = accepted |
| HALT `50 00` | on | off | 8 | none; the time limit is the good result |

- Before REQA or WUPA clear bit 3 of Status2 `08`. Left set after a login, the chip encrypts the request and
  no card answers.
- Set Coll `0E` to 00 before the anticollision. The reference firmware cannot resolve collisions: with two cards it reads none
  or a wrong one (V).
- The reference firmware knows two cascade levels, so UIDs of 4 and 7 bytes (V). For 10 bytes add level 3, `97`.
- End of an exchange: bit 5 of `04` (received), bit 0 (time limit), bit 1 (error, then read `06`). Judge
  "received" before "idle".
- 4-bit answer: FIFO holds 1 byte and the lower 3 bits of Control `0C` are 4.

### Mifare Classic

| point | value | sure |
|---|---|---|
| login data | `60` or `61`, block, 6 key bytes, 4 UID bytes | D |
| UID bytes for a 7-byte UID | the **last** four | W |
| login good | bit 3 of `08` set and no error in `06` | W |
| after a refused login | the card is silent: field stays on, WUPA and select again | W |
| after any other error | 5 ms, then select again | V |
| one refused key including the new select | about 9 ms: 7761 keys in 70.7 s | U |
| writing | the second answer comes after the card has programmed; the reference firmware waits at most 7.6 ms for it. The card's data sheet allows 10 ms (from memory), so take 10 ms or more | W / ? |

- 1K card: all 64 blocks read with key A and key B; block written, read back and restored (U). 4K card: 161
  blocks tried, sectors 32 to 39 included, all read without a second try (U).
- Long key searches must serve the watchdog and the keys, `board.md` section 2.

**Size of a card.** SAK and ATQA are often wrong on copies. The reference firmware asks without a key: send `60` and a block number
with CRC. A 4-byte answer (the card's random number) means that the block exists (V). After each question the
card must be selected again. Useful blocks: 19 (Mini has 5 sectors, so it answers here, not at 23), 63 (16
sectors), 71 (18 sectors), 127 (32), 255 (40).

**Timing of special cards.** No Mifare Classic card that needs other register values was seen on the unit.
The reference firmware has other waiting times only for reading random numbers during an attack, and those are no use for
ordinary reading and writing.

## 6. Keys

Tried in this order, each as key A and then as key B on every sector trailer. A key that opened one sector is
tried on all others (V).

| no. | key | for | source |
|---|---|---|---|
| 1 | `FFFFFFFFFFFF` | all | P |
| 2 | `000000000000` | all | P |
| 3 | `A0A1A2A3A4A5` | all | P |
| 4 | `B0B1B2B3B4B5` | all | P |
| 5 | `010203040506` | all | P |
| 6 | `CED0CFC1BBBF` | all | **only in the vendor's program**; no public source found |
| 7 | `2612C6DE84CA` | only cards with 18 sectors | P, sector 17 key A of the QL88 |
| 8 | `707B11FC1481` | the same | P, sector 17 key B of the QL88 |
| 9 | `75CCB59C9BED` | the same | P, sector 17 key A of the Mifare Classic EV1 |
| 10 | `4B791BEA7BCC` | the same | P, sector 17 key B of the EV1 |
| 11 | `5C8FF9990DA2` | the same | P, sector 16 key A of the EV1 |
| 12 | `D01AFEEB890A` | the same | P, sector 16 key B of the EV1 |
| next | keys the user has entered or used before | all | |
| last | one key calculated from the last four UID bytes, `ql88_huid.md` section 2 with the fixed key `uid_key_source_cards` | all | only in the vendor's program |
| last, OpenKey only | the same calculation with `uid_key_huid` and `uid_key_ql88`, to read those blanks themselves | 4-byte UID; with 18 sectors QL88 first | as above |

Not part of this list: some Fudan copies accept a fixed key with the login commands `64` to `67`. Both keys are
public (P): `A396EFA4E24F` (FM11RF08S) and `A31667A8CEC1` (older FM11RF08). The reference firmware uses them only to read random
numbers.

## 7. Where the FM17580 differs

| topic | FM17580 | sure |
|---|---|---|
| registers `23` to `27` | GsNOff, ModWidth, not used, RFCfg, GsN: like the MFRC522, **not** like the PN512 and FM17522 in all details. Take the names from its own data sheet | D |
| lower half of `26` | not used; there is no field detector | D |
| bit 2 of Status1 `07` | stays 0 also in a strong foreign field, at all settings of `26` | U, both chips |
| imitating a card, FeliCa, ISO 15693 | not possible | D |
| speeds | ISO 14443-A 106, 212, 424 kbit/s | D |
| SPI clock | 10 MHz | D |
| extra registers behind `0F` | write: `0F` = number + `40`, then `0F` = value + `C0`. Read: `0F` = number + `80`, then read `0F`. Values have 6 bits. Not needed for cards | D, W |
| RxReg `1D`, bit 4 ParityDisable | 1: no parity is made for sent data and none checked on received data; the received parity bits are handled as ordinary data bits. Other bits RFU, reset value 0. Source: FM17550 technical manual, version 1.0, 2020-10, section 3.2.2.14. On the FM17580 a login with Crypto1 in software and the parity bits as data succeeds, with key `FF..` and with other keys | FM17550 manual, U |
| Status2 `08`, bit 3 Crypto1On | set only after a successful Authent command. Same source | FM17550 manual |

**Noticing a foreign reader's field** without a field detector: own field off, receiver on (command `08`), and
wait for bytes in the FIFO. Reader 1 noticed a modulated foreign field 10 of 10 times, usually after 30 ms, 87 ms
at worst, and never without a field (0 of 10). The receiver sometimes goes idle by itself with an empty FIFO:
that is no sign of a field, start it again. For reader 2 it is not known (?): it noticed nothing in 13 tries, but the
foreign reader was probably held to the other side. A field that carries no
commands is not noticed. OpenKey does it with the receive registers of section 4 and `14` = 80; a Proxmark3 calling cards was noticed
all the time (U).

## 8. Not known, cheap to find out

| question | how |
|---|---|
| read distance of both readers at different gains | one card, paper as spacer, gain 33, 38, 43 and 48 dB |
| FIFO errors against SPI clock | write and read back 64 random bytes 10,000 times at 21, 10.5 and 5.25 MHz, as burst and singly |
| shortest safe NPD time and start time | read the version every 100 µs after NPD high |
| does reader 2 notice a foreign field | a foreign reader on the front by the keypad, own fields off, listen with reader 2 |
| do both fields together disturb each other | read a card on one side with the other field on |
| chips in other units | version register |

## 9. ISO 14443-B

What the reference firmware sends, from the reference session (V unless marked), except GsN and ModGsP: those are from the maker's type B sample code (D).

### 9.1 Reader set-up

Soft reset (`0F` to Command), then, in this order:

| register | value | note |
|---|---|---|
| TxASK `15` | `00` | no forced 100 % ASK |
| Control `0C` | `10` | |
| TxMode `12` | `83` | CRC on, 106 kbit/s, ISO 14443-B framing (D, MFRC522; not checked on FM17580) |
| RxMode `13` | `83` | the same |
| Demod `19` | `4D` | |
| CWGsP `28` | `3F` | |
| RxThreshold `18` | `84` | |
| RFCfg `26` | `48` | |
| TMode `2A`, TPrescaler `2B`, TReload `2C`/`2D` | `00`, `43`, `02`/`FF` | about 7.6 ms (S); TAuto set before each exchange |
| GsN `27` | `F3` | the reference firmware: `F4` |
| ModGsP `29` | `10` | modulation depth; the reference firmware never wrote it. Without it a Proxmark, as card or sniffer, decodes no REQB; with it REQB, ATTRIB and the number arrive (U) |
| `23` | `F4` | reserved on MFRC522; meaning on FM17580 ? |
| AnalogTest `38` | `CD` | |
| TxSel `16` | `17` | |
| ComIEn / DivIEn | `80` / `80` | |
| ComIrq / DivIrq | `7F` / `7F` | |

Then the FIFO is flushed and Command set to `00`. TypeB `1E` is never written; it keeps its reset value.
Field: TxControl `14` = `83`, then 10 ms. Before that the chip is reset (NPD low 1 ms, high, 2 ms).

### 9.2 Exchange

1. **REQB** `05 00 01` (APf, AFI 00, PARAM 01: REQB, one slot), CRC_B both ways. The answer must be exactly 12 bytes; the PUPI
   is bytes 1–4. Application data and protocol info are not looked at.
2. If REQB fails: power down, the other reader, reset, field on, one more REQB.
3. **ATTRIB** `1D P0 P1 P2 P3 00 08 01 08` (PUPI, Param1 00, Param2 08, Param3 01, Param4 08 = CID 8, S for the meanings).
   Only the exchange status is checked, not the answer.
4. **Serial number of the Chinese ID card**: `00 36 00 00 08` with CRC_B, sent bare: no PCB, no CID byte, although ATTRIB
   gave CID 8. The answer must be exactly 10 bytes; the first 8 are the number. SW1 SW2 are not checked (reading the last
   2 as SW is S).
5. Power down.

The reader: whichever answered; a failed first poll toggles back and front, a success keeps it.

### 9.3 Order and result in the reference firmware

DETECT/READ try ISO 14443-A, then B, then NSC; the first that answers wins. A B card is shown with the 8 bytes of step 4 as its
number, no ATQA or SAK, type `Type-B/二代证`. Nothing is saved; WRITE and imitating refuse it.

## 10. Names of Type A cards without a Classic part

From the reference session (V). Only names: after an ordinary Type A select; the reference firmware sends no RATS on this path.

- **Size probe:** for each sector, field reset, select, then `60 <trailer>` (TX CRC on, RX CRC off). A 4-byte answer
  (the number) counts. Stops at the first miss or at 40. A count other than 0, 5, 16, 18, 40 is replaced from the ATQA:
  `0004`/`0044` → 16, `0002`/`0042` → 40, else 0.
- **Size 0, ATQA `0003`:** SM7 card (`SM7/国密卡`). SAK not looked at.
- **Size 0, SAK bit 5 (`20`) set:** CPU card. Without bit 5: plain "IC". ATQA `0044` with SAK `00` goes to the
  Ultralight/NTAG path instead.
- **Size not 0 and SAK bit 5 set:** Classic together with a CPU part: `M1+CPU` (16/40 sectors, 4-byte UID), `M17B+CPU`
  (7-byte UID), `M1++CPU` / `M17B++CPU` (18 sectors). The Classic part is read as usual; the CPU part is never addressed.
- **Shown:** UID, ATQA, SAK, name. Nothing saved for size 0.
- **WRITE of a size-0 card (CPU, SM7, IC):** the reference firmware writes a block 0 of UID, BCC (4-byte UID), SAK and ATQA onto a Mifare blank,
  by the blank methods. Imitating refuses.

On this board (U): an FM1208-09 answers ATQA `08 00`, SAK `20`, ATS `10 78 80 90 02 20 90 00 …`, ignores HALT; an
FM1208-10 answers ATQA `04 00`, SAK `28`, the same ATS, reads as a Classic 1K and takes the chip maker's key
(`attacks.md`, section 7).

# More 125 kHz formats: AWID, ioProx, Viking, Pyramid, Paradox, Jablotron, Noralsy

Written from public sources, nothing from the reference firmware. How to read these tags and put them on a T5577. Carrier, switches, edge
timing and the T5577 write frames are in `lf_125k.md`, the T5577 block 0 fields and HID in `lf_formats.md`.

| mark | meaning |
|---|---|
| **D** | data sheet of the ATA5577C |
| **P** | public: Proxmark3 (Iceman fork) and Flipper Zero firmware, facts only (bit positions, checksums, values), stated anew |
| **C** | a public sample capture of Proxmark3 (`traces/`), decoded for this file |
| **U** | measured on a unit |
| **S** | arithmetic, recalculated for this file |
| **?** | guess or unknown |

All bits and bytes are written in the order in which they are sent, highest bit first. "Raw" is the whole frame as it
is sent and as it goes into the T5577, from block 1 on. Bit 0 is the first bit of the frame. **Nothing here was tried
on an OpenKey unit.**

## 1. Overview

| | AWID | ioProx | Viking | Pyramid | Paradox | Jablotron | Noralsy |
|---|---|---|---|---|---|---|---|
| maker | AWID | Kantech | FDI and others | Farpointe | Paradox | Jablotron | Noralsy |
| coding | FSK | FSK | Manchester | FSK | FSK | differential biphase | Manchester + terminator |
| one bit, carrier periods | 50 | 64 | 32 | 50 | 50 | 64 | 32 |
| frame, bits | 96 | 64 | 64 | 128 | 96 | 64 | 96 |
| one pass, ms | 38.4 | 32.8 | 16.4 | 51.2 | 38.4 | 32.8 | 25.6 |
| start | `00000001` | 9 × 0, `1`, `F0`, `1` | `F20000` | 15 × 0, `1` | `00001111` | 16 × 1, `0` | `BB0` |
| check | parity | checksum | checksum | parity, CRC-8 | Manchester, CRC-8 | checksum | 2 checksums |
| T5577 block 0 | `00 10 70 60` | `00 14 70 40` | `00 08 80 40` | `00 10 70 80` | `00 10 70 60` | `00 15 80 40` | `00 08 80 68` |
| data blocks | 3 | 2 | 2 | 4 | 3 | 2 | 3 |

All use 125 kHz (P). PSK types (Indala, Keri, NexWatch) cannot be received.

### FSK signal (AWID, ioProx, Pyramid, Paradox, HID)

| bit | one wave at PB5 | at 125 kHz |
|---|---|---|
| 0 | 8 carrier periods | 64 µs |
| 1 | 10 carrier periods | 80 µs |

- T5577 name: FSK2a (D). The data in the blocks are the raw bits, not inverted (C, all four).
- Only the period counts, so the polarity of PB5 does not matter.
- Border 72 µs, rising to rising. The wave at a change of frequency is often 9 periods long (C).
- Runs are long here (15 zeros in Pyramid). Count bits by **time**, not by waves: add up the waves of one kind and
  divide by the bit time, 400 µs at 50 periods, 512 µs at 64, rounded (S). A run of k bits:

| bit time | waves in k zeros | waves in k ones |
|---|---|---|
| 50 periods | 6.25 × k | 5 × k |
| 64 periods | 8 × k | 6.4 × k |

### Telling them apart

- **FSK:** decode the waves once at 400 µs and once at 512 µs per bit. Only ioProx has 64 periods.

| format | accept |
|---|---|
| Pyramid | 16-bit start, 14 parities, CRC-8 |
| HID | `00011101`, 44 Manchester pairs (`lf_formats.md`) |
| Paradox | `00001111`, 44 Manchester pairs |
| AWID | `00000001`, 22 parities |
| ioProx | start, `F0`, all fixed ones, checksum |

  Check the whole frame, never the start alone: a Pyramid frame contains the AWID start many times (S). The test
  values below match only their own format with these checks (S). Order as in the table: the strongest check first.
- **Manchester:** Noralsy, Viking and EM4100 are told apart by start and checks. Try them before SID and GID, which
  accept any content.
- **Biphase:** Jablotron has 64 periods per bit at 125 kHz, FDX-B 32 at 134.2 kHz.
- For every format: two equal passes. A frame may be cut anywhere, so search the start in a stream of at least two passes.

## 2. AWID

### Frame, 96 bits (P, C)

| raw bits | content |
|---|---|
| 0 to 7 | `00000001` |
| 8 to 95 | 22 groups of 3 data bits and 1 parity bit: the 4 bits together have an **odd** number of 1 |

`00000001` occurs only at the start (S).

The 66 data bits (parity removed), d0 to d65:

| d | content |
|---|---|
| 0 to 7 | format length L in bits, as a number: 26 = `00011010` |
| 8 to 7+L | the Wiegand word of L bits |
| rest | 0 |

Wiegand word: even parity bit, facility code, card number, odd parity bit.

| L | facility code | card number | |
|---|---|---|---|
| 26 | d9 to d16, 8 bits | d17 to d32, 16 bits | common |
| 34 | d9 to d16, 8 | d17 to d40, 24 | |
| 37 | d9 to d21, 13 | d22 to d39, 18 | |
| 50 | d9 to d24, 16 | d25 to d56, 32 | |

- With n = L − 2 (bits of facility code and number): the even parity is over their first n/2 bits, the odd parity over
  the next n/2, n/2 rounded down (P). With n odd (37) the last bit is in neither.
- Other lengths seen in the sources: 36 (facility d14 to d24, number d25 to d42) and 40 (facility d9 to d14, number
  d15 to d46). Flipper takes 26, 34, 36, 37, 50; Proxmark3 also 40 (P).
- **Accept:** start, all 22 parities. Then show facility and number if L is known and the two Wiegand parities are
  right; else L and the raw bytes.
- Printed on the card: ?. A capture of a real card is named "15-259" and holds facility 15, number 259 (C).

### T5577

Block 0 `00 10 70 60`: 50 periods per bit (field 4), FSK2a (7), 3 blocks, no terminator, no password (D, P).
Blocks 1 to 3 = the raw frame.

### Test values

| facility, number, L | raw = blocks 1, 2, 3 | from |
|---|---|---|
| 15, 259, 26 | `011D817D` `11817111` `11111111` | real card, C, S |
| 224, 1337, 26 | `011DBE11` `148E2811` `11111111` | T5577, C, P, S |
| 2001, 13371337, 50 | `0128B12E` `B1811D71` `17E22111` | T5577, C, P, S |
| 118, 1603, 26 | `011DB7B8` `17217111` `11111111` | S only |

## 3. ioProx

### Frame, 64 bits (P, C)

| raw bits | content |
|---|---|
| 0 to 8 | nine 0 |
| 9 to 16 | `F0` |
| 17 | 1 |
| 18 to 25 | facility code |
| 26 | 1 |
| 27 to 34 | version |
| 35 | 1 |
| 36 to 43 | card number, high byte |
| 44 | 1 |
| 45 to 52 | card number, low byte |
| 53 | 1 |
| 54 to 61 | checksum |
| 62, 63 | 11 |

- **Checksum** = `FF` − ((`F0` + facility + version + number high + number low) mod 256) (P, C).
- **Accept:** nine 0, `F0`, the ones at 17, 26, 35, 44, 53, 62 and 63, checksum.
- Shown by Proxmark3 as `XSF(version)facility:number`: version in decimal, **facility in hex**, number 5 digits decimal.
  Flipper shows all three in decimal (P). What a card has printed on it: ?.

### T5577

Block 0 `00 14 70 40`: 64 periods per bit (field 5), FSK2a, 2 blocks (D, P). Blocks 1 and 2 = the raw frame.

### Test values

| version, facility, number | raw = blocks 1, 2 | from |
|---|---|---|
| 1, 1, 1337 | `00784060` `3059CF3F` | T5577, C, P, S |
| 2, 83, 45732 | `007854E0` `5B2D2593` | S only |

## 4. Viking

### Signal and frame, 64 bits (P)

Manchester, 32 periods per bit (256 µs), times as in `lf_125k.md` section 3. Written to a T5577 the frame gives the
same levels as EM4100: a 1 is high then low (`lf_125k.md` section 2). Proxmark3 also tries the inverted signal: do the same.

| raw bits | content |
|---|---|
| 0 to 23 | `F2 00 00` |
| 24 to 55 | card ID, 32 bits |
| 56 to 63 | checksum |

- **Checksum**: XOR of the 4 ID bytes, XOR `F2`, XOR `A8`. So the XOR of all 8 bytes of the frame is `A8` (P, C).
- **Accept:** the 24 start bits and the checksum.
- Shown as 8 hex digits. What a card has printed on it, and in which base: ?.

### T5577

Block 0 `00 08 80 40`: 32 periods per bit (field 2), Manchester (`08`), 2 blocks (D, P). Blocks 1 and 2 = the raw frame.

### Test values

| ID | raw = blocks 1, 2 | from |
|---|---|---|
| `0001A337` | `F2000000` `01A337CF` | T5577, C, P, S |
| `99531670` | `F2000099` `531670F6` | real tag, C, S |
| `12345678` | `F2000012` `34567852` | S only |

## 5. Pyramid

### Frame, 128 bits (P, C)

| raw bits | content |
|---|---|
| 0 to 15 | `0000000000000001` (bytes `00 01`) |
| 8 to 119 | 14 bytes of 7 data bits and 1 parity bit, each byte with an **odd** number of 1. The first is the `01` of the start |
| 120 to 127 | CRC-8 |

- **CRC-8/MAXIM** (Dallas 1-Wire): polynomial `31`, reflected (`8C`), start 0, no final XOR. Over the 13 bytes of raw
  bits 16 to 119, as sent, parity included (P, C).
- **Accept:** start, 14 parities, CRC.

The 98 data bits d0 to d97 (parity removed): all 0, then a **start bit** 1, then the Wiegand word of L bits, which
ends at d97. So L = 97 − position of the first 1.

| L | start bit | even parity | facility code | card number | odd parity |
|---|---|---|---|---|---|
| 26 | d71 | d72 | d73 to d80, 8 bits | d81 to d96 | d97 |
| 35 | d62 | d63 | d64 to d80, 17 bits | d81 to d96 | d97 |

- 26: even parity over d73 to d84, odd over d85 to d96 (P, S).
- 35: even parity over d64 to d80, odd over d80 to d96: d80 is in both (P, S).
- Other lengths exist. Flipper shows only 26, Proxmark3 also 35, a 45 and a gym fob with its own layout (P): show
  them as raw bytes.
- Printed on the card: ?.

### T5577

Block 0 `00 10 70 80`: 50 periods per bit, FSK2a, 4 blocks (D, P). Blocks 1 to 4 = the raw frame.

### Test values

| facility, number, L | raw = blocks 1 to 4 | from |
|---|---|---|
| 123, 11223, 26 | `00010101` `01010101` `0101016E` `B35E5DA4` | T5577, C, P, S |
| 1000, 1234, 35 | `00010101` `01010101` `0102017C` `802649C4` | P, S |
| 118, 1603, 26 | `00010101` `01010101` `0101016E` `61320D3E` | S only |

## 6. Paradox

### Frame, 96 bits (P, C)

`00001111`, then 44 data bits, each as two: 0 → `01`, 1 → `10`.

| data bits | raw bits | content |
|---|---|---|
| 0 to 9 | 8 to 27 | 0 in all samples; meaning ? |
| 10 to 17 | 28 to 43 | facility code |
| 18 to 33 | 44 to 75 | card number |
| 34 to 41 | 76 to 91 | CRC |
| 42, 43 | 92 to 95 | `11`, raw `1010` |

- **CRC**: take four 0 bits followed by raw bits 8 to 75, **still in pairs**: 9 bytes. CRC-8/MAXIM over them (as in
  section 5), then XOR `06` (P, C).
- **Accept:** start, 44 valid pairs, two equal passes. Show facility and number; mark a wrong CRC, do not refuse the
  tag. Proxmark3 once had another formula for this byte; this one matches both published samples (S).
- Printed on the card: ?.

### T5577

Block 0 `00 10 70 60` (D, P), blocks 1 to 3 = the raw frame.

### Test values

| facility, number, CRC | raw = blocks 1 to 3 | from |
|---|---|---|
| 96, 40426, `B2` | `0F555556` `95596A6A` `9999A59A` | real tag and T5577, C, P, S |
| 8, 36619, `05` | `0F555555` `59595AA5` `59A5566A` | P, S |
| 118, 1603, `22` | `0F555556` `A6955696` `55A5959A` | S only |

## 7. Jablotron

### Signal

Differential biphase as in FDX-B (`lf_formats.md` section 4), but 64 periods per bit at 125 kHz. The level changes at
every bit border; a **0** has one more change in the middle (D, P, C).

| distance from any edge to the next | meaning |
|---|---|
| about 512 µs | one 1 |
| two of about 256 µs | one 0 |

Border about 384 µs (S). Polarity does not matter.

### Frame, 64 bits (P, C)

| raw bits | content |
|---|---|
| 0 to 15 | sixteen 1 |
| 16 to 55 | code, 5 bytes. Bit 16 is always 0 |
| 56 to 63 | checksum |

- **Checksum** = (sum of the 5 code bytes mod 256) XOR `3A`.
- **Accept:** sixteen 1 and a 0, checksum. Flipper also wants the next sixteen 1 (P).
- **Printed** (P): `1410-nn-nnnn-nnnn`, the 10 hex digits of the code in groups of 2, 4 and 4. The digits are meant
  as decimal digits; Proxmark3 converts a code with `A` to `F` differently: show such a code as hex.

### T5577

Block 0 `00 15 80 40`: 64 periods per bit, differential biphase (`18`), 2 blocks (D, P). Blocks 1 and 2 = the raw frame.

### Test values

| code | raw = blocks 1, 2 | from |
|---|---|---|
| `0000112233` (printed `1410-00-0011-2233`) | `FFFF0000` `1122335C` | T5577, C, P, S |
| `1234567890` | `FFFF1234` `5678909E` | S only |

## 8. Noralsy

### Signal

Manchester, 32 periods per bit, with the T5577 sequence terminator (`lf_125k.md` section 5) once before each pass: one
pass is 100 bit times (D, P, C). Polarity as for Viking.

### Frame, 96 bits (P, C)

| raw bits | content |
|---|---|
| 0 to 31 | `BB0214FF`; `BB0314FF` also occurs. Only `BB0` is taken as fixed |
| 32 to 43 | card number, digits 1 to 3 |
| 44 to 51 | year, last 2 digits |
| 52 to 55 | unknown, 0 |
| 56 to 71 | card number, digits 4 to 7 |
| 72 to 75 | checksum 1 |
| 76 to 79 | checksum 2 |
| 80 to 95 | 0 |

- Number and year are BCD, one digit in 4 bits. The number has 7 digits.
- **Checksum 1**: XOR of the 4-bit groups of bits 32 to 71. **Checksum 2**: the same over bits 0 to 75 (P, C).
- **Accept:** `BB0` (`101110110000`), both checksums.
- Year: above 60 is 19xx, else 20xx (P).
- The number is the printed one (P).

### T5577

Block 0 `00 08 80 68`: 32 periods per bit, Manchester, 3 blocks, **sequence terminator** (D, P, C). Blocks 1 to 3 =
the raw frame. Flipper reports two dumps of Noralsy
tags with `00 08 8C 6A` and says the extra bits do not matter for reading (P).

### Test values

| number, year | raw = blocks 1 to 3 | from |
|---|---|---|
| 112233, 2000 | `BB0214FF` `01100022` `33070000` | T5577, C, P, S |
| 2520116, 1999, header `BB0314FF` | `BB0314FF` `25299001` `16360000` | P, S |
| 1234567, 2015 | `BB0214FF` `12315045` `67470000` | S only |

## 9. Writing

As for EM4100 and HID: data blocks first, block 0 last, never a lock bit or a password, then read back and compare
the whole raw frame. To copy, the raw frame is enough; fields are only for showing.

## 10. How sure is each fact

| fact | sure | source |
|---|---|---|
| FSK periods, which is 1 | high | D, P, C |
| periods per bit, coding, all seven | high | P, C |
| start patterns, frame lengths | high | P, C |
| AWID parity and 26, 50 fields | high | P, C, S |
| AWID 34, 37 fields | medium | P, no sample |
| AWID 36, 40 | low | P, one source each way |
| ioProx fields, checksum | high | P (both), C, S |
| Viking checksum | high | P (both), C, S |
| Pyramid parity, CRC, 26 bit | high | P (both), C, S |
| Pyramid 35 bit | medium | P, raw value only |
| Paradox CRC | medium to high | P (both agree), S; 2 samples |
| Paradox data bits 0 to 9 | low | ? |
| Jablotron frame, checksum | high | P (both), C, S |
| Jablotron printed form | medium | P |
| Noralsy checksums, BCD | medium to high | P, C, S; few samples |
| Noralsy header, bits 52 to 55 | low | ? |
| block 0 values | high | D for the fields, P for the choice |
| numbers printed on AWID, ioProx, Viking, Pyramid, Paradox cards | unknown | ? |

The sample captures are from Proxmark3's own receiver: they confirm bits and periods, not the levels or edge times at
PB5.

## 11. Not yet confirmed on hardware

| question | how |
|---|---|
| FSK waves and the 72 µs border at PB5 with long runs | a T5577 with each test value, 20 reads; Pyramid has the longest runs |
| 64 periods per bit FSK (ioProx) | the same |
| polarity of Viking and Noralsy at PB5 | decode the test value both ways |
| terminator of Noralsy at PB5 | edges around it, as in `lf_125k.md` |
| biphase at 64 periods: edge distances | T5577 with a Jablotron value |
| a reader or a Proxmark3 accepts each written T5577 | write, then read with it |
| real cards of each kind | raw bytes, and what is printed on them |

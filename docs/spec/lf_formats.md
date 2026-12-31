# More 125 kHz formats: HID, SID, GID and FDX-B

Written by the reference session. How to read these tags and put them on a T5577. Carrier, switches, edge timing and the T5577 write
frames are in `lf_125k.md` and not repeated.

| mark | meaning |
|---|---|
| **D** | data sheet of the ATA5577C |
| **P** | public: Proxmark3 (Iceman fork) |
| **U** | measured on a unit |
| **W** | the reference firmware uses it and it works on the unit |
| **V** | only seen in the reference firmware or the maker's program, never confirmed with a tag |
| **S** | arithmetic, recalculated for this file |
| **?** | guess or uncertain |

All bits and bytes are written in the order in which they are sent, highest bit first, unless the text says otherwise.

## 1. Overview

| | SID | GID | HID | FDX-B |
|---|---|---|---|---|
| what it is | T5577 content, any bytes, **with** sequence terminator | the same **without** | HID Prox and others | animal tag, ISO 11784/11785 |
| carrier for reading | 125 kHz | 125 kHz | 125 kHz | **134.2 kHz** |
| coding | Manchester | Manchester | two frequencies (FSK) | differential biphase |
| one bit, in carrier periods | 32, 40, 50 or 64 | 32, 40, 50 or 64 | 50 | 32 |
| length | 4 to 28 bytes | 4 to 28 bytes | 96 bits (long ones 192) | 128 bits |
| known start | terminator | none | start pattern | start pattern |
| own check | none | none | Manchester inside | CRC, 13 fixed bits |
| PB4 | low | low | low | **high** |
| PB3 | see section 2 | see section 2 | any (U) | high |
| proven | read and written, all four (U) | the same (U) | only with a simulated tag | read, written, imitated (U) |
| T5577 block 0 | `00 rr 80 n8` | `00 rr 80 n0` | `00 10 70 60` | `00 09 80 80` |

"SID" and "GID" are names of the maker for "some T5577 content that is not EM4100". No product with these names is known.

## 2. SID and GID

### Signal

- Manchester with the polarity of EM4100: at PB5 a 1 is high then low, a 0 is low then high (U: the written words were found in captures).
- One bit is N carrier periods. Nominal times at 125 kHz (S):

| N | half bit | full bit | rising to rising: 1 / 1.5 / 2 bits | three halves (only in the terminator) |
|---|---|---|---|---|
| 32 | 128 µs | 256 | 256 / 384 / 512 | 384 |
| 40 | 160 | 320 | 320 / 480 / 640 | 480 |
| 50 | 200 | 400 | 400 / 600 / 800 | 600 |
| 64 | 256 | 512 | 512 / 768 / 1024 | 768 |

- High is longer and low shorter than nominal by about 17 to 24 µs (U, 125 kHz, both from T5577 tags):

| N | low, 1 half | low, 2 halves | high, 1 half | high, 2 halves |
|---|---|---|---|---|
| 32 | 106 to 109 | 238 to 239.5 | 145 to 149 | 272 to 273.5 |
| 40 | 135 (129 to 142) | 297 (293.5 to 301) | 183 (177.5 to 189.5) | 342 (337.5 to 345.5) |

- **SID**: the terminator of `lf_125k.md` section 5, `H L H H H L H H`, comes once per pass, before the first block. One pass is
  the data plus 4 bits. **GID**: the data follow each other without any mark.

### Reading

What OpenKey already has for the answers of a T5577 is enough: distance rising to rising, with and without terminator.

1. Find N: histogram of the distances rising to rising. The smallest group is one bit. Borders between 32, 40, 50, 64: 288, 360, 456 µs (S).
2. With terminator: the bits from one terminator to the next are the content. Length a multiple of 32 bits, else the pass is bad.
3. Without: collect bits, find the shortest repeat among 32, 64, 96, 128, 160, 192, 224 bits. Take at least two passes of the longest one, 448 bits:
   57 ms at N = 32, 115 ms at N = 64 (S).
4. Read twice and compare. There is no checksum.

- **Without a terminator the start is unknown.** The bytes come out rotated by any number of bits. Two reads of one tag may differ; compare all rotations.
  For showing it, a fixed choice such as the smallest number of all rotations makes reads equal.
- Written back rotated, the tag sends the same endless stream. For a reader without a start mark it is the same tag (S).
- Refuse a content of all equal bits: the reference firmware saw `FF FF FF FF` as a false hit when a GID 32 tag lay badly and was read with the limits for 40 (U).
- Order: EM4100, HID, FDX-B first, then N = 64, 50, 40, 32. An FDX-B tag passes for a GID 40 if GID is tried first (U). An EM4100 tag is also a valid
  GID 64 with 8 bytes (S).
- PB3 in the reference firmware while reading: low for 32 and 50, high for 40 and 64, the same for SID and GID (W). No reason is known; probably it does not matter (?).
- 100 ms from carrier on to the first read (W).

Limits of the reference firmware in µs, as a hint only (W). Measured from the middle edge of a bit to the next edge:

| N | SID half | SID full | SID long high of the terminator | GID half | GID full |
|---|---|---|---|---|---|
| 32 | 78 to 178 | 206 to 306 | 325 to 450 | 78 to 178 | 206 to 306 |
| 40 | 80 to 240 | 240 to 400 | 400 to 560 | 110 to 210 | 270 to 370 |
| 50 | 100 to 300 | 300 to 500 | 500 to 700 | 150 to 250 | 350 to 450 |
| 64 | 150 to 400 | 400 to 600 | 668 to 868 | 206 to 306 | 462 to 562 |

No edge for 900 µs: no tag.

**A better way for a T5577 without password:** read block 0 with the 6-bit command. It tells the coding, N, the number of blocks and the terminator. Then
read blocks 1 to n one by one: that gives the content without rotation.

### T5577 settings

Block 0 = `00`, N code × 4, `80`, last byte. Data in blocks 1 to n, 4 bytes each.

| N | second byte | | last byte | |
|---|---|---|---|---|
| 32 | `08` | | number of blocks × 32 | `20`, `40`, `60`, `80`, `A0`, `C0`, `E0` |
| 40 | `0C` | | + `08` | with terminator: SID |
| 50 | `10` | | + `10` | password mode: never set it |
| 64 | `14` | | | |

- The reference firmware and the maker write `8C` as the third byte. The `0C` sits in the field for the PSK carrier and means nothing for Manchester (D). `80` is what others use (P).
- The reference firmware allows up to 6 blocks (24 bytes) for writing and 20 for reading (W). The chip has 7 if no password is used (D).
- Always written at 125 kHz with the times of `lf_125k.md`. Data blocks first, block 0 last, then read back.
- With a password from the maker: `19920427`, see `lf_125k.md`.

Field map of block 0, bit 0 = the last bit sent (P, agrees with D):

| bits | meaning |
|---|---|
| 18 to 20 | periods per bit: 0 = 8, 1 = 16, 2 = 32, 3 = 40, 4 = 50, 5 = 64, 6 = 100, 7 = 128 |
| 12 to 16 | coding: 0 direct, 1 to 3 PSK, 4 FSK1, 5 FSK2, 6 FSK1a, 7 FSK2a, `08` Manchester, `10` biphase, `18` differential biphase |
| 10, 11 | carrier for PSK: 2, 4 or 8 periods |
| 5 to 7 | number of blocks sent |
| 4 | password mode |
| 3 | sequence terminator |
| 0 | start-up delay |

### Test values

Written to one T5577 and read back at 125 kHz, 6 reads each (U). The words are invented.

| setting | block 0 | content | read |
|---|---|---|---|
| SID 32 | `00 08 80 28` | `C0DE1234` | the same |
| SID 40 | `00 0C 80 48` | `0F1E2D3C4B5A6978` | the same |
| SID 50 | `00 10 80 48` | `4433221100FFEEDD` | the same |
| SID 64 | `00 14 80 48` | `5566778899AABBCC` | the same |
| GID 32 | `00 08 80 20` | `11223344` | `D104488C`, 22 bits further |
| GID 40 | `00 0C 80 40` | `A1B2C3D4E5F60718` | `C0E31436587A9CBE` (45) five times, `FB038C50D961EA72` (39) once |
| GID 50 | `00 10 80 40` | `1122334455667799` | `D115599DE644488C` (22), `8AACCEF322244668` (29), `88CD115599DE6444` (10) |
| GID 64 | `00 14 80 40` | `1122334455667788` | `B33BC4089119A22A`, 39 bits further |

(On the unit the third byte was `8C`.) "n bits further" = rotated left by n.

One pass of SID 32 `C0DE1234` in half bits, from the first bit of the word, 72 in all (S; 60 of them agree with a capture, U):

```
H1 L1 H1 L2 H1 L1 H1 L1 H1 L1 H1 L1 H1 L1 H2 L1 H1 L2 H2 L1 H1 L1 H1 L1 H1 L2 H1 L1 H1 L1 H1 L1 H2 L2 H1 L1 H2 L2
H1 L1 H1 L1 H2 L1 H1 L2 H2 L2 H1 L1 H2 L1 H3 L1 H2
```

The last `H2` is the end of the terminator and joins the `H1` of the next pass: together `H3`.

Measured, in µs, starting with a low (U):

- GID 32: 104 150.5 104 274.5 237.5 150 104 150 105 149 106 148 107 272.5 239 148.5 105.5 148.5 106.5 273 238.5 149 105 274.5 237.5 149.5
- SID 32: 104.5 143.5 111 143.5 111.5 143.5 111.5 143 112 268.5 114.5 141 243 269.5 112 143.5 111.5 143 112 143 240.5 147 107 147 108 146.5

## 3. HID

Read on a unit from a Proxmark3 that simulated the test value (U); not yet from a real card. The format is public (P).

### Signal

The level at PB5 changes all the time. The information is the length of one full wave, low plus high:

| bit | one wave | at 125 kHz | waves per bit | sure |
|---|---|---|---|---|
| 0 | 8 carrier periods | 64 µs | 6.25 | D, P |
| 1 | 10 carrier periods | 80 µs | 5 | D, P |

- One bit = 50 periods = 400 µs. The whole frame of 96 bits: 38.4 ms.
- Border at 72 µs, rising to rising (S). The reference firmware accepts 40.5 to 68 µs as 0 and 69 to 99.5 µs as 1 (V).
- Number of equal waves → number of equal bits (V, fits the nominal values):

| | 1 bit | 2 bits | 3 bits | 4 bits |
|---|---|---|---|---|
| 0 (nominal 6.25, 12.5, 18.75) | up to 9 | 10 to 15 | 16 to 21 | 22 to 26 |
| 1 (nominal 5, 10, 15) | 3 to 7 | 8 to 12 | 13 to 17 | does not occur |

- Another way: add up the time of equal waves and divide by 400 µs, rounded (S).
- Carrier 125 kHz, all switches high, PB4 low, 100 ms (V). PB3 high or low makes no difference: 25 good frames in 1 s, waves of 64 and 79 µs on average, both ways (U).

### Frame, 96 bits

| bits | content |
|---|---|
| 8 | start `00011101`. Three equal bits never occur in the rest |
| 88 | 44 data bits, each as two: 0 → `01`, 1 → `10` |

- Accept only: start found, all 44 pairs `01` or `10`, two passes equal. No checksum of its own.
- The reference firmware starts at the three 1s, so its 12 bytes begin with `EA`: the public form rotated left by 3 bits. On a T5577 both send the same.
- The meaning of the 44 bits depends on the card format. Common is 26 bits (H10301): a marker 1 in bit 37, a marker 1 in bit 26, then bit 25 even
  parity over bits 24 to 13, bits 24 to 17 facility, bits 16 to 1 card number, bit 0 odd parity over bits 12 to 1 (P).
- To copy, only the 96 bits matter. Show the 44 bits as 11 hex digits; decode the 26-bit form only if marker and both parities are right.
- Longer cards have 192 bits (P). The reference firmware cannot read them. They do not fit a T5577 in password mode, but in blocks 1 to 6 without one (S).
- AWID, Paradox, Pyramid, ioProx use the same two frequencies with other frames (P); ioProx has 64 periods per bit. The reference firmware knows none of them.

### T5577

Block 0 `00 10 70 60`: 50 periods per bit, FSK2a, 3 blocks, no terminator (P). Blocks 1 to 3 = the 96 bits. The maker sets password mode too, `00 10 70 70` (V).

### Test value

Facility 118, card 1603, 26 bits. Invented numbers of the public default (P, S):

| step | value |
|---|---|
| 44 bits | `02006EC0C86` |
| blocks 1 to 3 | `1D555955` `5569A9A5` `55A59569` |
| the same as the reference firmware would show it | `EAAACAAA` `AB4D4D2A` `AD2CAB48` |

## 4. FDX-B

### Signal

- Carrier 134.2 kHz: reload 625, compare 313, PC11 low, the other switches and PB3 high. The real carrier is 134.185 kHz (S).
- **PB4 must be high.** With PB4 low PB5 gave nothing (U).
- 100 ms, then collect edges (W).
- One bit = 32 carrier periods = 238.5 µs. The level changes at **every** bit border. A **0** has one more change in the middle, a 1 has not:

| distance from any edge to the next | meaning |
|---|---|
| about 238 µs | one 1 |
| two of about 119 µs | one 0 |

- Border at 179 to 180 µs. The measured distances form two clean groups at 119 and 238 µs (U).
- Polarity does not matter.
- A single short one between two long ones is a lost edge: skip it and go on.
- One frame takes 30.5 ms. 512 distances always hold a whole frame (S); the reference firmware collects them first and decodes then. No edge for about 370 µs ends the collection.

### Frame, 128 bits

`00000000001`, then 13 groups of 8 data bits and a `1`. So ten 0 in a row occur only at the start.

| group | data | |
|---|---|---|
| 1 to 8 | 64 bits of the number | **lowest bit first** |
| 9, 10 | CRC, 16 bits | lowest bit first |
| 11 to 13 | 24 application bits, for example temperature | lowest bit first; 0 on most tags |

The 64 bits:

| bits | content |
|---|---|
| 0 to 37 | national number |
| 38 to 47 | country, 3 digits; 900 to 998 = a maker instead of a country, 999 = test (P) |
| 48 | 1 = the application bits are used |
| 49 to 62 | reserved |
| 63 | 1 = animal |

- **CRC-16**: start `0000`, polynomial `1021` reflected (`8408`), no final change; known as KERMIT (P). Over the 8 bytes of the number, byte 0 = bits 0 to 7.
  It was checked on a real tag (U).
- CRC over the number **and** the received CRC, low byte first, is `0000` (S).
- Accept only: start, all 13 fixed `1`, CRC. The start alone is not enough.
- Shown as printed on tags: country 3 digits, national number 12 digits with leading zeros.
- Read 5 of 5, number equal to the printed one (U). Country codes missing in public lists do occur: show the number anyway.

### T5577

- Block 0 **`00 09 80 80`**: 32 periods per bit, differential biphase, 4 blocks. On this chip that means "a 0 has the additional change" (D).
- Blocks 1 to 4 = the 128 bits. Keep the application bits, they are not covered by the CRC.
- Write at **125 kHz** with the normal times. The chip divides whatever carrier it gets, so it sends FDX-B at 134.2 kHz afterwards.
- Data blocks first, block 0 last, 20 ms after each. Then read back at 134.2 kHz and compare the number and the application bits.
- Done with a real tag: the copy gave the same number (U). A Proxmark3 names the setting "BIPHASEa, RF/32, inverted" (U).
- Do not take Proxmark's other value `90 3F 00 82` for this: it uses the extended mode of the chip and was not tried.

### Test value

Invented: country 999 (test), number 123456789012, animal, no application bits (S, builder checked against a copy that a reader accepted):

| step | value |
|---|---|
| shown | `999` `123456789012` |
| 64-bit number | `8000F9DCBE991A14` |
| bytes for the CRC | `14 1A 99 BE DC F9 00 80` |
| CRC | `B70B` |
| blocks 1 to 4 | `0025158C` `CDF6779F` `80407A1E` `D8040201` |

Distances in half bits, 206 in all, sum 256, from the start of the frame:

```
1111111111 1111111111 2111121121 1111121121 1221111112 2111122111 1221122222 1122111122 2112222111 1222222111 1111111111
1112111111 1111111122 2211211111 1112222112 2112211111 1111111111 1211111111 1111111121 1111111111 111112
```

For a PC test: short distances 119, long 238 µs, ±10 µs, start in the middle of a frame, one wrong bit, one lost edge.

## 5. Not known, cheap to find out

| question | how |
|---|---|
| do low and high waves of HID differ in length | histogram of low, high and rising to rising |
| does PB3 matter for SID and GID | 20 reads each way |
| does FDX-B need PB3 high | the same |
| do real tags with 8, 16, 100 or 128 periods per bit exist here | histogram of an unknown tag |

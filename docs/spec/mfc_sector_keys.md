# Mifare Classic source cards with a key per sector calculated from the UID

Written by the reference session. Some source cards may have keys that are calculated from their UID and the
sector number. This text is about **reading** such cards. It has nothing to do with the blanks in
`ql88_huid.md`; the calculation is a different one.

How sure a fact is:

| mark | meaning |
|---|---|
| **S** | public standard or data sheet (ISO 14443-A, MF1S50), or arithmetic |
| **V** | only seen in the reference firmware, never confirmed with a card |
| **?** | guess or uncertain; the text says why |

**The calculation and all its constants come only from the vendor's program.** No public source was
found, and no key in the public lists of Proxmark3 (Iceman), Flipper Zero and MifareClassicTool fits
it. Which system uses such cards is not known.

There is no fixed key or password: UID and sector number are the only input, so no key has to be
stored.

All byte values are hexadecimal.

## 1. Overview

| property | value | sure |
|---|---|---|
| card | Mifare Classic with 16 sectors | V |
| input | four UID bytes, sector number | V |
| key slot | key A and key B of a sector are the same | V |
| sectors | 0 to 15 | V |
| difference between sectors | only the last key byte, it rises by 1 per sector | V |

For cards with other sizes the reference firmware has no rule of its own for the sectors from 16 up.

## 2. The key

### 2.1 Input

- U0 to U3: the **first four bytes** of the UID, in the order they are read.
- s: the sector number, 0 to 15.
- K0 to K5: the key, K0 is sent first.

| UID | U0 to U3 | sure |
|---|---|---|
| 4 bytes | the whole UID | V |
| 7 bytes, numbered 1 to 7 in the order they are read | bytes 1, 2, 3, 4 | V, but see below |

The cascade tag `88` is not part of the UID and is not counted.

For 7-byte UIDs this is the other end of the UID than in section 10 of `ql88_huid.md`. The reference firmware makes no
difference between the two UID lengths here, so this may not be intended for 7-byte UIDs at all (?).
Bytes 4 to 7 are worth a second try (?). The login itself always uses bytes 4 to 7 (V).

### 2.2 Two constants that depend on U0

| U0 | P | Q |
|---|---|---|
| `00` to `55` | `43` | `A5` |
| `56` to `AA` | `7B` | `C2` |
| `AB` to `FF` | `2D` | `B6` |

### 2.3 Two 24-bit numbers

⊕ is XOR. Sums are taken modulo 256. Each number has three bytes, the left one is the most
significant.

| | left byte | middle byte | right byte |
|---|---|---|---|
| X | U1 ⊕ `D2` | U3 + P | U0 ⊕ `34` |
| Y | low digit of U2, low digit of U3 | U0 + Q | high digit of U3, high digit of U2 |

"Digit" is a hexadecimal digit, 4 bits. Example: U2 = `BE`, U3 = `EF` give the left byte `EF` and the
right byte `EB`.

From these:

- X' = X rotated left by 5 bits, within 24 bits
- Y' = (Y rotated right by 3 bits, within 24 bits) ⊕ `160068`

### 2.4 Key bytes

Write X' as six hexadecimal digits x1 to x6 and Y' as y1 to y6, the most significant first.

| key byte | value |
|---|---|
| K0 | x5 x6, AND `A7` |
| K1 | x3 y2 |
| K2 | x2 y4 |
| K3 | y1 x4 |
| K4 | y3 x1 |
| K5 | (y5 y6, OR `4C`) − 1 + s, modulo 256 |

"x3 y2" is the byte with the high digit x3 and the low digit y2.

## 3. Recognising such a card from keys that were found

Compare with the calculated keys. A single found key that equals the calculated one for its sector is
enough: all 48 bits match by chance practically never (S).

Without calculating anything, these signs all hold for such a card (S, from section 2):

- key A and key B of each sector are equal;
- K0 to K4 are the same in all sectors;
- K5 minus the sector number is the same in all sectors, modulo 256;
- K0 AND `58` = `00`;
- (K5 − s + 1) AND `4C` = `4C`.

One more possible sign (?): the vendor's PC program has the same calculation and puts the access bytes
`08 77 8F 00` next to these keys. They mean: data blocks 1 1 0, read with A or B, written with B only;
trailer 0 1 1, changed with B only (S). Not seen on a card, so other access bytes do not rule a card
out.

If the first three hold but the calculated keys do not match, the card may belong to a related system
with other constants (?). Then the found pattern still helps: K0 to K4 from one sector and K5 counted up
give a candidate for every other sector.

## 4. When to try it

- After the well-known keys, the keys the user added and those already stored for this card, and before
  any key recovery. The reference firmware tries it before its general candidate list (V); nothing suggests that this order
  matters.
- Test first: calculate the key for one or two sectors that are still closed, and log in as key A and
  as key B. Do not test sector 0 alone: it often has a well-known key on cards whose other sectors do
  not (?). If nothing opens, skip the rest. That is at most four logins.
- If one opens, try the calculated keys as A and as B on all sectors that are still closed.
- After a refused login select the card again. Failed logins do not harm the card (S).
- Real cards may use the calculation for some sectors only, or for one key slot only (?). So a sector
  that refuses does not mean that the others will.

## 5. Copying

The copy gets the **same key bytes** as the source card, as part of the trailers. If the UID is copied
too, a reader that calculates the keys finds the right ones. If the UID of the copy is different, such
a reader will calculate other keys and refuse the copy (S). Tell the user so when the blank cannot
change its UID.

## 6. Test values

### 6.1 Calculation, sector 0

| UID | X | Y | X' | Y' | key for s = 0 |
|---|---|---|---|---|---|
| `01 02 03 04` | `D04735` | `34A600` | `08E6BA` | `1094A8` | `A2 E0 84 16 90 EB` |
| `60 AD BE EF` | `7F6A54` | `EF22EB` | `ED4A8F` | `6BE435` | `87 4B D4 6A EE 7C` |
| `DE AD BE EF` | `7F1CEA` | `EF94EB` | `E39D4F` | `6BF2F5` | `07 9B 32 6D FE FC` |
| `55 A0 B0 C0` | `720361` | `00FACB` | `406C2E` | `761F31` | `26 66 0F 7C 14 7C` |
| `56 A0 B0 C0` | `723B62` | `0018CB` | `476C4E` | `760371` | `06 66 73 7C 04 7C` |
| `AA A0 B0 C0` | `723B9E` | `006CCB` | `4773CE` | `760DF1` | `86 76 7D 73 04 FC` |
| `AB A0 B0 C0` | `72ED9F` | `0061CB` | `5DB3EE` | `760C51` | `A6 B6 DC 73 05 5C` |
| `04 11 22 33 44 55 66` | `C37630` | `23A932` | `6EC618` | `52754E` | `00 C2 E5 56 76 4D` |

The rows cover all three lines of 2.2 and their limits. In the last row only the first four of seven
bytes count.

### 6.2 All 16 sectors for the UID `01 02 03 04`

Key A and key B are the same.

| sector | key | sector | key |
|---|---|---|---|
| 0 | `A2 E0 84 16 90 EB` | 8 | `A2 E0 84 16 90 F3` |
| 1 | `A2 E0 84 16 90 EC` | 9 | `A2 E0 84 16 90 F4` |
| 2 | `A2 E0 84 16 90 ED` | 10 | `A2 E0 84 16 90 F5` |
| 3 | `A2 E0 84 16 90 EE` | 11 | `A2 E0 84 16 90 F6` |
| 4 | `A2 E0 84 16 90 EF` | 12 | `A2 E0 84 16 90 F7` |
| 5 | `A2 E0 84 16 90 F0` | 13 | `A2 E0 84 16 90 F8` |
| 6 | `A2 E0 84 16 90 F1` | 14 | `A2 E0 84 16 90 F9` |
| 7 | `A2 E0 84 16 90 F2` | 15 | `A2 E0 84 16 90 FA` |

K5 passes `FF` for some UIDs: `DE AD BE EF` has `FC` in sector 0, `FF` in sector 3 and `00` in sector 4.

There is no public example to compare with.

## 7. Unknown

1. Which system these cards belong to, and whether such cards still are in use. The vendor's firmware
   and PC program give no name either. The proof would be a card of a known system that opens with
   these keys.
2. Whether real cards use both key slots and all 16 sectors.
3. Whether 7-byte UIDs occur, and which four bytes count then.
4. Whether cards with more than 16 sectors continue the count.

Not yet confirmed, per source card with unknown keys: run the test of section 4 and note UID, ATQA, SAK
and result. For cards whose keys are already known, check the signs of section 3; this needs no card.

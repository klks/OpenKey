# QL88 and HUID: Mifare Classic blanks with a key calculated from the UID

Written by the reference session. Some blanks for Mifare Classic do not open with the factory key. Their key
A is calculated from their own UID and one fixed key. Without it they cannot be written.

"the reference firmware" is the original firmware of the CopyKEY X6. This file stands on its own; hints for OpenKey apply
to any other program as well.

How sure a fact is:

| mark | meaning |
|---|---|
| **S** | public standard or data sheet (ISO 14443-A, MF1S50), or arithmetic |
| **P** | public key lists of Proxmark3 (Iceman) and Flipper Zero, entries "QL88 diversified" |
| **V** | only seen in the reference firmware, never confirmed with a card |
| **?** | guess or uncertain; the text says why |

Only the tables "One unused QL88" and "One unused HUID" below were measured. The reference firmware shows no name for these blanks.

**The calculation in section 2 comes only from the vendor's program, but public keys agree with it.**
The public lists hold two keys marked "QL88 diversified" (P). Both fit the calculation with
`uid_key_ql88`; a random key fits with a chance of 1 in 65,536. So this kind is the QL88. The lists
give neither the calculation, the fixed key nor the UIDs. For `uid_key_huid` and
`uid_key_source_cards` no public key fits. The first is probably for the HUID; the cards of the second
are not known.

### QL88 and HUID in public sources

L = Lab401, "Know your magic cards"; M = Proxmark3 (Iceman), client and device source, facts only;
D = a message on the Iceman Discord. None of it was measured for this text.

| fact | source |
|---|---|
| QL88 tags were made for the CopyKEY X5, so that it refuses other blanks | L |
| 18 sectors, 4-byte UID | L, M |
| block 0 contains `88 98 00 20 00 00 00 F8`; L calls the `88` a SAK that is not used in the selection, and does not give the position | L |
| sector 17, counted from 0, holds a signature in blocks 69 and 70. Its keys are public: A `2612C6DE84CA`, B `707B11FC1481`. A login to block 68 with key B recognises a QL88 | L, M |
| the message puts the signature in "sector 16"; L calls sector 16 freely writable | D, L |
| sectors 0 to 15 have keys calculated from the UID, the same calculation as HUID | D |
| HUID: a CUID with calculated keys, related to QL88 | L, D |
| QL88 is in effect a CUID too. The copier sets access bits that forbid writing block 0 and cannot be changed again; that makes it one-time | D |

What follows (?):

- The kind called HUID in this file is **probably** the HUID: it is the other calculated blank in the reference firmware,
  and the reference firmware sets exactly the lock that D describes (4.1). No public HUID key was found to test this.
- If D is right, the lock comes from the writing device and not from the chip: without the access bits
  of 4.1 the UID would stay changeable. Some tags are sold as FUID, which would be a lock in the chip.
  Until one tag has been measured, treat the UID as writable **once**.
- The sign whether the UID can still be written are the access bits in block 3, which can be read
  after a login. The UID itself says nothing here: `AA 55 C3 96` is the factory UID of the USCUID kind
  of FUID, and QL88 tags have different UIDs from the start. The one HUID measured has it too.
- Sector 17 has public keys, so the public nested methods can recover the calculated key of a sample
  tag. With 2.3 that gives the fixed key by measurement.

All byte values are hexadecimal.

## 1. The two kinds

| | HUID | QL88 |
|---|---|---|
| fixed key, see 2.4 | `uid_key_huid` | `uid_key_ql88` |
| The reference firmware tries it for source cards with | 5, 16, 18 or 40 sectors | 18 sectors only |
| key slot | key A, the same for every sector | key A, the same for every sector |
| blocks written | all, block 0 included | 1 to 67; not block 0, not sector 17 |
| UID changed | yes, by a normal write of block 0 | not by this method, but see below |

All of this is V. Both fixed keys are 6 bytes long. The calculation is the same, only the fixed key
differs.

**The fixed key belongs to the blank, not to the source card.** the reference firmware chooses by the size of the source
only and never recognises the blank, so it refuses a QL88 for a 16-sector source (V). OpenKey should
test both fixed keys on the blank, whatever the source is.

What the reference firmware does with an 18-sector source (V, seen by running the vendor's program against simulated
blanks):

| the blank | result |
|---|---|
| the QL88 key opens sectors 0 to 16 | blocks 1 to 67 written, block 0 not, UID still reported as written |
| it opens 0 to 15, but not 16 | the QL88 method stops at block 64. The HUID method follows, gets in with the keys just written, writes block 0 and sets the lock of 4.1 |
| the same source is written a second time | block 0 is written with the source's access bits, if the blank allows it |

The second row is the order that D describes. Which row a real QL88 follows depends on the key of its
sector 16, which is not known.

18 sectors means a 1K card with sectors 16 and 17 added, blocks 64 to 71, each with 4 blocks and the
trailer in the last one (S for the layout).

### One unused QL88

Read with OpenKey, one sample tag, twice with the same result. Nothing was written.

| point | value |
|---|---|
| ATQA, SAK | `04 00`, `08` |
| size | 72 blocks, 18 sectors |
| sectors 0 to 16 | **factory key** `FFFFFFFFFFFF` as key A, access bits `FF 07 80`, data blocks empty |
| block 3 | allows writing block 0 (condition 000), so the UID is not locked |
| sector 17 | the two public keys as A and B; access bits `70 F0 F8`: read with either key, never written |
| block 68 | starts with the text `SBH111`; blocks 69 and 70 are filled |

- **The calculated key does not open an unused tag.** So at least this kind leaves the factory with ordinary keys, which
  agrees with D: the copier sets the calculated keys and the lock.
- Whether the calculation gives the keys of a used tag is not measured: no used tag is at hand.
- One tag only; others may differ.

### One unused HUID

One sample chip, sold as HUID and never written. Read with OpenKey: logins, reads and the wake-ups. Nothing was written.

| point | value |
|---|---|
| UID | `AA 55 C3 96`, the factory UID that public sources give for an unwritten FUID (`mifare_blanks.md`) |
| ATQA, SAK | `04 00`, `08` |
| block 0 | `AA 55 C3 96 AA 08 04 00` and 8 zeros |
| size | a login is answered up to block 71 and refused from block 72: 18 sectors |
| random numbers | weak, so nested works |
| sectors 0 to 15 | **factory key** `FFFFFFFFFFFF` as A and B, access bits `FF 07 80`, data blocks empty |
| block 3 | allows writing block 0 (condition 000) |
| sectors 16, 17 | key A `001100000000`, key B `000000001100`, found by nested. The login works, **every read is refused** with either key, the trailers included |
| calculated keys | `11DB2409800E` (`uid_key_huid`) and `663535B22AC2` (`uid_key_ql88`) refused in sectors 0 and 16 |
| public keys of sector 17 of a QL88 | refused |
| wake-ups `40` `43` and `20` `23`; login `80 00`; RATS | no answer; no answer; refused with `4` |

- As with the QL88, the calculated key does not open an unused chip. `uid_key_huid` is still not confirmed by any chip.
- By its UID, the factory keys and the missing wake-up it looks like an unwritten FUID of the newer kind (`mifare_blanks.md`), so expect
  that the UID can be written **once** (S). Not tried.
- Whether every HUID comes with this UID is not known. If so, the calculated key would be the same for all unused ones.
- Sectors 16 and 17, also with a Proxmark: the login is complete (the chip's own answer is right), then every read is refused
  with `4`, the same code as for a block of another sector or one that does not exist. The chip has no other way in: `62` to `6F`
  are refused as login commands on blocks 0, 64 and 68.
- With valid access bits key A can always read the access bits of a trailer (S, MF1S50). So these two trailers probably hold
  **contradicting access bits**, which close a sector for good, or the chip hides both sectors. Their content cannot be read, and is
  not needed for a copy of a 16-sector card.

## 2. The key

### 2.1 Input

- U0 to U3: the four UID bytes of the **blank that lies on the reader now**, in the order they are
  read. Not the UID that is to be written.
- F0 to F5: the fixed key, F0 is the first byte in 2.4.
- K0 to K5: the resulting key A, K0 is sent first.

Only cards with a 4-byte UID are treated this way (V).

Six input bytes: M0 = U0, M1 = U1, M2 = U2, M3 = U3, M4 = U0 ⊕ U1 ⊕ U2 ⊕ U3 (the BCC of the UID),
M5 = `00`. ⊕ is XOR.

### 2.2 Bit exchange

Each input byte has its bits put in another order. The table says which input bit goes to each place
of the result; bit 7 is the most significant.

| used for | result bit 7 | 6 | 5 | 4 | 3 | 2 | 1 | 0 |
|---|---|---|---|---|---|---|---|---|
| P0 and P4 | 6 | 7 | 4 | 5 | 2 | 3 | 0 | 1 |
| P1 | 6 | 4 | 2 | 0 | 7 | 5 | 3 | 1 |
| P2, P3 and P5 | 7 | 2 | 1 | 0 | 3 | 6 | 5 | 4 |

Rows 1 and 3 undo themselves when applied twice. To undo row 2:

| | result bit 7 | 6 | 5 | 4 | 3 | 2 | 1 | 0 |
|---|---|---|---|---|---|---|---|---|
| P1, backwards | 3 | 7 | 2 | 6 | 1 | 5 | 0 | 4 |

Examples:

| input | P0, P4 | P1 | P2, P3, P5 |
|---|---|---|---|
| `01` | `02` | `10` | `10` |
| `02` | `01` | `01` | `20` |
| `04` | `08` | `20` | `40` |
| `10` | `20` | `40` | `01` |
| `80` | `40` | `08` | `80` |
| `3C` | `3C` | `66` | `4B` |

### 2.3 Relations

With T_n = P_n(M_n) ⊕ F_n, for n = 0 to 5:

K_n = T_0 ⊕ T_1 ⊕ … ⊕ T_n

So K0 = T0, and each further key byte is the one before it ⊕ T_n.

**Backwards**, with K_-1 = `00`:

| known | wanted | relation |
|---|---|---|
| key and fixed key | UID | M_n = P_n backwards of (K_n ⊕ K_(n−1) ⊕ F_n), for n = 0 to 3 |
| key and UID | **fixed key** | F_n = K_n ⊕ K_(n−1) ⊕ P_n(M_n) |

Two results of this (S):

- **One blank is enough to find the fixed key.** If its key A is recovered with the usual public
  methods, the second relation gives all six bytes. The fixed key then comes from a measurement. A
  second blank of the same kind must give the same six bytes, which proves the calculation too.
- For every blank of one kind K4 ⊕ K5 = F5, the same value. This shows whether two blanks belong
  together, without knowing anything else.

### 2.4 The fixed keys

Found only in the vendor's program; no public list has them. Two public keys agree with the second one.

| name | F0 to F5 | for |
|---|---|---|
| `uid_key_huid` | `44 3A 4B CC DC 8E` | blanks, probably HUID |
| `uid_key_ql88` | `33 A3 B4 66 CD E8` | blanks, QL88 |
| `uid_key_source_cards` | `15 85 92 81 29 05` | source cards, section 10 |

## 3. Detecting

Select the card, calculate the key, log in to sector 0 with it as key A. If the card accepts, it is
such a blank: a wrong key passes with a chance of about 1 in 2^32 or less (S). Then try the second
fixed key in the same way.

A QL88 can also be recognised by a login to block 68 with the public key B of sector 17 (M). That
works when its other keys have been changed too.

- The reference firmware does no separate detection. It simply tries to write (V). Logging in first is better, because
  it changes nothing on the card.
- After a refused login the card must be selected again (S).
- Mifare Classic has no counter for wrong keys. Failed logins do not harm or lock it (S). Clone chips
  are not known to differ (?).
- The factory key should be tried first. If it opens sector 0, the card can be written like an ordinary
  one, but it may still be a QL88: L reads block 0 of a QL88 with the factory key.

## 4. Writing

Only standard commands (V, S): select, log in with `60` + block (key A) or `61` + block (key B), write
with `A0` + block + CRC, 4-bit acknowledge `A`, 16 bytes + CRC, acknowledge `A`. No wake-up command.

Facts that decide the order:

- The key belongs to the UID the blank had **before**. Calculate it once, and store or show the old
  UID and key before the first write.
- The trailer of a sector ends the validity of the calculated key in that sector. Write it last in
  its sector.
- Once block 0 is written, the card answers with the new UID at the next selection. The remaining
  sectors still have the key from the old UID (?: follows from the way the key is made; not tried).
- The UID used in the login itself is always the one the card answers with now (S).
- A card that was written before has the keys of its earlier content. The reference firmware therefore also tries the
  keys of the source card, B before A (V). That only helps when the same source is written again.

Proposed order (?): all sectors from 1 up, each with its trailer last; then blocks 1 and 2, block 0,
and the trailer of sector 0. Then an interruption leaves the old UID in place for as long as possible.

### 4.1 The access bits of sector 0

For the HUID, the reference firmware changes the access bits in block 3 before writing it, if block 0 was written (V):

| block of sector 0 | access condition | effect (S) |
|---|---|---|
| 0 | C1 C2 C3 = 0 1 0 | can be read with both keys, **never written again** |
| 1 and 2 | as in the source card | |
| 3 | 0 0 0 | keys can be changed with key A; **access bits can never be changed again** |

With open source access bits the bytes 6 to 8 of block 3 become `EF 0F 01`. When only a UID is written
and no data, the reference firmware writes the factory key in all 16 trailers, with `EF 0F 01 69` in block 3 and
`FF 07 80 69` in the others (V).

**So the reference firmware fixes the UID of these blanks for good, if they obey the access bits for block 0.** Whether
they do, and whether they need this to be accepted by some readers, is unknown. For OpenKey this should
be a separate question to the user, never part of a normal clone. Without it, block 3 is written like
any other trailer.

For the QL88 the access bits are written as they are in the source card (V).

## 5. Checking

The reference firmware only counts acknowledged writes; it does not read back (V). For the QL88 it can report the UID as
written although block 0 was not touched, see section 1 (V). Do this instead (?):

1. Field off and on, select: is the UID the wanted one?
2. Log in to every sector with the key A and key B that were written.
3. Read all blocks that the access bits allow and compare. Key A always reads as zeros (S), and key B
   too, where the access bits do not make it readable.

For the QL88, compare the UID of blank and source **before** writing, and say so if they differ.

## 6. Risks

| risk | how bad | how to avoid |
|---|---|---|
| failed login | none (S) | |
| old UID forgotten after block 0 was changed and the write was interrupted | the remaining sectors have a key that can no longer be calculated from the card; recovering it needs the usual attacks | store old UID and key first |
| block 0 of a tag sold as FUID | the UID is probably fixed for good after the first write, right or wrong (?) | read the access bits of block 3 first; write and check all other data first; block 0 last, once, after a separate question |
| wrong BCC in block 0 | the card may never be selectable again (S) | check BCC = U0 ⊕ U1 ⊕ U2 ⊕ U3 before sending |
| wrong or inconsistent access bits | the sector is locked for good (S) | check every trailer: each access bit is stored twice, once inverted |
| access bits of 4.1 | UID fixed for good | leave out, or ask |
| keys of the source not known when the trailer is written | sector cannot be opened later | write no trailer with unknown keys |
| card that is not a blank | an original card with this key accepts data, but its block 0 cannot be written | the user confirms before the first write |

## 7. When to try them in a clone

- **Login test:** any time after the factory key was refused. It is quick and harmless.
- **Writing:** only after that test has passed.
- The reference firmware tries both kinds last, after all wake-up commands and after the factory key, QL88 before
  HUID (V). Nothing suggests that the order matters once there is a login test.
- If a source card has 18 sectors and both fixed keys are refused, fall back to the normal advice for
  such cards.

## 8. Test values

Made-up fixed key, not a real one: F = `10 32 54 76 98 BA`.

| UID | M0 to M5 | after the bit exchange | key A |
|---|---|---|---|
| `01 02 03 04` | `01 02 03 04 04 00` | `02 01 30 40 08 00` | `12 21 45 73 E3 59` |
| `DE AD BE EF` | `DE AD BE EF 22 00` | `ED 3E EB FE 11 00` | `FD F1 4E C6 4F F5` |
| `AA 55 C3 96` | `AA 55 C3 96 AA 00` | `55 F0 B4 E1 55 00` | `45 87 67 F0 3D 87` |
| `04 A1 B2 C3` | `04 A1 B2 C3 D4 00` | `08 1C A3 B4 E8 00` | `18 36 C1 03 73 C9` |
| `00 00 00 00` | `00 00 00 00 00 00` | `00 00 00 00 00 00` | `10 22 76 00 98 22` |

In every row K4 ⊕ K5 = `BA` = F5. Each row must also give F back from UID and key, and the UID back
from key and F.

These values test a program against this text only.

### 8.1 With the real fixed keys

The first two keys are the public "QL88 diversified" ones. The lists do not give their UIDs; these are
calculated backwards with 2.3. That M4 comes out as the right BCC and M5 as `00` both times is the
proof that calculation and fixed key are right.

| fixed key | UID | key A | from |
|---|---|---|---|
| `uid_key_ql88` | `30 93 3C 61` | `03 F9 06 76 46 AE` | public key |
| `uid_key_ql88` | `20 59 32 61` | `23 52 C5 B5 6D 85` | public key |
| `uid_key_ql88` | `01 02 03 04` | `31 93 17 31 F4 1C` | calculated |
| `uid_key_huid` | `01 02 03 04` | `46 7D 06 8A 5E D0` | calculated |
| `uid_key_source_cards` | `01 02 03 04` | `17 93 31 F0 D1 D4` | calculated |

## 9. Not yet confirmed

1. Is there such a blank at all? Every blank that refuses the factory key: note UID, ATQA, SAK and
   the number of sectors.
2. Login test with both fixed keys. Changes nothing.
3. If both are refused: recover key A of two blanks and check K4 ⊕ K5. If equal, calculate F with 2.3.
4. The access bits of the untouched blank: read block 3 and note them before writing.
5. On a QL88, before any write: which key opens each of the sectors 0, 16 and 17? Try the calculated
   key, the factory key, the two public keys of sector 17 and, for 16 and 17, an all-zero key: the reference firmware tries
   that one when it resets a used blank (V). Note the access bits of blocks 3, 67 and 71.
6. Write one blank with data that is not needed, without 4.1 and **without block 0**. Read it back.
7. Only with a tag that can be given up: write block 0. Is the UID changed? Can it be changed a second
   time? On a tag sold as FUID expect that it cannot.

## 10. The same calculation for source cards

This section is about **reading**. Some source cards may have keys made with the calculation of section
2 and a third fixed key, `uid_key_source_cards` in 2.4. The reference firmware tries the result as one more
candidate when it looks for the keys of a card (V). Which cards have such a key is not known.

### 10.1 Differences from section 2

| | section 2, blanks | source cards |
|---|---|---|
| fixed key | `uid_key_huid`, `uid_key_ql88` | `uid_key_source_cards` |
| UID | of the blank, 4 bytes only | of the source card, 4 or 7 bytes |
| U0 to U3 | the whole UID | the **last four bytes** of the UID |
| key slot | A | A and B are both tried |
| sectors | all | every sector whose key is still missing |

All V. Bit exchange, relations and byte order are the same, only F differs. The result does not depend
on the sector: one card gives one candidate.

The last four bytes:

| UID | U0 to U3 |
|---|---|
| 4 bytes | all four, so nothing changes against section 2 |
| 7 bytes, numbered 1 to 7 in the order they are read | bytes 4, 5, 6, 7 |

The cascade tag `88` is not part of the UID and is not counted. For a 7-byte UID the four bytes are
those of the second selection step, and M4 is the BCC of that step (S). The reference firmware uses the same four bytes in
the login itself (V).

### 10.2 When to try it

- After the well-known keys, the keys the user added and the keys already found on this card, and
  before any key recovery. It is one more login per missing key and changes nothing on the card. The reference firmware
  also has it as the last entry of its candidate list (V).
- Try it as key A and as key B on every sector that is still closed. Whether real cards use it in one
  slot or in both is unknown (?).
- After a refused login select the card again, as in section 3.
- If it opens a sector, treat it as any other key that was found: use it to read, and write it to the
  copy as part of the trailer. The copy needs the **same key bytes**, not a key calculated again from
  the UID of the blank. If the UID is copied too, both are equal anyway (S).

If keys of a source card were found in another way, the second relation of 2.3 shows whether they
belong to this kind: calculate F from key and last four UID bytes for two cards. The same F twice means
yes, and a new fixed key can be found like this too (S).

### 10.3 Test values

Same made-up fixed key as in section 8: F = `10 32 54 76 98 BA`.

| UID | M0 to M5 | after the bit exchange | key |
|---|---|---|---|
| `DE AD BE EF` | `DE AD BE EF 22 00` | `ED 3E EB FE 11 00` | `FD F1 4E C6 4F F5` |
| `04 11 22 33 44 55 66` | `33 44 55 66 44 00` | `33 A0 55 66 88 00` | `23 B1 B0 A0 B0 0A` |
| `04 DE AD 01 02 03 04` | `01 02 03 04 04 00` | `02 01 30 40 08 00` | `12 21 45 73 E3 59` |

The third row gives the same key as `01 02 03 04` in section 8, because only the last four bytes count.

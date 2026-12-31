# Mifare Classic blanks with a changeable UID

Compiled from a description by the reference session. QL88 and HUID: `ql88_huid.md`.

| mark | meaning |
|---|---|
| **P** | public: Proxmark3 (Iceman), `doc/magic_cards_notes.md`; in the P sections below also `include/protocols.h`, `armsrc/mifarecmd.c`, `armsrc/mifareutil.c`, `client/src/cmdhfmf.c` |
| **V** | only seen in the maker's program and the reference firmware, which do the same here |
| **S** | arithmetic or conclusion |

**No write to any of these blanks by the reference firmware on hardware is on record.** All values hexadecimal; "+ CRC" is the CRC of ISO 14443-A.

## Kinds

| kind | UID changes by | how often | sign without writing |
|---|---|---|---|
| Gen1a, "UID" | wake-up `40` (7 bits), `43` (8 bits, no CRC), each answered `A`; then `A0` block + CRC without login | always | it answers `40`, a command that is not part of the standard (P) |
| Gen1b | `40` alone, then as above | always | as above (P) |
| Gen2, CUID | login and an ordinary write of block 0 | always | none (V) |
| USCUID, UFUID, PFUID, older FUID | wake-up `20` (7 bits), `23`, or `40`, `43`, depending on their settings | until sealed | a settings page, `E0 00` + CRC after the wake-up (P) |
| FUID, newer | an ordinary write of block 0 | **once** | UID is still `AA 55 C3 96` (P) |
| M+ | login with key A `FF..FF` to block 3, ordinary write of block 0; 18 sectors | always | block 255 with the first mark, see below (V, U) |
| M+7B | the same; 7-byte UID | always | block 255 with the second mark (V, U) |
| "M1-7B", a USCUID set up for 7-byte UIDs | wake-up `20`, `23`, then `A8 00` + CRC and 16 bytes | always | settings page with `01 02 01` in bytes 3 to 5 (V, P) |
| Gen4, "ultimate" | commands `CF` + password | always | settings by `CF 00000000 C6` + CRC (P) |

**U**: seen on one M+ and one M+7B with an OpenKey unit, by reading only.

- Block 255 of M+ and M+7B: read with `30 FF` after a login to block 3 (key A `FF..FF`, else key B `FF..FF`); the answer is 16 bytes (V, U).
  - Byte 1 is a CRC-8 over bytes 0, 2 and 3: polynomial 07, start 33, highest bit first, no final XOR (V). Bytes 0, 2, 3: meaning unknown (?).
  - Bytes 4 to 11 are zero; 12 to 15 are the mark: `20 60 A5 69` for M+, `20 40 A5 69` for M+7B (V, U).
  - the reference firmware never writes block 255 (V).
- 18 sectors: 16 and 17 are blocks 64 to 67 and 68 to 71, used like any other sector (V, U). Both blanks came with all 72 blocks empty and keys `FF..FF` (U).
- Block 0 as the blanks came, after the UID: M+ BCC, then `88 04 00 88 98 00 20 00 00 00 F8`; M+7B `88 44 00 C8 20 00 00 00 00`. They answer SAK `08`,
  ATQA `0004` and `0044` (U).
- Block 0 as the reference firmware writes it: 4-byte UID, BCC, SAK, ATQA in the order received, zeros; 7-byte UID, SAK, ATQA, zeros, no BCC. SAK and ATQA of the original (V).
- Whether an M+ keeps to access bits that make its block 0 read only: unknown (?).
- "M1-7B", the 16 bytes: `88` U0 U1 U2 BCC1 `04` U3 U4 U5 U6 BCC2 SAK `00 00 00 00` (V).
- On some faulty Gen4 cards the question for the settings changes them (P).

## Commands that must never be sent

| command | effect |
|---|---|
| `40`, then `41` | erases a Gen1a card (P) |
| `F0`, `F1`, `F6`, `F8`, `F9`, `FE` after a wake-up | erase a USCUID (P) |
| `E1 00` with the settings `85 00 .. 08` | switches the wake-up off for good: the "seal" (P) |

- Many blanks accept a block 0 with a wrong check byte and are then unusable for many readers. Check before sending (P).
- According to P the wake-ups `40`/`43` and `20`/`23` change nothing by themselves.

## What the maker's program does (V)

- WRITE starts without a question and without looking at the blank. It tries every way blindly: `40`/`43`, `20`/`23`, `40` alone, a further login kind, M+, ordinary
  write, QL88, HUID. An ordinary write starts with block 0, so the single chance of a newer FUID is used before anything else is known to work (S).
- After a complete copy it **seals** UFUID and PFUID blanks without asking or saying so.
- It looks for the M+ marks only while writing: for a 7-byte UID the second mark comes first, then "M1-7B".
- It changes access bits on M+ ("anti rolling code", a setting): block 0 read only always; data blocks read only in every sector, in
  none, or by default in the sectors whose keys are not both `FF..FF`. Every trailer gets C2 = 0, C3 = 1, so access bits stay writable with
  the key they name. On M+7B only block 0 and the trailers change. A UID-only write sets trailer 0 to `EF 07 81 69`.
- It counts the 4-bit answers and reads nothing back.
- The reference firmware does the same in these points: the blind ladder, the seal, the 4-bit answers only; details in the next section (V).

OpenKey does none of this: `../WRITE.md`.

## What the reference firmware does with the 20/23 kinds, the 80/A8 kind, the seal and formatting (V)

From the reference session, read in the reference firmware's code. "4-bit `A`": one byte received with 4 valid bits, value `0A`. Reply timeout of the reader chip about
7.6 ms (TPrescaler `43`, reload `2FF`, TAuto) (S). Nothing is read back unless said.

### Frames

| step | the reference firmware sends | the reference firmware accepts |
|---|---|---|
| wake-up | `20` 7 bits, `23` 8 bits, no CRC | **any** reply to each; content not checked |
| Gen1a, for comparison | `40` 7 bits, `43` 8 bits; "40 alone" leaves out `43` | any reply |
| write after a wake-up | `A0` block + CRC, then 16 bytes + CRC; no login | 4-bit `A` after each (no CRC on the reply) |
| configuration | `E0 00` + CRC | 16 bytes, CRC both ways |
| hidden write | `A8 00` + CRC, then 16 bytes + CRC | 4-bit `A` after each |

- **Conflict V/P:** the reference firmware takes any reply to `20`/`23` and `40`/`43`; Proxmark requires `A` (P, above). Decide.

### Ladder steps, new UID only

| method | UID | sequence |
|---|---|---|
| 13 | 4 bytes | field reset, REQA, select, HALT; `20`, `23`; `A0 00` + block 0: UID (4), BCC, SAK, ATQA (2, order received), zeros |
| 9 | 7 bytes | `20`, `23`; `E0 00`, 16 bytes, accepted **only** if bytes 3, 4, 5 are `01 02 01` (M1-7B, P); `A8 00`, then `88` U0 U1 U2 BCC1 `04` U3 U4 U5 U6 BCC2 SAK `00 00 00 00` |
| 4 | 4 bytes | HALT, WUPA, select, `80` login to block 0 (below), then `A8 00` + method 13's block 0 |

- BCC1 = `88` ⊕ U0 ⊕ U1 ⊕ U2, BCC2 = U3 ⊕ U4 ⊕ U5 ⊕ U6; SAK of the source (V). Same as P's hidden block 0 (S).
- **Conflict V/P, method 4:** the reference firmware writes a **4-byte** layout into **hidden** block 0. P: hidden block 0 holds the 7-byte layout and a 4-byte UID comes
  from main block 0 (or hidden block 1 with byte 9 = `69`); GDM and GDCUID have byte 9 = `00`/`FF`. So method 4 probably does not change the
  UID they send; and Proxmark's client refuses hidden writes after the `80` login alone (P, S, ?).

### With an image

| UID | order | per block |
|---|---|---|
| 4 bytes | Gen1a, 20/23 (method 13), Gen1a-40, A8 (method 4) | 20/23: blocks 0–63 each with HALT, `20`, `23`, `A0`; on failure one field reset and the whole again. Blocks above 63 counted failed, never sent. A failed block 0 stops everything |
| 7 bytes | the `A8` UID frame of method 9 first, then blocks 0–63 by 20/23 + `A0` | failures do not stop the run |

- Image blocks go verbatim: block 0 from the image, trailers unchanged, no access-bit edits. New-UID writes touch block 0 only (V).
- Configuration: read only at the 7-byte gate (bytes 3–5) and by the seal; written only by the seal. No other byte drives a choice (V).

### The `80` login and `A8` (method 4)

- The login is the reader chip's own Crypto1 command with `80` in place of `60`/`61`: input `80`, block, key `00 00 00 00 00 00`, last 4 UID
  bytes; success = the chip reports Crypto1 on (V). Agrees with P.
- Then `A8` block + CRC and 16 bytes + CRC, encrypted by the chip; 4-bit `A` after each (V).
- Image clone on this kind, per block: `80` login for that block (on failure HALT, WUPA, select, login again), then `A8`; one field-reset retry per
  failing block; after block 0 has worked, later failures are only counted (V).
- **Conflict V/P:** the reference firmware writes the whole image into **hidden** blocks with `A8`. P: hidden blocks are not the card's memory; only sectors 0 and 1
  mean anything (UID, signature). Main blocks are written with `A0` (?).

### The seal

Runs after **any** successful ladder method with no failed block, also after new-UID writes and NTAG clones. Sent to whatever card is there,
in the state the writer left it, without a new select; after a login the chip may still be encrypting (V, S).

| step | sequence | must match |
|---|---|---|
| 1, no wake-up | `E0 00` + CRC → 16 bytes; `E1 00` + CRC → `0A`; the block + CRC → `0A` | `7A FF 00 00 00 00 00 00 BA FA 00 00 00 00 00 08` (UFUID, P) |
| 2, only if 1 failed | field reset; `40`, `43`, no REQA; `E1 00` → 16 bytes; `E0 00` → `0A`; the block → `0A` | `7A FF 00 00 00 00 00 00 BA FA 35 85 00 00 00 08` (PFUID, read and write swapped, P) |

- The block: `85 00 00 00 00 00 00 00 00 00 00 00 00 00 00 08`: wake-up off, all options off, SAK `08`. Afterwards the blank answers neither
  `40`/`43` nor `20`/`23` (P, S).
- M1-7B, used cards and every other configuration do not match, so they are never sealed (V).
- USB command `44` runs step 1 directly, the write included; it is not a query (V).
- **V/P:** step 1 reads the configuration with `E0 00` **without** a wake-up. P says the UFUID needs the `40`/`43` wake-up for its commands
  (wake-up byte `00`) (?). Not seen on a card.

### Success and tries (V)

- Only the 4-bit answers count; nothing is read back on these paths.
- New UID: one attempt per method (the Gen1a block 0 + trailers variant tries each trailer once more). Image: one retry per block behind a field reset.

### Formatting (ERASE)

- 4-byte UID: first the 20/23 "blank image": block 0 = `AA 55 C3 96 AA 08 04 00` + 8 zeros (UID `AA55C396`, BCC `AA`, SAK `08`, ATQA
  `0004`), tried twice, the second behind a field reset; then the 16 trailers 3, 7 … 63 = `FF`×6 `FF 07 80 69` `FF`×6, each tried twice; it stops
  at a trailer that fails twice. Each write: HALT, `20`, `23`, `A0`. Done if this works. **Data blocks are not cleared** on this path (V).
- Otherwise the ordinary erase per sector: login to the trailer with a stored key, then `FF..FF`, then `00..00`; factory trailer; data blocks
  zero except block 0 (V).
- **V/P:** `AA 55 C3 96` is the UID of an unwritten FUID (P). After this format a 20/23 card looks like a new FUID to a test such as Proxmark's (S).

## Wake-ups and recognition, from Proxmark3 (P)

Source: Proxmark3 (Iceman), `doc/magic_cards_notes.md`, `include/protocols.h`, `armsrc/mifarecmd.c` (its blank test, "cident"),
`armsrc/mifareutil.c`, `client/src/cmdhfmf.c` (the "gdm" commands). Facts only. CRC values recalculated (S).

### Frames

| frame | bits | CRC | expected answer |
|---|---|---|---|
| `40` | 7 | no | 4 bits `A` (P) |
| `43` | 8 | no | 4 bits `A`; no answer or another one after a `40` that was answered: Gen1b (P) |
| `20` | 7 | no | 4 bits `A` (P) |
| `23` | 8 | no | 4 bits `A` (P) |
| `E0 00` + CRC = `E0 00 39 F7` | | yes | 16 bytes + CRC: the configuration (P) |
| `38` block + CRC; block 0 = `38 00 C2 66` | | yes | 16 bytes + CRC: a hidden block (P) |
| `30` block + CRC | | yes | 16 bytes + CRC: a block, without login after a wake-up (P) |
| `A0` block + CRC, then 16 bytes + CRC | | yes | `A` after each part (P) |
| `A8` block + CRC (`A8 00 9F 7F`), then 16 bytes + CRC | | yes | `A` after each part; writes a hidden block (P, S for the CRC) |
| `E1 00` + CRC (`E1 00 E1 EE`), then 16 bytes + CRC | | yes | `A` after each part; writes the configuration (P, S for the CRC) |
| `80 00` + CRC = `80 00 6C 92`, right after select | | yes | 4 bytes: a card number, as for `60`. Then a normal Crypto1 login with key `00 00 00 00 00 00` (P) |

- No select before `40` or `20`: the wake-up takes the place of REQA/WUPA and anticollision (P).
- After `40`/`43` or `20`/`23` the commands are sent **in clear**. After `80 00` and its login they are **encrypted**, as after any login (P).
- Proxmark waits 1 s for the answer to the 16 data bytes of a Gen1a write, 2 s for the Gen1a erase and for Gen3 (P).

### Recognising without writing

Proxmark's order, each on a fresh field or select (P). Only steps 1 to 6 are free of risk; see the notes.

| step | send | answer means |
|---|---|---|
| 1 | `40` (7 bits) | `A`: Gen1a or a USCUID set to the `40` wake-up |
| 1a | `43` | `A`: Gen1a; nothing or other: Gen1b |
| 1b | `E0 00` + CRC, still after the wake-up | more than 1 byte: a USCUID kind with the `40` wake-up |
| 1c | `38 00` + CRC | more than 1 byte: full USCUID; nothing: ZUID (no hidden blocks) |
| 2 | select, `CF 00 00 00 00 C6` + CRC | 30 or 32 bytes + CRC: Gen4 "ultimate" with password `00000000`. See below: avoid |
| 3 | select **with RATS** even if SAK says no | UID `AA 55 C3 96`: an unwritten FUID. ATS starting `09 78 00 91 02 DA BC 19 10` or `0D 78 00 71 02 88 49 A1 30 20 15 06 08 56 3D`: Gen2 (CUID). The ATS values of Ultralight copies: `ntag.md` |
| 4 | after RATS, the frame `0A 00 00 A6 B0 00 10 14 1D` | 22 bytes: a "Super" card that records readers |
| 5 | select, `30 00` + CRC without login | 18 bytes: Gen3 (APDU kind), which reads block 0 without a key |
| 6 | select, `80 00` + CRC | 4 bytes: the `80` login is on (GDM, GDCUID, M1-7B, UCUID) |
| 7 | select, login key B `70 7B 11 FC 14 81` to block 68 | works: QL88 (`ql88_huid.md`) |
| 8 | without select, `20` (7 bits) | `A`: a USCUID kind with the `20` wake-up |

- **Gen2 test of Proxmark** (only if step 3 did not name Gen2): login to block 0 with a known key, then the encrypted `A0 00`. `A` means Gen2;
  Proxmark switches the field off at once so that no data follows. A genuine card refuses. This is a write command; OpenKey should not use it
  without a reason (S).
- **Step 2 may change the card:** on some faulty Gen4 cards `C6` changes the settings; Proxmark's notes advise `CF <password> CC` instead,
  which gives `00 00 00 03 A0` (old) or `00 00 00 06 A0` (new); a "Super" Gen2 gives `00 00 00 02 AA` (P). OpenKey: skip step 2 or use `CC` (S).
- **PFUID:** its commands to read and to write the configuration are swapped (P). After `E0 00` it may wait for 16 bytes instead of sending them.
  Never send anything after an `A` there; switch the field off (S).
- Gen1a kinds with a static card number `01 20 01 45` exist (P), so "static" alone does not mean Fudan (S).

### The 16 configuration bytes

Read with `E0 00`, written with `E1 00` and 16 bytes (P). Byte numbers from 0. "On" is `5A` unless said otherwise.

| byte | meaning | mark |
|---|---|---|
| 0–1 | `7A FF`: wake-up on, with access to the configuration; `85 00`: wake-up off ("sealed"); only the `80` login, if on, still reaches it | P |
| 2 | which wake-up: `00` = `40`/`43`, `85` = `20`/`23`. The wrong one is simply not answered | P |
| 3–5 | unknown; M1-7B has `01 02 01` here | P, ? |
| 6 | refuse key B when the access bits make it readable (as a genuine card does) | P |
| 7 | CUID mode: an ordinary write of block 0 after a login is accepted | P |
| 8 | unknown; UFUID and PFUID have `BA` | P, ? |
| 9 | UID kind ("EV1 personalisation"): `5A` unfused, `C3` 7-byte, `A5` 7-byte with shortcut, `87` 4-byte random, `69` 4-byte from hidden block 1. Any other value: 4-byte UID from block 0 | P |
| 10 | shadow mode: ordinary writes last only until the field goes off | P |
| 11 | `80` login on | P |
| 12 | static encrypted card numbers, as the FM11RF08S (`attacks.md`) | P |
| 13 | signature sector: logins to sector 17 reach hidden sector 1 | P |
| 14 | unknown | P, ? |
| 15 | SAK, used when byte 9 does not choose a 7-byte UID | P |

- **Contradiction in P:** the guide calls `5A` in byte 9 "unfused", but Proxmark's own UID command sets `5A` for a 7-byte UID from hidden
  block 0, and the M1-7B comes with `5A` and a 7-byte UID (?).
- UFUID, ZUID, PFUID only obey bytes 0–7 and 15 (P).
- **Conflict with the reference session's reading of P:** it lists byte 8 EV1 personalisation, 9 shadow, 10 `80` login, 11 static nonce, 12 signature,
  one place lower than this table. Proxmark's parsed examples (GDM: `5A 5A` in bytes 10–11 = shadow and `80` login) support this table (P, S).
- Bytes 0–1 flip: `7A FF` XOR `FF FF` = `85 00` (P).

| delivered configuration | name (P) |
|---|---|
| `85 00 00 00 00 00 00 00 00 00 5A 5A 00 00 00 08` | GDM |
| `85 00 00 00 00 00 00 5A 00 FF 00 5A 00 00 00 08` | GDCUID |
| `85 00 00 00 00 00 00 5A 00 00 00 5A 5A 5A 00 08` | UCUID |
| `85 00 00 00 00 5A 00 00 5A 00 5A 00 5A 00 00 08` | "7 byte hard" |
| `7A FF 85 01 02 01 5A 00 00 5A 00 5A 00 5A 00 08` | M1-7B |
| `7A FF 85 00 00 00 00 00 00 FF 00 00 00 00 00 08` | FUID, older (newer ones: wake-up off) |
| `7A FF 00 00 00 00 00 00 BA FA 35 85 00 00 00 08` | PFUID |
| `7A FF 00 00 00 00 00 00 BA FA 00 00 00 00 00 08` | UFUID |
| `7A FF 00 00 00 00 00 00 00 00 00 00 00 00 00 08` | ZUID |

- M1-7B has the `80` login on (byte 11) and both wake-up and access to the configuration (S from the table).
- GDM and GDCUID have the wake-up off: they are reached **only** by the `80` login (P).

### Hidden blocks (USCUID)

| hidden | content (P) |
|---|---|
| sector 0, block 0 | 7-byte UID: `88` U0 U1 U2 BCC0 `04` U3 U4 U5 U6 BCC1 SAK, then 4 unused bytes |
| sector 0, block 1 | 4-byte UID for byte 9 = `69`: U0 U1 U2 U3 BCC SAK, rest unused |
| sector 0, block 2 | unused |
| sector 0, block 3 | ignored, even with broken access bits |
| sector 1 | signature sector, seen as sector 17 when byte 13 is on |
| sectors 2–15 | unused |

- BCC0 here includes `88`: `88` XOR U0 XOR U1 XOR U2 (P). The V layout of the M1-7B write above is the same (S).
- With a 7-byte UID, block 0 holds UID (7), SAK + `80`, ATQA `44 00`; ATQA always comes from block 0 bytes 8–9 (P).

### Which command reaches what

| reached by | `30`/`A0` main blocks | `38`/`A8` hidden | `E0`/`E1` configuration |
|---|---|---|---|
| `40`/`43` or `20`/`23` (wake-up on) | yes | yes (not ZUID, UFUID, PFUID) | yes |
| `80 00` login, key `00..00` | ? | doc: yes; Proxmark's commands: "usually not", they refuse hidden writes without a wake-up | yes |

- **Contradiction in P:** the notes list `38`/`A8` under the `80` login for GDM and GDCUID; the client says hidden reads usually fail that way
  and needs a wake-up for UID and hidden writes (?).
- With shadow mode on, a backdoor write of a trailer is acknowledged only as `FF 07 80` (P).

### Block 0 (P)

| UID | bytes |
|---|---|
| 4 | U0–U3, BCC = XOR of U0–U3, SAK, ATQA in the order received, maker data |
| 7 | U0–U6, SAK, ATQA in the order received, maker data; no BCC |

- Some cards store SAK + `80` in block 0 (`08` → `88`, `18` → `98`) but send the SAK without it; for 7-byte UIDs nearly all do (P).
- Gen1a cards send ATQA, BCC and often SAK **from block 0 as they are**; Gen2 cards vary, some calculate the BCC (P). A wrong byte makes the
  card unreachable for normal readers; Proxmark then needs a forced anticollision to repair it (P).
- 4K blanks: SAK `18`, ATQA `02 00` in block 0 (P).

### Other kinds, for recognising only (P)

| kind | sign | danger |
|---|---|---|
| Gen3 (APDU) | `30 00` answered without login | `90 FD 11 11 00` locks it for good; `90 F0 CC CC 10` + block 0 and `90 FB CC CC 07` + UID change it |
| OTP 2.0 | answers `40`/`43`, UID `00000000`, hard random numbers | after the first block 0 write, no more `40` |
| MF4 | as OTP 2.0, trailers of sectors 11–15 differ between `30` after a wake-up and after a login | configured through trailers 11–15 after a wake-up; **leaving UID `00000000` disables the commands for good**; block 63 byte 7 with bits 0 and 2 set seals it |
| FUID, newer | UID `AA 55 C3 96` | the first block 0 write is final |
| "Direct Write OTP" (older) | UID `AA 55 C3 96` | block 0 once |
| Super Gen1 | ATS `09 78 00 91 02 DA BC 19 10 F0 05`; works as 4K though SAK says 1K | APDU `00 A6 C0 ..` resets it |
| Super Furui | `AA A5` + 16 zero bytes + CRC answered `90 00` | may stop answering for no known reason |
| Gen4 "ultimate" (GTU, UMC) | `CF` + password commands | `CF <pw> F1`: settings fused for good; `CF <pw> FE`: new password; `CF <pw> C6` may change faulty cards |

### More commands that must never be sent (P)

| command | effect |
|---|---|
| `F0 00`, `F1 00`, `F6 00` after a USCUID wake-up | main memory and configuration to `00`, `FF` or `55` |
| `F8 00`, `F9 00`, `FE 00` after a USCUID wake-up | hidden memory to `00`, `FF` or `55` |
| `E1 00` + configuration with bytes 0–1 other than `7A FF` | the wake-up is gone; GDM-like cards only through `80` |
| `E1 00` + configuration with byte 9 or 15 changed | the card answers with another UID or SAK (S) |
| `90 FD 11 11 00` (Gen3) | locked for good |
| `CF <pw> F1 ..`, `CF <pw> FE ..` (Gen4) | fused settings, changed password |
| any write of block 0 to an MF4, OTP 2.0, FUID or UL-5 kind | final |

- Proxmark's notes say the M+ of CopyKEY is a Gen2 kind with sectors 16 and 17 and a block 255 "readable after any login" (P). This fits the
  U facts above.

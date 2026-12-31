# Finding Mifare Classic keys

Written by the reference session. What the unit collects to find unknown keys of a Mifare Classic card, and what a PC does with it. Logging in,
key lists and the key per sector from the UID are in `reader_hf.md` and `mfc_sector_keys.md`; keys from a reader in `card_mode.md`.

| mark | meaning |
|---|---|
| **V** | seen in the maker's program and the reference firmware, which collect in the same way |
| **U** | measured on the unit, against sample cards |
| **R** | reported for the stock X6 |
| **P** | public: Proxmark3 (Iceman fork), published papers on Crypto1 |
| **S** | arithmetic or conclusion of this file; numbers recalculated |
| **?** | uncertain |

Values with code marks are hexadecimal, bytes in the order on air. "Login" is `60` (key A) or `61` (key B) with the block number.

## 1. In short

- **Neither program calculates a key on the unit.** They collect, then the maker's server calculates (V). The maker's program also has USB and
  serial commands that hand the collected numbers to a PC program of the maker, which is not known (V). The reference firmware hands them to Proxmark3 solvers on a
  PC, run by hand (section 11). OpenKey can do the same, or use a phone (S).
- Which way works depends on the card's **random number generator**, so test it first (section 3).
- Only one way was ever shown to work on the unit: **static nested**, against a Fudan copy, one card, a key set for the test (U).
- Darkside and ordinary nested were never run on the unit against a card known to be weak. A weak card was not at hand.
- Nothing here writes to the card. A wrong try only costs time: the card stops answering and must be selected again.

## 2. The card's random number

The card's random number (`nt`) comes from a 16-bit shift register, x^16 + x^14 + x^13 + x^11 + 1, stepped with the carrier (P).

| | |
|---|---|
| one step, on the number as sent | turn the byte order round, `x = (x >> 1) \| ((x>>16 ^ x>>18 ^ x>>19 ^ x>>21) & 1) << 31`, turn it back (V, P) |
| "distance" of two numbers | how many steps lead from the first to the second |
| after a login, the reader's answer `ar` | the card's number after 64 steps; the card's answer `at` after 96 (P) |

Test values (S), starting from `01 20 01 45`:

| steps | 64 | 96 | 160 | 320 | 480 |
|---|---|---|---|---|---|
| number | `63E5BCA7` | `993730BD` | `7EEF3586` | `322BC14D` | `214904F0` |

The reader's own number (`nr`) is free. Both programs always send `11 21 31 41` (V); any value works (P).

## 3. Which kind of card

Select, login `60 00` with CRC, keep the 4-byte answer, field off, again. Compare the numbers by distance, both ways, at most 32,768 steps (V).

| result | kind | ways that can work |
|---|---|---|
| always the same number | **static**: many Fudan copies | static nested (section 6); the reader attack |
| on the same register, a new distance each time | **weak**: old genuine cards and many copies | darkside without a key, nested with one key |
| not on the register, 5 times | **hard**: newer genuine cards ("EV1", "Plus") and some copies | hardnested on a PC; the reader attack |

- Both programs give up after 5 numbers that are not on the register (V).
- A weak card answers each first login after a field reset with a number that depends on the time since the field came on. The programs wait
  70 ms after the field and select (V). Exact repetition needs timing in the µs range (P); the programs instead try until a number repeats (V).

## 4. Darkside: no key at all

For weak cards whose silicon sends an encrypted "no" (4 bits) when only the parity bits are right (P).

### What is collected (V)

1. Select, login `60 00`. Wait until the card gives **the same random number** as in the first round, up to 3000 tries.
2. Send 8 bytes: a 4-byte reader number whose 4th byte carries the round number in its top 3 bits, then 4 zero bytes, and 8 chosen parity bits.
3. Only a **4-bit answer** counts. Store the parity bits and the answer XOR `5`.
4. Try all 256 parity values in round one. Later rounds keep the top 3 bits found there and try only the lower 5.
5. Done at 8 rounds.

| result | bytes |
|---|---|
| UID | 4 |
| random number | 4 |
| parity bits, one byte per round, bit order reversed | 8 |
| answer XOR `5`, one per round | 8 |
| the reader number and answer last sent | 8 |

- The maker's program sends these to its server. The reference firmware ends by itself after 512 sends without an answer or after 3000 waits for the number (V).
- **Calculation (P):** Proxmark3 does it in `hf mf darkside` on the PC side; it may give several keys or ask for another round. As a separate
  program: `nonce2key`, section 11. It assumes the reader number is zero apart from the 3 round bits (P); whether the reference firmware's fits was not checked (?).
- A card that never sends the 4-bit answer cannot be attacked this way: the sweep runs out (P, V).

## 5. Nested: one key known

For weak cards. A known key of any sector gives the keys of the others (P).

### What is collected (V)

**Calibration, 17 rounds.** Select, login with the known key (in clear), then a **second login inside it**, encrypted, on the same sector. The
card's second number is learned by decrypting. Its distance from the first, searched from 100 steps on, at most 1200 steps. 12 failures in a row
end it. Then a window: average ± 4.

**Collecting, 2 rounds.** Select, login with the known key, then an encrypted login on the **target** block. Keep the encrypted 4 bytes and the
4 parity bits. For each distance in the window, the candidate number gives a key stream. Keep it only if all three of the first parity bits fit:

    parity(nt byte k) == parity bit k XOR parity({nt} byte k) XOR key stream bit (16, 8, 0 for k = 0, 1, 2)

(parity = odd parity). A round counts only if exactly **one** candidate is left, and the second round must differ from the first.

| result | bytes |
|---|---|
| UID | 4 |
| target block, key A or B | 2 |
| for 2 rounds: candidate number, key stream | 16 |

- **Calculation (P):** the nested solver of Proxmark3 (crapto1) on the PC. Seconds with two pairs. It returns several keys, so try each.
  The two pairs have the input form of `staticnested_2nt` (section 11); that it works for a changing number too was not tried (S).
- 256 failures in a row (about 10 s) end it in the reference firmware (V).
- Both are sent to the maker's server, and the keys that come back are tried on the card (V).

## 6. Static nested: one key, one static card

For Fudan copies that always send the same first number. **Proven on the unit** with a key set for the test: one key came out, and it opened
the sector (U).

| what | how |
|---|---|
| the card's first number | the static one; `01 20 01 45` on both sample cards (U), and in Proxmark3's examples (P) |
| its nth login inside a login | **160 × n steps** later (U: n = 1, 2, 3; P names 160 and 320) |
| what to collect | select, login with the known key, n nested logins with the known key, then one encrypted login on the target. Keep the 4 bytes and the parity |
| key stream | that number XOR its true value after **160 × (n + 1)** steps (U) |
| two samples | n = 0 and n = 1, so distances 160 and 320 |
| calculation | `staticnested_2nt` of Proxmark3: UID, number 1, key stream 1, number 2, key stream 2. **One** key came out (U) |

- **Off by one:** the last login is the (n + 1)th. Pairing it with 160 × n instead gives no key, and three searches over byte orders were made for
  nothing before this was found (U).
- One sample alone: `staticnested_1nt` gives tens of thousands of candidates in a file (section 11), to be tried on the card (P).
- Check every key by logging in and reading. A key printed by a solver is no result (S).
- With a static card both other ways fail: darkside needs a changing number, nested needs the distance to change (S).

## 7. Fudan's own keys

Two fixed keys are in the maker's program and used only with the command `64` (key A) or `65` (key B) in place of `60`/`61` (V):

| key | public name | mark |
|---|---|---|
| `A3 96 EF A4 E2 4F` | key of the FM11RF08S chip, all sectors | P |
| `A3 16 67 A8 CE C1` | the same for older Fudan chips (?) | P, ? |

- The maker's program logs in three times with `64`, must get the same number twice, then sends an encrypted ordinary login on the target. It sends UID,
  number, key stream and parity to its server (V).
- **Both sample Fudan copies refused `64`** (U). So the static nested of section 6 is the way for them.
- Proxmark3 has a complete recovery for FM11RF08S with this key (P); not tried.

### What the reference firmware does with the backdoor (V)

From the reference session, read in the reference firmware's code.

- **Login:** `64` (key A) or `65` (key B) + block + CRC, then the normal Crypto1 exchange. Keys: `A3 96 EF A4 E2 4F` (key 1), `A3 16 67 A8 CE C1`
  (key 2); `51 8B 33 54 E7 60` is not in the reference firmware (V).
- **Order**, per sector trailer not yet solved, per key type, 2 attempts: `64` with key 1; if it works, `65` with key 1; if key 1 logs in but its two
  nonce samples differ (code `EE`), `64` then `65` with key 2. A refused key uses up an attempt (V). So key 2 is tried only after key 1 worked
  with a non-static number; a card that takes only key 2 never gets it (S).
- **Conflict V/P:** P has four keys and tries each on its own; FM11RF08 and old NXP cards answer only key 2 (P, above). Decide.
- **Samples**, after a working backdoor login: WUPA, select; `64`/`65` login; two nested `64`/`65` logins, their numbers must be equal (static);
  select again, `64`/`65` login, one nested `60`/`61` login on the same block for the encrypted number. Result: last 4 UID bytes, number,
  number ⊕ encrypted number, parity bits. If the sector's other key is known, one ordinary nested sample as well. All go to the maker's server
  (request `B4`); returned candidates are tried as ordinary keys, and a hit is tried on the other sectors (V).
- The reference firmware reads **no** data block with the backdoor key and solves nothing on the unit (V). P reads all data blocks with it (above).
- **V/P:** the reference firmware sends a key stream (number ⊕ encrypted number); `staticnested_1nt` takes the clear and the encrypted number. The same facts (S).
- **When:** in the online key search, after stored, server, UID-derived and built-in keys, only while keys are missing and the server link is up;
  the refusal check (10 s, then stop) comes first. Screen: normal progress; once candidates come back `KEY=n,` and "F08S cards, Decrypting..."
  (V). USB command `49` runs the same probe with a key from the host (V).


Source: Proxmark3 (Iceman), `client/src/cmdhfmf.c` (its card information), `client/src/cmdhfmfsen.c`, `include/mifare.h`,
`armsrc/mifarecmd.c` (nonce collection, static nonce tests), `armsrc/mifareutil.c`, `client/pyscripts/fm11rf08s_recovery.py`,
`client/pyscripts/fm11rf08s_full.py`, `tools/mfc/card_only/staticnested_*.c` (their headers), `doc/fm11rf08s_manual_recovery.md`; and the
paper they cite, `https://eprint.iacr.org/2024/1275`. Facts only. CRC values recalculated (S).

**Login.** A normal Crypto1 login with the first byte `64` for key A and `65` for key B (`60`/`61` + 4), block number, CRC:
`64 00 95 1C`, `65 00 4D 05`. The same backdoor key serves both. After it, reads are encrypted as after any login (P). Proxmark tries the keys in
the order of the table and takes the first one that lets it read block 0 (P).

| key | chips that answer with it (P) |
|---|---|
| `A3 96 EF A4 E2 4F` | FM11RF08S (block 0 byte 15 `90`); FM11RF08 "with advanced verification" (`91`); FM11RF08S-7B |
| `A3 16 67 A8 CE C1` | FM11RF08 (byte 15 `1D`), FM11RF08-7B, rare FM11RF08S (`98`); also FM11RF32 (SAK `20`), FM1208-10, FM1216, Infineon SLE66R35, NXP MF1ICS5003 and 5004 (old NXP cards) |
| `51 8B 33 54 E7 60` | FM11RF32N |
| `73 B9 83 6C F1 68` | FM11RF32N, a variant; in no Proxmark3 source or script; from the paper or doubtful (?) |

- The recovery script tries only the first three (P).
- Some FM11RF08S do not answer the backdoor at all, or have another key (P, from Proxmark's issue notes). Both sample Fudan copies
  refused `64` (U above), so they may be copies rather than Fudan chips (?).

**Recognising an FM11RF08S by block 0** (read through the backdoor), SAK `08` (P):

| block 0 | backdoor key | name |
|---|---|---|
| bytes 5–7 `08 04 00`, byte 8 `03`, `04` or `05`, byte 15 `90` | `A396..` | FM11RF08S; static encrypted numbers |
| bytes 5–7 `08 04 00`, byte 8 `03` or `04`, byte 15 `91` | `A396..` | FM11RF08, "advanced verification"; **not** static |
| bytes 5–8 `00 03 00 10`, byte 15 `90` | `A396..` | FM11RF08S-7B |
| bytes 5–7 `08 04 00`, byte 8 `04` or `05`, byte 15 `98` | `A316..` | FM11RF08S |
| bytes 5–7 `08 04 00`, byte 8 `01`–`03`, byte 15 `1D` | `A316..` | FM11RF08 |
| bytes 5–8 `00 01 00 10`, byte 15 `1D` | `A316..` | FM11RF08-7B |
| SAK `18`, bytes 5–15 `18 02 00` + `FDS70V01` in ASCII | `518B..` or `73B9..` | FM11RF32N |

- Bytes 8–15 `62 63 64 65 66 67 68 69` with SAK not `20`: "Fudan based", or a copy of Fudan data (P).

**What the backdoor reads** (P):

| | |
|---|---|
| data blocks of sectors 0–15 | yes, all, whatever the access bits |
| trailers | yes, but the key bytes come back hidden (as zeros); access bits and the user byte are real (P: the scripts patch the keys in) |
| blocks 128–135, "sector 32" | yes: the chip's "advanced verification" blocks, out of the normal 1K range; it also accepts logins to block 128 |
| writing | Proxmark's write command accepts the backdoor key type, but no Proxmark script writes with it (?) |

**Static encrypted card numbers.** The first login's number changes like a weak card's; but inside a login every nested login to the same
block and key type gives the **same** encrypted number (P). Proxmark's test: select, one login with a known key, then 3 nested logins with the
same key without a new select; the same encrypted number twice in a row means "static encrypted" (P). Ordinary nested, static nested and
hardnested all fail on such a card (P).

- The clear nested number depends on the key: in a sector where key A = key B, the numbers for A and B are the same (P). The clear number of
  a nested `60` login equals that of the backdoor's nested `64` login on the same block (S, from how the collection pairs them).

**Recovery outline** (P; steps and amounts only).

On the card, per sector 0–15 and sector 32 (block 128), per key type A and B, so 34 samples:

| step | what |
|---|---|
| 1 | select (full once, later only `93`/`95` with the known UID); backdoor login (`64` or `65`) to the sector's first block |
| 2 | for key A only: read the 4 blocks (8 at block 128) through the backdoor |
| 3 | nested backdoor login to the same block; decrypt its number with the backdoor key: the **clear** static number |
| 4 | let the login fail (no answer, wait), select again, backdoor login again |
| 5 | nested **ordinary** login (`60`/`61`) to the same block: keep its 4 encrypted bytes and its 4 parity error bits |

- Result per sample: clear number (Proxmark stores only the top 16 bits, the rest follows), encrypted number, parity error bits (P).
- Collection takes under a second (P). Without the backdoor, one known key and the distance between first and nested numbers take its place (P).
- Parity error bits as in section 11 (P).

On a PC:

| step | what | amount, time (P) |
|---|---|---|
| 1 | `staticnested_1nt` per unknown key: UID, sector, clear number, encrypted number, parity error bits | tens of thousands of candidates; 1–5 s per key |
| 2 | if A and B differ: `staticnested_2x1nt_rf08s` on both lists, using a relation between key A and key B of this chip | lists cut, e.g. to 10,000–15,000 |
| 3 | candidates that occur in more than one sector, and default keys, first | |
| 4 | try the candidates on the card, ordinary logins | Proxmark 85 to 147 keys per second |
| 5 | one key of a sector known: `staticnested_2x1nt_rf08s_1key` for the other | few candidates |

- Whole recovery: 32 different keys about 20 min, 16 keys with A = B about 30 min, 24 keys with some reused under 1 min (P).
- Sector 32 key B often starts `00 00` (P: tried first).

**What OpenKey could do (S)**

| on the unit alone | needs a PC |
|---|---|
| try the backdoor keys, name the chip from block 0 | the candidate lists (step 1 is a Crypto1 search; time on the STM32 unknown) |
| read all data blocks 0–63 and 128–135, and the access bits, without any key | the key-pair filter of step 2 |
| test for static encrypted numbers | |
| collect the 34 samples and save them | |
| try a candidate file from the PC on the card: about 9 ms per key with the reference firmware's way (section 8), so 10,000 in about 1.5 min | |

- A copy made from a backdoor read has the data but not the keys: a reader that logs in with its own keys fails on it until the keys are found (S).
- The maker's program collects something similar (three `64` logins, then one encrypted ordinary login) and lets its server compute (V, above).

## 8. Not in either program

| way | why not on the unit (S) |
|---|---|
| hardnested | needs thousands of encrypted numbers and hours of PC time; collecting them would be possible on the unit (P) |
| key lists from a PC | the reference firmware: 7761 keys in 70.7 s, about 9 ms per key including the new select (U) |
| keys from a reader | `card_mode.md`: works on the stock X6 (R), not with an FM17580 |

## 9. Suggested order (S)

| step | if it fails |
|---|---|
| keys already known for this UID, then the factory key | next |
| key lists, and the key per sector from the UID | next |
| kind of card, section 3 | |
| static: static nested from any sector that opened; with no key, only the reader attack | |
| weak, one key known: nested | |
| weak, no key: darkside, then nested | |
| hard: collect for hardnested on a PC, or the reader attack | |

- After each new key, try it on all sectors: copies often use one key everywhere (S).
- **Privacy:** the maker's program sends the collected numbers, the whole card when it is read, and the unit's serial number to its server (V).
  OpenKey should keep everything on the unit or on the user's own PC (S).

## 10. Not known, cheap to find out

| what | how |
|---|---|
| does nested work on the unit with a weak card | a genuine old 1K with one known key |
| does darkside | the same card without a key |
| how precise the timing must be for the same first number | count tries until it repeats |
| does the reference firmware's darkside output fit `nonce2key` | compare a round with a known key, on a weak card |

## 11. PC solvers that the reference firmware uses

The reference firmware calculates nothing itself. Its PC script collects over USB (HID, the reference firmware's own test commands, not the maker's) and **prints the command line**
for a Proxmark3 solver; the user runs it and types a candidate back into the script's read command, which logs in and reads the block (U).
Nothing goes back to the unit by itself, and no key file is tried automatically (V).

**Origin (P):** the standalone tools in the Proxmark3 source (Iceman fork), folders `tools/mfc/card_only` and `tools/mfc/card_reader`. They were
built on a PC with Windows. No version or commit was recorded.

| file in the reference firmware's folder | what it is |
|---|---|
| `nonce2key`, `staticnested_1nt`, `mfkey32`, `mf_nonce_brute` | each as a Windows program (64 bit) and its C source |
| crapto1 shared code, CRC code | C source the tools include |
| `libwinpthread-1.dll` | runtime library of the MinGW compiler (MSYS2); needed by all of these except `mfkey32` |
| a list of SHA-256 sums | so that a swapped program shows |

- **Not in the folder:** `staticnested_2nt` (section 6) and `staticnested_0nt`. The reference firmware's script prints them, so they were run from a local
  Proxmark3 build (U).
- **Licence (P):** Proxmark3 is under the GPL, version 3 for the project as a whole. The CRC file itself says "GPL version 2 or later". The other
  files say nothing of their own.
- **Building (P):** get the Proxmark3 source; on Windows use MSYS2 with its MinGW 64-bit GCC and make (ProxSpace provides this). Each of the two
  folders has its own Makefile; run make there. The tools need the crapto1 code from the Proxmark3 tree, and some need POSIX threads. On Windows put
  `libwinpthread-1.dll` next to the programs.
- **Calling:** every argument is on the command line, without names; the result goes to standard output in colour. Only `staticnested_1nt` also
  writes a file. Times were measured with the tools' own example values (U).

| tool | method | arguments, in order | result | time |
|---|---|---|---|---|
| `nonce2key` | darkside | UID, number, parity 16 hex digits, answers 16 hex digits | `key recovered: ` and one key | 0.3 s |
| `staticnested_1nt` | static nested, one sample | UID, sector (decimal), number, encrypted number, 4 parity error bits | a key file | 0.3 s |
| `staticnested_2nt` | static nested, two samples | UID, number 1, key stream 1, number 2, key stream 2 | one key | not measured |
| `staticnested_0nt` | several sectors with one key reused | groups of UID, encrypted number, parity error bits, a UID repeated as `.` | key file | not measured |
| `mfkey32` | reader attack | UID, number, reader number 1, reader answer 1, reader number 2, reader answer 2 | `Found Key: [...]` or nothing | 0.3 s |
| `mf_nonce_brute` | a recorded nested login | see below | `Key candidate [....xxxxxxxx]`, and with a later command `Valid Key found` | 1.5 s, all CPU cores |

- **Numbers** are 32 bits as 8 hex digits, written the way the bytes go over the air, first byte first. UIDs are 4 bytes the same way.
- **Parity error bits** (`nt_par_err`), as 4 characters `0`/`1`: one per byte of the encrypted number, first byte first. `1` means the parity bit
  received is not the odd parity of the byte as received (P).
- **`nonce2key`:** the 16 hex digits of parity hold one byte per round, round 1 first; in each byte bit 0 belongs to the first byte sent. The 16 of
  the answers hold one byte per round, round 1 first, with the 4-bit answer XOR `5` in the low half (P).
- **`staticnested_1nt`:** the sector only goes into the file name, `keys_<uid>_<sector, 2 digits>_<number>.dic`, written to the current folder.
  One key per line, 12 hex digits, lower case. The number must be the **true** number of that nested login (section 6), not the first one. Its
  example gave 44,075 candidates (U); a sample from the unit, given the first number instead, gave 34,295 without the key (U).
- **`mfkey32`:** both logins must have the **same** card number. For logins with different numbers Proxmark3 has `mfkey32v2`, not in the folder (P).
- **`mf_nonce_brute`:** UID, encrypted number, its parity error bits, encrypted reader number, encrypted reader answer, its parity error bits,
  encrypted card answer, its parity error bits, and optionally the encrypted bytes of the next command in hex. If the card number is known in
  clear, the word `clear` takes the place of the first parity bits. Without a next command only the low 32 bits of the key come out (P, U).

Example with made-up values, two samples from a static card:

    staticnested_2nt 0a1b2c3d 7eef3586 5d1e7c44 322bc14d 1f60a9e2

The script printed this form, and one key came out on the unit's card (U).

Never run with data from a card: `nonce2key` (no weak card was at hand, section 4), `mfkey32` and `mf_nonce_brute` (reader logins and recorded
logins, which need the card mode that the FM17580 lacks, `card_mode.md`) (U).

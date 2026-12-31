# Ultralight and NTAG

Written by the reference session. Types, pages, commands, changeable copies, and what a copy function must refuse. Selecting a card with a
7-byte UID and the reader chip are in `reader_hf.md` and not repeated.

| mark | meaning |
|---|---|
| **D** | data sheet: NTAG213/215/216 (Rev 3.2), Ultralight EV1 (Rev 3.3), NTAG I2C plus (Rev 3.6) |
| **P** | public: Proxmark3 (Iceman fork) |
| **U** | measured on a unit |
| **V** | only seen in the reference firmware or the maker's program, never confirmed with a tag |
| **S** | conclusion, arithmetic or advice of this file |
| **?** | uncertain |

Values with two digits in code marks are hexadecimal, page numbers without them are decimal. Bytes are in the order on air.

## 1. In short

- One page = 4 bytes. READ always gives 4 pages, WRITE takes one.
- The type comes from GET_VERSION. Plain Ultralight, Ultralight C and NTAG203 do not know that command.
- **Four mistakes destroy tags for good:** a wrong password too often, lock bits, the OTP page, and the bit that locks the configuration.
- **A protected page can look like a successful read** (section 3). An image read that way is wrong without any error.
- A genuine tag refuses pages 0 and 1. A copy with the same UID needs a changeable blank (section 7).

## 2. Commands

All of these have type A parity and CRC_A in both directions, except the 4-bit answers.

| command | send | answer | time limit | mark |
|---|---|---|---|---|
| GET_VERSION | `60` | 8 bytes | 5 ms | D |
| READ | `30`, page | 16 bytes = 4 pages | 5 ms | D |
| FAST_READ | `3A`, first, last | all pages, both included | 5 ms | D |
| WRITE | `A2`, page, 4 bytes | 4 bits: `A` = done | 10 ms | D |
| PWD_AUTH | `1B`, 4 bytes password | 2 bytes PACK | 5 ms | D |
| READ_CNT | `39`, counter: `02` on NTAG21x, `00`–`02` on EV1 | 3 bytes, lowest first | 5 ms | D |
| INCR_CNT (EV1 only) | `A5`, counter, 3 bytes, `00` | 4 bits | 5 ms | D |
| READ_SIG | `3C 00` | 32 bytes, signature of the maker | 5 ms | D |
| sector select (NTAG I2C) | `C2 FF`, then sector and `00 00 00` | see section 6 | | D |
| authentication (Ultralight C) | `1A 00` | `AF` + 8 bytes | | P |

**Refusals** are 4 bits long, without CRC (D):

| value | meaning |
|---|---|
| `0` | wrong page or argument |
| `1` | parity or CRC error |
| `4` | too many wrong passwords |
| `5` | write failed |

- Switch the receive CRC off for WRITE, or the good answer `A` looks like a CRC error (S).
- **After a refusal or an unknown command the tag no longer answers.** Switch the field off for 5 ms and select it again; a password must
  be sent again too (D; the 5 ms: U).
- FAST_READ is limited by the 64-byte FIFO of the reader chip: at most 15 pages at once (62 bytes with CRC) unless the FIFO is emptied during
  reception (S).

## 3. Reading: two traps

1. **Roll-over at the end:** READ near the last page continues with page 0. NTAG213, page 44: page 44, then 0, 1, 2 (D).
2. **Roll-over before the protected area:** with read protection, READ below the first protected page does not fail. It continues with page 0 where
   the protection starts (D).

| request, protection starts at page P | READ | FAST_READ |
|---|---|---|
| all pages below P | normal | normal |
| starts below P, reaches P | **data, but page 0 onwards instead of P onwards** | refused |
| starts at P or above | refused | refused |

So use only the **first** page of each READ, or FAST_READ. The reference firmware reads page by page and keeps only the first 4 bytes (V).

- **Password and PACK always read as `00`** (D). An image therefore never contains them. Fill them in only if they are known from elsewhere.
- Counters, signature and version are not in the pages. No common blank takes all three, so a reader that checks them notices the copy (S).

## 4. Which type

### With GET_VERSION

The answer is `00`, maker, then 6 bytes. Maker `04` = NXP, `34` = Mikron, `53` = Feiju (P).

| bytes 2–7 after `00 04` | type | pages | mark |
|---|---|---|---|
| `03 01 01 00 0B 03`, `03 02 01 00 0B 03` | Ultralight EV1, 48 bytes ("UL11") | 20 | D |
| `03 01 01 00 0E 03`, `03 02 01 00 0E 03` | Ultralight EV1, 128 bytes ("UL21") | 41 | D |
| `03 01 02 00 0B 03` | Ultralight Nano, 40 bytes | 11 | P |
| `04 01 01 00 0B 03` | NTAG210 | 20 | P |
| `04 01 02 00 0B 03`, `04 02 02 00 0B 03` | NTAG210 micro | 20 (?) | P |
| `04 01 01 00 0E 03` | NTAG212 | 41 | P |
| `04 02 01 00 0F 03` | **NTAG213** | 45 | D |
| `04 04 01 00 0F 03` | NTAG213F | 45 | P |
| `04 02 01 01 0F 03` | NTAG213C | 45 | P |
| `04 02 03 00 0F 03` | NTAG213 TT (tamper) | 45 + 1 | P |
| `04 02 01 00 11 03` | **NTAG215** | 135 | D |
| `04 02 01 00 13 03` | **NTAG216** | 231 | D |
| `04 04 01 00 13 03` | NTAG216F | 231 | P |
| `04 05 02 01 13 03`, `… 15 03` | NTAG I2C 1K, 2K | section 6 | P |
| `04 05 02 02 13 03`, `… 15 03` | NTAG I2C plus 1K, 2K | section 6 | D |

| other maker, complete answer | type | mark |
|---|---|---|
| `00 34 21 01 01 00 0E 03` | Mikron, 41 pages like UL21 | P |
| `00 53 04 02 01 00 0F 03` | Feiju copy of NTAG213 | P |
| `00 05 34 02 01 00 11 03` | Feiju copy of NTAG215 | P |

**Byte 6 (counted from 0) is the size:** half of the value, rounded down, is n. Even value: exactly 2^n bytes of user memory; odd: between 2^n and
2^(n+1) (D). `0E` = 128 bytes, `0F` = between 128 and 256. An unknown type can only be classed roughly that way: better show "unknown" and only read (S).

### Without an answer to GET_VERSION

Select again before each test, because the failed command stops the tag.

| test, in this order | if yes | mark |
|---|---|---|
| `1A 00` is answered with `AF` + 8 bytes (then stop; do not go on with the authentication) | Ultralight C, 48 pages, of which 44 readable | P |
| page `26` (38) cannot be read | plain Ultralight, 16 pages | P |
| page `2C` (44) cannot be read | NTAG203, 42 pages | P |
| page `30` (48) can be read | Fudan FM11NT021 | P |

All of them, with or without version, have ATQA `44 00` on air and SAK `00` (D). SAK `00` alone therefore says only "this family".

## 5. Pages

### Common start (D)

| page | byte 0 | byte 1 | byte 2 | byte 3 |
|---|---|---|---|---|
| 0 | UID 0 (`04` = NXP) | UID 1 | UID 2 | BCC0 = `88` XOR UID 0, 1, 2 |
| 1 | UID 3 | UID 4 | UID 5 | UID 6 |
| 2 | BCC1 = XOR of UID 3–6 | internal, `48` | lock 0 | lock 1 |
| 3 | OTP (Ultralight) or capability container (NTAG) | | | |
| 4 … | user memory | | | |

Test values (P, S): UID `04 11 22 33 44 55 66` → BCC0 `BF`, BCC1 `44`; pages `04 11 22 BF`, `33 44 55 66`, `44 48 00 00`.

### End of each type

| type | user pages | dynamic lock | CFG0 | CFG1 | password | PACK | mark |
|---|---|---|---|---|---|---|---|
| Ultralight | 4–15 | none | | | | | D |
| UL11 | 4–15 | none | 16 | 17 | 18 | 19 | D |
| UL21 | 4–35 | 36 | 37 | 38 | 39 | 40 | D |
| NTAG213 | 4–39 | 40 | 41 | 42 | 43 | 44 | D |
| NTAG215 | 4–129 | 130 | 131 | 132 | 133 | 134 | D |
| NTAG216 | 4–225 | 226 | 227 | 228 | 229 | 230 | D |
| Ultralight C | 4–39 | 40 | 42 = first protected page, 43 = kind | | key 44–47, never readable | | P |

In Ultralight C page 41 is a counter that only goes up (P).

### Capability container, page 3 (D)

| type | value | delivered user pages 4, 5 |
|---|---|---|
| NTAG213 | `E1 10 12 00` | `01 03 A0 0C`, `34 03 00 FE` |
| NTAG215 | `E1 10 3E 00` | `03 00 FE 00`, `00 00 00 00` |
| NTAG216 | `E1 10 6D 00` | the same |

### Configuration (D)

| place | bits | meaning | delivered |
|---|---|---|---|
| CFG0 byte 0 (NTAG21x) | 7–6 | text mirror: 0 none, 1 UID, 2 counter, 3 both | 0 |
| | 5–4 | first byte of the mirror in its page | 0 |
| | 2 | strong modulation | 1 |
| CFG0 byte 2 (NTAG21x) | all | page of the mirror; active only if above 3 | `00` |
| CFG0 byte 3 | all | **AUTH0**: first page that needs the password; above the last page = no protection | `FF` |
| CFG1 byte 0 | 7 | PROT: 0 = password for writing only, 1 = for reading too | 0 |
| | 6 | **CFGLCK**: 1 locks CFG0 and CFG1 **for good** (after the next start). Password and PACK stay writable | 0 |
| | 4 | counter on (NTAG21x) | 0 |
| | 3 | counter needs the password (NTAG21x) | 0 |
| | 2–0 | **AUTHLIM**: wrong passwords allowed, 0 = no limit | 0 |
| password page | all | password | `FF FF FF FF` |
| PACK page | bytes 0, 1 | PACK; bytes 2, 3 write as `00` | `00 00` |

**AUTHLIM:** the tag counts wrong passwords, also across switching off. When the number is reached, the protected part is closed for good, also with
the right password. A right password before that sets the count to 0 (D).

**Text mirror:** while it is active, the tag puts its UID or counter as text over the user memory on every read. The stored bytes underneath cannot be
seen (D). An image of such a tag is not its content.

### Bits that never go back (D)

| place | rule |
|---|---|
| page 2 bytes 2, 3 | the new value is ORed to the old one. Bytes 0 and 1 of this page are not changed on a genuine tag |
| page 3 | ORed too |
| dynamic lock page, bytes 0–2 | ORed. One bit locks 2 pages on NTAG213 and UL21, 16 pages on NTAG215 and 216. Byte 3 reads `BD` |

## 6. NTAG I2C plus (D)

| page | content |
|---|---|
| 4–225 | user memory |
| 226 | dynamic lock |
| 227 byte 3 | AUTH0 |
| 228 byte 0 | access bits. **The limit is 2^AUTHLIM tries here, not AUTHLIM**; 0 = no limit |
| 229, 230 | password, PACK |
| 231 | protection of the wire side |
| 232 and up | configuration registers |

- The 2K type has more user memory in sector 1. Change: `C2 FF`, answer `A`; then sector number + `00 00 00`. **No answer within 1 ms means success.**
- The older I2C types (without "plus") have no password (P).
- Advice (S): read only. The last pages mean something else than on NTAG216, although the size is similar. Never write an image of one kind to the other.

## 7. Changeable copies

### What there is (P)

| kind | how the UID is written | how to recognise |
|---|---|---|
| direct write | normal WRITE to pages 0, 1, 2, **directly after one another** | many answer RATS (`E0`), which a genuine tag never does |
| direct write with password | the same after the password `B6 AA 55 8D` | the password is accepted |
| "NTAG21x" copy | own commands and password | not looked at; Proxmark has a script |
| USCUID-UL | direct write if its configuration allows it, else after a wake-up | RATS gives its 16 configuration bytes, in delivery state |
| UL-5 | direct write, **once only** | UID starts with `AA 55` before the first write, afterwards not recognisable |

Known answers to RATS: `0A 78 00 81 02 DB A0 C1 19 40 2A B5`, or a block starting with `85 00`.

- **Wrong BCC can make a copy unreachable:** many of them send bytes 3 of page 0 and 0 of page 2 as they are, without checking (P). Calculate both,
  never take them from an image without checking (S).
- **UL-5:** write page 2, then 1, then 0. Page 0 locks the UID (P). Lock bits and OTP behave as on a genuine tag, so leave them out of page 2 at first (S).

### Passwords of copies

| password | used by | mark |
|---|---|---|
| `B6 AA 55 8D` | copies of the maker of the X6 ("CopyKEY") | P, V |
| `FF FF FF FF` | delivery state of genuine tags | D |
| `00 00 00 00` | tried by the reference firmware and the maker's program | V |
| `4E 45 78 54` | "NExT" implants | P |

The reference firmware tries them in this order: the first always; the second and the third only if the blank already has the UID of the image; then all three and the
password stored with the image, if image and blank have the same size and the image has one (V).

### USCUID-UL (P)

| | |
|---|---|
| read the configuration | `E0 50` (as RATS), or `E1 00` after a wake-up: 16 bytes |
| write it | `E2`, offset 0–3, 4 bytes |
| wake up | 7 bits `40`, then `43`; or 7 bits `20`, then `23` |
| hidden pages | `F2`–`F4` counters, `F6` ATQA and SAK, `F8`–`FF` signature; WRITE after the wake-up |
| **never send** | `F0 00`, `F1 00`, `F6 00`: they overwrite the whole memory and the configuration |

| configuration in delivery state | plays |
|---|---|
| `850000A0 00000AC3 00040301 01000B03` | UL11 |
| `850000A0 00000A3C 00040301 01000E03` | UL21 |
| `850000A0 0A000A00 00000000 00000000` | Ultralight C |
| `850085A0 00000AA5 00040402 01000F03` | NTAG213 |
| `850000A0 00000A5A 00040402 01001103` | NTAG215 |
| `850000A0 00000AAA 00040402 01001303` | NTAG216 |

Byte 6 = `0A` allows direct writing of pages 0–3. Bytes 8–15 are the version answer. The same chip with Mikron's version is sold as "UL-2" and "Ultra".
Advice (S): read the configuration to name the blank, never change it.

### Which blank for which card

The maker's choice (V). It fits the sizes above (S).

| card | blank |
|---|---|
| Ultralight, Ultralight C, UL11, Nano | UL11 |
| UL21 | UL21 |
| NTAG210, 212, 213 and its variants | NTAG213 |
| NTAG215 | NTAG215 |
| NTAG216, NTAG I2C | NTAG216 |

Two rows are doubtful (S): Ultralight C has 48 pages and another authentication, so UL11 holds only its first 16 pages. And NTAG I2C on NTAG216 gives
another version and wrong last pages.

### More from Proxmark3 (P)

Source: Proxmark3 (Iceman), `doc/magic_cards_notes.md`, `client/src/cmdhfmfu.c` (its blank test), `armsrc/mifarecmd.c`, and the scripts
`client/luascripts/hf_mfu_magicwrite.lua`, `hf_mfu_ultra.lua`, `hf_mfu_setuid.lua`, `client/pyscripts/hf_mfu_uscuid.py`. Facts only.
CRC values recalculated (S).

#### Kinds and how to recognise them

| kind | recognise, without writing | how the UID is written |
|---|---|---|
| direct write (UL, UL-C, NTAG213 "DirectWrite") | RATS answered: ATS `0A 78 00 81 02 DB A0 C1 19 40 2A B5` (+ CRC) | WRITE (`A2`) of pages 0, 1, 2 in one session, nothing between |
| UL EV1 direct write | ATS of 18 bytes starting `85 00 00 A0`: really the USCUID-UL configuration | the same |
| USCUID-UL (also UL-2, Ultra, UL-Y) | ATS of 18 bytes = 16 configuration bytes + CRC; bytes 8–15 a known version answer | direct write if byte 6 = `0A`; otherwise WRITE after the wake-up |
| "NTAG21x" (own commands) | after select, `30 F0` + CRC (`30 F0 8D 5F`) answered with 16 bytes + CRC; a genuine tag refuses | direct write of pages 0–2, after `1B` + password if it is protected |
| Gen1a UL | `40` (7 bits) answered `A`, then `43` answered `A` | each page: `40`, `43`, then `A2` page + 4 bytes + CRC; Proxmark wakes it again before every page |
| Gen1b UL | `40` answered, `43` not | the same with `40` alone |
| UL-5 | before its first write: UID starts `AA 55`, version `00 34 21 01 01 00 0E 03`, signature all zero. Afterwards not recognisable | direct write, pages 2, 1, 0, **once** |
| Gen4 "ultimate" | `CF 00 00 00 00 CC` + CRC (`CF 00 00 00 00 CC 29 01`) answered with a version | own `CF` commands; for recognising only |

- The FM11NT082C has real memory at page `F0`, so the "NTAG21x" test reads it as a magic tag; Proxmark skips the test for that chip (P).
- A locked-down "NTAG21x" answers `30 F0` with the 4-bit NAK `4`, as a genuine tag does; then only `1B` + its password opens it (P).
- Proxmark's test for direct write without an ATS, a short write to page 0, is never sent by its code (S, from the code path).
- Version answers: `00 34 21 ..` is Mikron (Russia), used by UL-2, Ultra, UL-Y, UL-5; NXP's is `00 04 ..` (P).

#### "NTAG21x" (own commands), its hidden pages

All with ordinary READ (`30`) and WRITE (`A2`), after select and, if protected, `1B` + password (P).

| page | content |
|---|---|
| `F0` | PWD (4 bytes) |
| `F1` | PACK in bytes 0–1, then `00 00` |
| `F2`–`F9` | signature, 32 bytes; `30 F2` and `30 F6` read it |
| `FA`–`FB` | version answer, 8 bytes |
| `FC` | byte 0: memory type, `00` NTAG213, `01` NTAG215, `02` NTAG216; then `00 00 00` |

- It fully plays NTAG213, 213F, 215, 216, 216F; UL EV1, NTAG210/212 and NTAG I2C only in part (P).
- UID: pages 0–2 by ordinary WRITE; page 2 byte 1 is `48` (P).
- Changing `FC` changes where the configuration pages lie: for 213 at `29`/`2A`, 215 at `83`/`84`, 216 at `E3`/`E4` (S from the script's defaults).

#### USCUID-UL, more (P)

| | |
|---|---|
| configuration bytes 0–1 | `7A FF`: wake-up on; `85 00`: off |
| byte 2 | `00`: wake-up `40`/`43`; `85`: `20`/`23` |
| byte 3 | `A0`: RATS answers with the configuration, and it can be changed without wake-up |
| byte 4 | authentication: `00` password (EV1/NTAG), `0A` 3DES (UL-C) |
| byte 5 | unknown (?) |
| byte 6 | `0A`: pages 0–3 writable directly |
| byte 7 | size, a preset: `C3` UL11, `3C` UL21, `00` UL-C, `A5` NTAG213, `5A` NTAG215, `AA` NTAG216, `55` unknown 238 pages |
| bytes 8–15 | version answer |

| hidden page | content |
|---|---|
| `F0`, `F1`, `F5` | unknown, usually `00` |
| `F2`, `F3`, `F4` | counters 0, 1, 2 (3 bytes) and their tearing byte, delivered `00 00 00 BD` |
| `F6` | ATQA byte-reversed (`44 00` = ATQA `0044`), SAK of level 1 (`04`), SAK sent |
| `F7` | `88`, `AF`, `00 00` |
| `F8`–`FF` | signature, 32 bytes |

- Hidden pages are read with `30` and written with `A2` **after a wake-up** (P).
- **Contradiction in P:** reading the configuration is listed as `E0 50` + CRC (`E0 50 BC A5`) in the command list and the Python script,
  but the example after a wake-up uses `E1 00`. On a Classic USCUID `E1` writes the configuration (?). Use `E0 50` (S).
- Writing the configuration: `E2`, offset 0–3, 4 bytes, + CRC, one block at a time (P). Not needed for copying (S).
- The `40`/`43` wake-up worked every time in Proxmark's tests, `20`/`23` not always (P).

#### UL-2, Ultra, UL-Y, UL-5 (P)

| kind | delivered configuration | notes |
|---|---|---|
| UL-2, 20 pages | `850000A0 00000AC3 00342101 01000B03` | direct write 0–2 |
| UL-2, 41 pages ("UL-21", "Ultra" in China) | `850000A0 00000A3C 00040301 01000E03` | the same |
| UL-2, 44 pages | `850000A0 00000A5A 00342101 01000E03` | the same |
| UL-Y | `850000A0 AA000A5A 00000000 00000000` or `.. 00342101 00000000` | 16 pages readable, NTAG215 configuration |
| Ultra (RU) | `850000A0 00000A3C 00342101 01000E03` (notes contradict: ATS shown with `0004..`) (?) | config closed on newer ones |
| UL-5 | closed | UID once |

- Proxmark's Ultra script: select, `1B` + password if one, GET_VERSION must be `00 34 21 01 01 00 0E 03`; writes pages 3–`23`, then PWD
  `27`, PACK `28`, then `24`–`26`, then pages 2, 1, 0 in **one** session (P).
- To clear the lock bytes of page 2 on an Ultra it sends HALT (`50 00`), then `40`/`43`, then the WRITE of page 2 (P).
- UL-5 is a USCUID-UL with its configuration closed; after page 0 it is an Ultralight EV1 apart from the version (P).

#### Never send (P)

| command | effect |
|---|---|
| `F0 00`, `F1 00`, `F6 00` + CRC after a USCUID-UL wake-up | memory and configuration to `00`, `FF` or `55` |
| `E2` with byte 0–1 other than `7A FF` or byte 7 changed | wake-up gone or another size |
| WRITE of page 0 on a UL-5, page 3 (OTP) or lock bytes on any of these | final, as on a genuine tag |
| `A2 FC` on an "NTAG21x" | another memory type; its data no longer fits (S) |
| more than one wrong `1B` on any copy, if AUTHLIM is unknown | the tag may lock (S, section 8) |

### What the reference firmware does (V)

From the reference session, read in the reference firmware's code (a helper read it; password and constants checked by the reference session). The NTAG part was not compared
instruction by instruction with the maker's program.

- **No kind is told apart.** The only "magic" sign is that the tag accepts `1B B6 AA 55 8D`. No RATS, no READ_SIG (`3C`), no backdoor command.
  UL11, UL21, N213, N215, N216 are only advice texts chosen from the **source's** type (V).
- **Conflict V/P:** P tells direct write, USCUID-UL, "NTAG21x", Gen1a UL and UL-5 apart without writing (above); the reference firmware writes blind. Decide.

| step | image clone | new UID only (7 bytes, after the Mifare steps) |
|---|---|---|
| 1 | select; GET_VERSION `60` + CRC, 8 bytes or abort | select; `60` (on failure select again and go on) |
| 2 | type from bytes 2–6 against a table of 20 rows (`04 04 01 00 0F` NTAG213, `04 04 01 00 13` type 18, `03 01 01 00 0B`/`0E` UL EV1) | AUTHLIM check if `60` answered |
| 3 | CFG1 by `30`, for AUTHLIM | `1B B6 AA 55 8D`, 2 bytes back required |
| 4 | password tries, then `A2` writes | pages 0, 1, 2 |

- Commands: `A2` page + 4 bytes + CRC → 4-bit `A`; `1B` + 4 bytes + CRC → 2 bytes required, PACK never compared; `30` page → 16 bytes. No
  compatibility write (`A0`), no backdoor write (V).
- **New UID:** page 0 = U0 U1 U2 (`88` ⊕ U0 ⊕ U1 ⊕ U2); page 1 = U3–U6; page 2 = (U3 ⊕ U4 ⊕ U5 ⊕ U6) `00 00 00`. CC and configuration
  untouched (V).
- **Conflict V/P:** the reference firmware writes the internal byte of page 2 as `00`; Proxmark's scripts write `48` and keep the old one (P).
- **Passwords**, each behind a field reset and new select: `B6AA558D` always first; full image of the same size: then `FFFFFFFF`, `00000000`, the
  image's own PWD; otherwise, if the target already has the image's UID: `FFFFFFFF`, `00000000`; CFG1 unreadable: `B6AA558D` only. One must
  work or nothing is written (V). Same as "Passwords of copies" above.
- **Image clone:** pages 0–2 rebuilt from the image's UID with new BCCs, page 2's internal byte from the image. Static lock bytes go out as zero in
  the main pass; afterwards page 2 is written again with the **source's** lock bytes if they are not zero, result ignored. Pages 0 to N−1 upwards,
  verbatim, CC, dynamic lock, CFG0, CFG1 included; AUTH0, AUTHLIM, CFGLCK not cleaned. The reference firmware's own images end at CFG1, so PWD and PACK only
  come from a "full" image with both last pages; where such images come from is not known (V, ?).
- **Conflict V/advice:** sections 8 and 9 say lock bits, CFGLCK, AUTHLIM and AUTH0 only on request and last; the reference firmware copies them without asking (V, S).
- **Refused before any write (V):** GET_VERSION fails or target type 0; image empty or larger than the target **+ 1 page**; known image type with
  more pages than the target; image type 0 with more than 16 pages (in effect always refused, S); mirrored source (NTAG types with MIRROR_CONF
  ≠ 0 and MIRROR_PAGE > 3); target AUTHLIM (CFG1 byte 0 & 7) ≠ 0 on UL EV1 and NTAG21x, on both paths; NTAG I2C has no AUTHLIM check.
- **V/table of section 8:** "larger than the tag" there, "+ 1 page" allowed here (?).
- Signature and version are never written (V). P has ways for USCUID-UL and "NTAG21x" (above).
- **Success:** 4-bit `A` only, no read-back. A failed page is not retried: counted, field reset, select, PWD_AUTH again, next page. "All written" and
  "some failed after one worked" both count as success (V).
- The Mifare seal (`mifare_blanks.md`) also runs after a clean NTAG clone. An NTAG should ignore it (S). A USCUID-UL may answer `E0 00` (it is
  RATS) or the wake-up of step 2; nothing is written unless its 16 bytes match UFUID or PFUID (S).


Before the first write. The first four are for the image, the others for the tag on the reader.

| refuse | why | the reference firmware |
|---|---|---|
| image not completely read | the rest would be missing without a sign | yes |
| image with an active text mirror | its user memory is not the real one | yes, for the NTAG213, 215 and 216 kinds |
| image larger than the tag | user data would land in lock and configuration pages | yes |
| image of unknown type with more than 16 pages, except onto an Ultralight C | the meaning of its last pages is unknown | yes |
| **tag with AUTHLIM other than 0**, before any password | wrong passwords are counted for good | yes |
| more than **one** password, if AUTHLIM cannot be read | the same | yes, only `B6 AA 55 8D` |
| genuine tag when the same UID is wanted | pages 0 and 1 are refused; the rest would be written for nothing | no, reported afterwards |
| tag of another type, even if larger | configuration lies at other pages. NTAG213 onto 216 puts pages 40–44 into user memory | no |

A smaller image onto a larger tag can be allowed for the **user pages only** (S).

Never copy without asking (S):

| what | why |
|---|---|
| AUTH0 and PROT, if the password is not known | the copy would have another password than the original, or `00 00 00 00` from the image |
| password and PACK from an image where they are `00` | they were not readable, not zero |
| CFGLCK, AUTHLIM | final, or dangerous on the next try |
| lock bits, page 3 | final |

## 9. Order for writing

Advice (S), unless marked. The reference firmware writes upwards from page 0 with the lock bits of page 2 cleared and writes them last (V).

| step | what | if it fails |
|---|---|---|
| 1 | select, type, AUTHLIM; password only if needed | stop |
| 2 | pages 0, 1, 2 in a row, with calculated BCC and **lock bits 0**; UL-5: 2, 1, 0 | stop: not a changeable tag |
| 3 | field off, select again, compare the UID | stop |
| 4 | user pages from 4 | select again, password again, once more; then stop |
| 5 | read back and compare | report the pages |
| 6 | password, PACK, if known and wanted | stop before step 7 |
| 7 | CFG1, then CFG0 with AUTH0 | |
| 8 | dynamic lock, page 3, lock bits of page 2, only if wanted | |

Protection comes last because AUTH0 can close the pages that are still to be written. If the tag loses the field in the middle, starting again at step 1
does no harm up to step 5.

## 10. What was tried

| what | result | mark |
|---|---|---|
| reading a genuine NTAG213 | pages 0–42, all 43 (password and PACK are left out) | U |
| writing it back to the same tag | 41 written; pages 0 and 1 refused; afterwards all 43 unchanged | U |
| image of NTAG216 size onto NTAG213 | refused before writing | U |
| image with active text mirror | refused before writing | U |
| tag with AUTHLIM | refused, in the simulator only | V |
| **a changeable copy of any kind** | **never tried** | |
| NTAG213 image onto a larger tag, plain Ultralight, Ultralight C, NTAG I2C | never tried | |

## 11. Not known, cheap to find out

| what | how |
|---|---|
| does the sample blank accept `B6 AA 55 8D` | first read CFG1; if AUTHLIM is 0, one PWD_AUTH |
| what kind of blank it is | GET_VERSION, then RATS after a new select |
| does the maker's blank ("N213") take pages 0–2 only with the password | WRITE of page 0 with its own content, without a password |
| page count of NTAG210 micro | READ upwards until it is refused |

Sources: `https://www.nxp.com/docs/en/data-sheet/NTAG213_215_216.pdf`, `https://www.nxp.com/docs/en/data-sheet/MF0ULX1.pdf`,
`https://www.nxp.com/docs/en/data-sheet/NT3H2111_2211.pdf`, and the Proxmark3 notes on changeable cards (`magic_cards_notes.md`).

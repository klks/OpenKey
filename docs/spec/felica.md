# FeliCa: reading, FeliCa Lite-S, answering as a card

Written from public documents only: Sony's FeliCa manuals and Fudan's FM17550 manual. No other firmware or library was read.
Only reader 1 (back) can do this, and only with an FM17550 in U5 (`37` = `88`, `card_mode.md` section 9). The FM17580 has no
FeliCa (`reader_hf.md` section 7, `abilities.md`).

| mark | meaning |
|---|---|
| **D** | manufacturer's document, looked up; the key and section follow, e.g. D CUM 4.4.2 |
| **S** | conclusion or arithmetic of this file |
| **U** | measured: on the unit, FM17550 in U5, or, where the text says "a Standard card" or "a Lite-S", on that card with a Proxmark as reader |
| **?** | not known or not in the documents at hand; the text says why |

| key | document |
|---|---|
| D17550 | Fudan FM17550 technical manual 1.0 (Chinese, February 2014), `FM17550_um(1).pdf`; the manual meant by D17550 in `card_mode.md` |
| DS17550 | Fudan FM17550 short data sheet (English), `FM17550.pdf`: ISO 14443-A reader only, no FeliCa |
| CUM | Sony, FeliCa Card User's Manual, Excerpted Edition, 2.3 (FeliCa Standard cards) |
| LSM | Sony, FeliCa Lite-S User's Manual 1.4 (RC-S966) |
| CODES | Sony, FeliCa Technology Code Descriptions M619, 1.7 |
| HCEF | Sony, Host-based Card Emulation for NFC-F, Application Development Guidelines M1053, 1.02 |
| RC-S965, RC-S966 | Sony product data sheets of FeliCa Lite and FeliCa Lite-S |

ISO/IEC 18092, JIS X 6319-4 and the NFC Forum Digital Protocol and Type 3 Tag specifications were not at hand. CUM, LSM and CODES name
them as the standards behind FeliCa. Register numbers and values are hexadecimal. Multi-byte values are big endian unless a line says
little endian.

## 1. Air interface

| item | 212 kbit/s | 424 kbit/s | mark |
|---|---|---|---|
| bit time | 64/fc = 4.72 µs | 32/fc = 2.36 µs | D CUM 2.1, D17550 2.4 |
| reader to card | ASK 8 to 30 %, Manchester, MSB first | the same | D17550 table 2-2, CUM 2.1 |
| card to reader | load modulation > 12 % ASK, Manchester, **no subcarrier** | the same | D17550 table 2-2 |
| answer speed | the card answers at the speed of the command | | D LSM 2.1 |
| FeliCa Lite (RC-S965) | yes | **no** | D RC-S965 |
| FeliCa Lite-S, Standard | yes | yes, automatic switching | D RC-S966, RC-S965 |

### Frame

| field | bytes | content | mark |
|---|---|---|---|
| preamble | 6 | `00 00 00 00 00 00` | D CUM 2.2 |
| sync | 2 | `B2 4D` | D CUM 2.2 |
| LEN | 1 | bytes of packet data + 1 (LEN counts itself) | D CUM 2.2 |
| packet data | LEN − 1 | command code or answer code first | D CUM 2.3 |
| CRC | 2 | CRC-CCITT over LEN and packet data, polynomial x¹⁶+x¹²+x⁵+1, **start value `0000`**, sent high byte first | D CUM 2.2 |

- The CRC is the plain, non-reflected CRC-16 with start value 0 (S). Test values (S, calculated): `06 00 FF FF 00 00` → `09 21`;
  `06 00 FF FF 01 00` → `3A 10`; `06 00 88 B4 00 00` → `F7 25`; `06 00 FF FF 00 03` → `39 42`.
- One byte at 212 kbit/s takes 37.7 µs. A Polling command with preamble and CRC (16 bytes) takes 0.60 ms, a Polling answer
  without request data (28 bytes) 1.06 ms (S).

## 2. The FM17550 for FeliCa

### What the chip does itself

| point | fact | mark |
|---|---|---|
| sending | the MCU writes LEN and the data into the FIFO. The chip adds preamble and sync, and adds the CRC if TxCRCEn is set. Preamble and sync must not be written | D17550 2.4.1 |
| CRC preset | in any protocol the chip picks the preset from TxMode/RxMode itself. CRCPreset in ModeReg is for the CalcCRC command only | D17550 3.2.2.2 note |
| CalcCRC for FeliCa | ModeReg bits 1–0 = `00` (preset `0000`); MSBFirst (bit 7) also turns the result bits round | D17550 3.2.2.2, 5.7.4 |
| receiving | the first FIFO byte of a FeliCa packet is LEN | D17550 5.7.1 |
| length check | FelNFC1 `1A` DataLenMin and FelNFC2 `1B` DataLenMax, both in steps of 4 bytes. A packet out of range is not put into the FIFO and the receiver keeps listening | D17550 3.2.2.11, 3.2.2.12, 5.7.3 |
| several answers in a row | RxMultiple (`13` bit 2) = 1: the receiver stays on and appends a copy of ErrorReg after each packet; it must be stopped by a new command. A Polling answer is 18 or 20 bytes + 1 error byte, so the 64-byte FIFO holds 3 | D17550 3.2.2.4, 5.7.1 |
| timer | f = 13.56 MHz / (2 × TPrescaler + 1), TPrescaler 12 bits over `2A` bits 3–0 and `2B`; TAuto starts it at the end of sending | D17550 3.2.3.11 |
| example | TPrescaler `0A9` = 169 → 40.0 kHz, 25 µs per count (S) | S |

### Registers

| reg | name | bits that matter | reader 212 | reader 424 | mark |
|---|---|---|---|---|---|
| `12` | TxMode | 7 TxCRCEn, 6–4 TxSpeed (`000` 106, `001` 212, `010` 424), 3 InvMod, 1–0 TxFraming (`10` = FeliCa and 212/424 passive) | **`92`** | **`A2`** | D17550 3.2.2.3 |
| `13` | RxMode | 7 RxCRCEn, 6–4 RxSpeed, 3 RxNoErr, 2 RxMultiple, 1–0 RxFraming (`10` = FeliCa) | **`92`**, or `9A` to drop streams under 4 bits | **`A2`** / `AA` | D17550 3.2.2.4 |
| `15` | TxAuto | 6 Force100ASK | **`00`**: FeliCa needs 8–30 % ASK; ISO 14443-A uses `40` (`reader_hf.md` 4) | the same | D17550 3.2.2.6, table 2-2; S |
| `27` | GsNOn | 7–4 CWGsNOn, 3–0 ModGsNOn: N driver without and with modulation | CWGsNOn `F` as for 14443-A; ModGsNOn to be tuned (?) | | D17550 3.2.3.8 |
| `28` | CWGsP | 5–0 P driver without modulation; reset `20` | `3F` as for 14443-A | | D17550 3.2.3.9, `reader_hf.md` 4 |
| `29` | ModGsP | 5–0 P driver during modulation, "to set the modulation depth"; reset `20` | to be tuned (?) | | D17550 3.2.3.10 |
| `24` | ModWidth | Miller pulse width for 106 kbit/s only; reset `26` | not used | | D17550 3.2.3.5 |
| `19` | Demod | 7–6 AddIQ, 5 FixIQ, 3–2 TauRcv, 1–0 TauSync; manual reset `4D`, the unit reads `5D` | no value given for FeliCa (?) | | D17550 3.2.2.10; `card_mode.md` 3 |
| `26` | RFCfg | 6–4 RxGain (`100` 33 dB … `111` 48 dB) | `48` reset; more gain if answers are weak (?) | | D17550 3.2.3.7 |
| `1D` | ManualRCV | 2 ManualHPCF = 0: the high-pass filter follows the receive speed by itself | `00` | | D17550 3.2.2.14 |
| `1A` | FelNFC1 | 7–6 FelSyncLen (`00` = sync `B2 4D` only), 5–0 DataLenMin | `00` | | D17550 3.2.2.11 |
| `1B` | FelNFC2 | 7 WaitForSelected, 6 ShortTimeSlot, 5–0 DataLenMax (0 = up to 256 bytes) | `00` | | D17550 3.2.2.12 |
| `11` | Mode | 6 DetectSync: 106 kbit/s NFCIP-1 only, keep 0 | reset `3F` kept | | D17550 3.2.2.2 |
| `14` | TxControl | field on | `83` as for 14443-A | | `reader_hf.md` 4 |

- The manual gives **no recommended set** of `19`, `26`, `27`, `29` for FeliCa. The values for depth and gain are a first try (?): field on,
  ModGsP from `00` to `3F` and ModGsNOn from `0` to `F`, Polling a FeliCa card each time; keep the middle of the working range.
- Text in D17550 that does not fit the rest: "TxCRCEn may only be 0 at 106 kbit/s" (3.2.2.3; ISO 14443-A select uses TxCRC at 106 on the unit,
  `reader_hf.md` 5); "CollErr is always 1 at 212 and 424" (3.2.1.7); "DataLenMax 1 = no limit" in 5.7.3 against "0 = 256 bytes" in 3.2.2.12.
  Ignore CollErr in FeliCa, use the CRCErr and ProtocolErr bits and the length (S).
- With DetectSync set, a wrong length byte sets ProtocolErr at 212/424 (D17550 3.2.1.7).
- Whether the FIFO keeps the 2 CRC bytes of a FeliCa answer with RxCRCEn set: ? For ISO 14443-A it does not (`reader_hf.md` 2, U).
- Switching from ISO 14443-A to FeliCa: change `12`, `13`, `15`; 10 ms with the field on before the first command (`reader_hf.md` 4) is
  less than a card needs, see below.

### FIFO and packet sizes (S)

| exchange | bytes in the FIFO incl. LEN | fits 64 |
|---|---|---|
| Polling answer with request data | 20 (+1 error byte with RxMultiple) | yes |
| Read Without Encryption answer, n blocks | 13 + 16 n | n ≤ 3 |
| Request Service command / answer, n nodes | 11 + 2 n | n ≤ 26 |
| Write Without Encryption, 1 block, 2-byte element | 32 | yes |

Read more than 3 blocks at once only when the FIFO is emptied while receiving (WaterLevel `0B`, HiAlert in `07`) (S).

## 3. Reading

### Start and gaps

| point | value | mark |
|---|---|---|
| field on before the first Polling | ≥ 20.4 ms (card start-up 20 ms max). Earlier is allowed, then retry | D CUM 2.4.1 |
| card listens after its answer | ≤ 106 × 64/fc ≈ 500 µs | D CUM 2.4.2 |
| gap before the next command | ≥ (106 × 64 + 16)/fc ≈ 501 µs after an answer; after Polling, after the last time slot | D CUM 2.4.2 |

### Polling (`00`), NFC Forum name SENSF_REQ

| command | bytes | meaning | mark |
|---|---|---|---|
| code | 1 | `00` | D CUM 4.4.2 |
| system code | 2 | `FF` in either byte is a wildcard; `FFFF` makes every card answer (system 0 of a card with several) | D CUM 4.4.2 |
| request code | 1 | `00` none, `01` system code, `02` communication performance | D CUM 4.4.2 |
| time slot | 1 | `00`, `01`, `03`, `07`, `0F` = 1, 2, 4, 8, 16 slots; other values undefined | D CUM 4.4.2 table 4-6 |

| answer | bytes | mark |
|---|---|---|
| code `01` | 1 | D CUM 4.4.2 |
| IDm | 8 | |
| PMm | 8 | |
| request data | 0 or 2: the system code, or `00 xx` communication performance (bit 0: 212, bit 1: 424, bit 7: automatic speed detection). Missing if the card does not support the request | D CUM tables 4-7, 4-8 |

- On air (S): `06 00 FF FF 01 00` + CRC. Answer `12 01` + IDm + PMm + CRC, or `14 01` … + 2 bytes.
- **Time slots:** the first slot starts 512 × 64/fc ≈ **2.417 ms** after the command, each is 256 × 64/fc ≈ **1.208 ms** wide; the card
  answers in one slot chosen at random (D CUM 2.3.5). Wait 2.417 + 1.208 × slots ms, e.g. 3.63 ms for `00` and 7.25 ms for `03` (S).
- Polling only when the card is in Mode 0; otherwise it stays silent (D CUM 4.4.2). A field off and on brings it back (S).
- OpenKey DETECT (S): `FFFF`, request `01`, slot `00`; with several cards slot `03` and RxMultiple.

### IDm and PMm

| bytes | name | content | mark |
|---|---|---|---|
| IDm 0–1 | manufacturer code | upper 4 bits of byte 0 = system number on the card | D CUM 2.3.4, CODES 1.1 |
| IDm 2–7 | card identification number | | D CODES 1.1 |
| PMm 0 | ROM type | | D CUM 2.3.4 |
| PMm 1 | IC type | identifies the chip product | D CUM 2.3.4 |
| PMm 2–7 | maximum response time parameters, one byte per command group | | D CUM table 2-5 |

PMm byte k here is D(8 + k) in Sony's numbering.

| manufacturer code | meaning | mark |
|---|---|---|
| `01FE` | random IDm as in ISO/IEC 18092 (NFCIP-1) | D CODES table 1-1 |
| `02FE` | the IDm range of Android HCE-F: `02FE000000000000`–`02FEFFFFFFFFFFFF` | D CODES table 1-1, HCEF 2.4 |
| `03FE` | rule defined by Sony; data format code in IDm bytes 2–3 (FeliCa Plug) | D CODES table 1-1, 4 |
| `*4FE`, `*6FE` | Sony rule with a random part (Random ID option) | D CODES table 1-1, CUM 1.1 |
| other | defined by the card maker | D CODES table 1-1 |

- Sony: do not identify a FeliCa Lite-S by its manufacturer code (D LSM 2.3.2).
- IC code `FFFF` is used by JIS X 6319-4:2016 and the NFC Forum; `01 FE` (ROM type `01`, IC type `FE`) is Android HCE-F (D CODES 2.2, HCEF 4.2).

| PMm byte | command group | n in the formula | mark |
|---|---|---|---|
| 2 | Request Service (v2), Get Node Property | number of nodes | D CUM table 2-5 |
| 3 | Request Response, Search Service Code, Request System Code, … | 0 | |
| 4 | Authentication1/2 | nodes / 0 | |
| 5 | Read Without Encryption, Read | number of blocks | |
| 6 | Write Without Encryption, Write | number of blocks | |
| 7 | issuance commands | 0 | |

**Time limit** = T × ((B + 1) × n + (A + 1)) × 4^E ms, T = 256 × 16/fc ≈ 0.3020 ms; in the byte E = bits 7–6, B = bits 5–3, A = bits 2–0.
Measured from the end of the command to the end of the answer's sync (D CUM 2.3.4, figures 2-5, 2-6). The card may take longer for some
commands (same section).

- Example (S): byte `43`, n = 1: E = 1, B = 0, A = 3 → 0.302 × 5 × 4 = 6.04 ms; n = 4 → 9.66 ms.
- Add the answer's own length after its sync to the limit for the FIFO to fill (S): 13 + 16 n bytes × 37.7 µs.
- Lite-S uses only bytes 5 and 6; the others are fixed (D LSM 2.3.2).

### Commands for finding and reading data

All need the IDm after the code; a card answers only commands with its own IDm (D CUM 2.3.5).

| command | code / answer | command data | answer data | mark |
|---|---|---|---|---|
| Request Response | `04` / `05` | IDm | IDm, mode `00`–`03` | D CUM 4.4.4 |
| Request System Code | `0C` / `0D` | IDm | IDm, count n, n system codes from system 0 upward | D CUM 4.4.8 |
| Request Service | `02` / `03` | IDm, n (1–32), n area or service codes **little endian**; `FFFF` = the system | IDm, n, n key versions little endian; **`FFFF` = does not exist** | D CUM 4.4.3 |
| Search Service Code | `0A` / `0B` | not in the public manual: "disclosed under separate agreement" | | D CUM 4.4.7 |
| Read Without Encryption | `06` / `07` | IDm, m (1–16), m service codes little endian, n, block list | IDm, status 1, status 2; if status 1 = `00`: n, 16 n bytes | D CUM 4.4.5 |

- **Several systems:** Request System Code, then Polling with each system code. Each system has its own IDm, upper nibble = system number
  (D CUM 2.3.4, 3.2.4).
- Commands not supported by a card get no answer at all on Lite-S (D LSM 2.3.2, U: `02`, `04`, `0C`); a Standard card's behaviour for unknown codes: ?

### How cards answer odd commands (U)

A Standard card (PMm `05 31 43 45 46 82 B7 FF`, systems `0003`, `FE00`, `86A7`) and a Lite-S (IC type `F1`, as from the factory), reads and service queries only.

| point | Standard | Lite-S |
|---|---|---|
| bytes behind the end of `02`, `04`, `06`, `0C`, `00` | ignored (with `06` 1, 2 and 16 tried) | ignored after `00` and `06` (1 and 16 tried) |
| too short, a block list or service list shorter than its number | no answer | no answer |
| services in a read: 0 or too many | `FF A1`, over 16 | `FF A1`, over 1 |
| blocks in a read: 0 or too many | `FF A2`, over 15 | `FF A2`, over 4 |
| a read that ends with the number of blocks, 0 | `FF A2` | no answer |
| nodes in a Request Service | 1 to 32; 0, 33 or fewer codes than the number: no answer | no answer at all |
| Polling with request code `03` | as `00` | as `00` |

Both counts come before the length. Then **a read is checked entry by entry** in the order of the block list. The first entry with a fault is
told, whatever is wrong with those behind it. Within an entry the first of these:

| check | status 2 |
|---|---|
| access mode | `A7` |
| index into the service list | `A3` |
| the service that this entry uses: there | `A6` |
| the same: to be read without a key | `A5` |
| the block | `A8`; a Lite-S also `B0`, `B1`, `B2`, section 4 |

- **Status 1 is a bit on both:** 1 << (entry mod 8), entries counted from 0; the ninth gives `01`. For a fault of a service too it is the entry that
  uses it, not the place in the service list.
- A service that no entry uses is not checked: locked or unknown ones there do no harm. The same code twice, the same block twice: both are fine.
- A Standard card gives `A5` for a code with attribute `00`, an area's, whether that area exists or not; `A6` for attributes `01` and `3F` and for
  `FFFF`. A Lite-S gives `A6` for `0000`, `0008` and `000A`.
- Key versions are real numbers: `0003` for every node of `0003` and `86A7` (area `0000`, the system `FFFF`, open and locked services alike),
  `0000` in `FE00`.

| answer time, end of command to start of answer | Standard | Lite-S |
|---|---|---|
| Request Response; Request System Code | 1.7; 1.9 ms | none |
| read, 1 block | 3 ms | 0.49 ms |
| each block more | about 0.35 ms | about 0.1 ms |
| 1 block, 16 services in the list | 13 ms | |
| refusal | 2.3 ms for a count, 3 ms and more for an entry | 0.46 ms |
| Request Service, 1 node; 26 nodes | 2.4; 18 ms | none |

### Service code

Service code = service number (upper 10 bits) and attribute (lower 6 bits), sent **little endian** (D CUM 3.4.1, 4.4.5; LSM 6.3.2 sends
`000B` as `0B 00`).

| attribute | service | access | key needed | mark |
|---|---|---|---|---|
| `08` / **`09`** | random | read/write | yes / **no** | D CUM table 3-2 |
| `0A` / **`0B`** | random | read only | yes / **no** | |
| `0C` / **`0D`** | cyclic | read/write | yes / **no** | |
| `0E` / **`0F`** | cyclic | read only | yes / **no** | |
| `10` / **`11`** | purse | direct | yes / **no** | |
| `12` / **`13`** | purse | cashback/decrement | yes / **no** | |
| `14` / **`15`** | purse | decrement | yes / **no** | |
| `16` / **`17`** | purse | read only | yes / **no** | |

**Bit 0 of the attribute = 1: readable without a key** (S, from the table). Area codes have attribute `00` or `01` (D CUM table 3-1); area 0 =
`0000`, end `FFFE` (D CUM 3.3.2).

**Two services with one service number show the same blocks** where both are random, such as `1009` and `100B` (S). LSM 3.2 and its figure 3-20 say so of `0009` and
`000B` of a Lite-S; for a Standard card it is taken over from there, not from a document about it. What a write does to the
blocks of a cyclic or purse service is not in a document at hand (?).

### Block list element

| form | byte 0 | then | mark |
|---|---|---|---|
| 2 bytes | bit 7 = 1, bits 6–4 access mode `000`, bits 3–0 index into the service code list | block number, 1 byte | D CUM 4.2.1 |
| 3 bytes | bit 7 = 0, as above | block number, 2 bytes little endian | |

Example: block 3 of the first service = `80 03` (D CUM 4.2.2).

### Finding the open services (S)

Search Service Code would list them, but its format is not public (D CUM 4.4.7); its use is a guess (?). With public commands only:

1. Polling `FFFF`, request `01`. Request System Code; repeat for each system.
2. Request Service with every service number (0–3FF) and each key-free attribute `09 0B 0D 0F 11 13 15 17`: 8192 codes, 26 per command
   (FIFO) → 316 commands. With PMm byte 2 at a few ms per command this is about 1 to 3 s (S, ?).
3. A key version other than `FFFF` → the service exists (D CUM 4.4.3). Caution: a DES-only node whose key was deleted also gives `FFFF`
   (D CUM table 4-9).
4. For each found service: Read Without Encryption block 0, 1, 2 … (up to 3 per command) until status 2 = `A8` (block number beyond the
   service) (D CUM table 4-12).
5. The same scan with the even attributes shows services that need a key. List them as locked; their content cannot be read.

What a locked service gives: Read Without Encryption needs a key-free service, otherwise it is refused with status 1 ≠ `00` (D CUM 4.4.5, 4.5). Status 2
is `A5` on a Standard card (U). Area,
system, cyclic order and purse values of locked services stay unknown. Authentication1/2 need the keys (D CUM 4.2); OpenKey does not try them.

### Status flags

| status 1 | meaning | mark |
|---|---|---|
| `00` | done | D CUM 4.5.1 |
| `FF` | error not tied to a list entry | |
| other | the entry in error: either its number, or one bit per entry (bit 0 = 1st or 9th …). Lite-S: bits, bit 0 = 1st block. A Standard card: bits too (U) | D CUM 4.5.1, LSM 4.5.1 |

| status 2 | meaning | mark |
|---|---|---|
| `00` | done | D CUM table 4-11 |
| `01`, `02`, `03` | purse below zero / over limit, cashback too large, value outside limits | |
| `70` | memory error, fatal | |
| `71` | rewrite limit passed: a warning, the write was done | |
| `A1` | number of services wrong | D CUM table 4-12, for debugging only |
| `A2` | number of blocks wrong | |
| `A3` | block list: service index beyond the list | |
| `A4` | wrong service type or attribute | |
| `A5` | access not allowed | |
| `A6` | service does not exist | |
| `A7` | access mode wrong | |
| `A8` | block number beyond the service | |
| `A9` | write failed | |
| `B0`, `B1`, `B2` (Lite-S) | read: MAC and MAC_A together; not authenticated; MAC_A before RC was written. Write: `B1`, `B2` not authenticated; MAC, WCNT or RC wrong for Write With MAC | D LSM tables 4-5, 4-6 |

Sony says codes `80`–`FF` are only for debugging and differ between products (D CUM 4.5.2).

## 4. FeliCa Lite-S

### Recognising

| check | Lite-S | Lite (RC-S965) | Standard | mark |
|---|---|---|---|---|
| answers Polling with system code `88B4` | yes (also `12FC` if NDEF is on) | ? | not unless it has that system | D LSM 3.4, 3.1.9; CODES 3 |
| Polling, request `02` | `00 83` (212, 424, automatic) | 212 only, so not `x3` (?) | product-dependent | D LSM table 4-2; RC-S965 |
| answers Request Response `04` | **no**: only Polling, Read/Write Without Encryption and Authentication1 | ? | yes | D LSM 2.3.2, CUM table 2-4 |
| block `A0` (CRC_CHECK) readable | yes | ? | ? | D LSM 3.1.16 |
| PMm byte 1 (IC type) | `F1` (U) | `F0` (?) | many values, `31` on one (U) | not in the Sony documents at hand |

- Sony keeps the IC-type list to itself; CODES 2.2 says values other than `FFFF` are "managed by Sony". `F0` is only widely repeated (?).
  Decide by the behaviour above and show the IC type as a number.
- **Never send Authentication1 (`10`) to a card under test:** after it a Lite-S ignores Polling, Read and Write until the field goes off
  (D LSM 2.3.2).
- FeliCa Lite is described here only where LSM or RC-S965 say so. LSM 7.3: a Lite-S can be issued "the same as FeliCa Lite". Its memory
  map was not checked against a Lite manual (?).

### Services

| service code | access | mark |
|---|---|---|
| `0009` | read/write; reads only blocks with RW permission | D LSM 3.2, 4.4.3 |
| `000B` | read only; reads RO and RW blocks | D LSM 3.2 |

- Only one service per command; block list index always 0; access mode `000`; a 3-byte element must have its high byte `00` (D LSM 4.4.3, table 4-5).
- A service number other than that of SER_C is refused, except for the blocks `84` to `86`, where only the attribute counts (D LSM 3.1.8 to 3.1.10).
- **Read:** up to **4** blocks per command (D LSM 4.4.3). **Write:** 1 block, or 2 when the second is MAC_A (D LSM 4.4.4).
- Read with `000B` to see everything; write with `0009` (S).
- Each Write Without Encryption is all or nothing even if the power fails, for S_PAD, REG, ID, SER_C, CKV, CK, MC (D LSM 3.6.1).

What a read that cannot be answered gets (D LSM table 4-5; the order is entry by entry, section 3, U):

| cause | flags |
|---|---|
| shorter than the shortest command, another IDm, or the block list does not fit LEN | no answer |
| number of services not 1; of blocks not 1 to 4 | `FF A1`; `FF A2` |
| access mode not 0; index into the service list not 0 | bit of the entry, `A7`; `A3` |
| service number, or an attribute other than RW and RO | bit of the entry, `A6` |
| no such block, high byte of its number not `00`, or a read only block by `0009` | bit of the entry, `A8` |
| MAC and MAC_A in one list; needs authentication; MAC_A without RC written since power on | bit of the entry, `B0`; `B1`; `B2` |
| the memory cannot be read | `FF 70` |

MAC then MAC_A gives `02 B0`, so `B0` is the fault of the later one; MAC_A then MAC gives `01 B2` (U). MAC alone reads as `00`, and so does one with
only MACs in front of it; behind other blocks the card calculates it, also with no RC written (U). By `0009` MAC gives `A8` (U).

What a write that cannot be done gets (D LSM table 4-6; entry by entry, S, taken over from the reads; no write was sent to a card):

| cause | flags |
|---|---|
| shorter than the shortest command, another IDm, or list and data do not fit LEN | no answer |
| number of services not 1; of blocks not 1 or 2 | `FF A1`; `FF A2` |
| access mode not 0; index into the service list not 0 | bit of the entry, `A7`; `A3` |
| service number, or an attribute other than RW | `01 A6` |
| no block that can be written there: alone `00`–`0E`, `80`, `82`, `84`, `86`–`88`, `92`; with a second one `00`–`0E`, `86`, `87`, `92`, and the second is not MAC_A | bit of the entry, `A8` |
| read only, or needs a MAC and has none | `01 A8` |
| REG would grow | `01 A9` |
| needs authentication | `01 B1` |
| with MAC_A: RC not written, MAC or WCNT wrong | `02 B2` |
| the memory cannot be written; it was, but WCNT is high: a warning | `FF 70`; `FF 71` |

**WCNT** goes up by 1 at every write to S_PAD, REG, ID, SER_C, CKV, CK or MC, and to STATE if that needs MAC; not for RC (D LSM 3.1.13). While MC_ALL = `FF` it
stops at `FFFFFF` and there is no warning. After that it starts at 0 and stops at `FFFE00`; from `002711` on a plain write answers `FF 71` (D LSM table 3-3). That the value before the
write decides on the warning, and that writing the same data counts, is a reading of that text (S).

"RW" for a read by `0009` (D LSM table 3-1 and 3.1.12): S_PAD and REG by their bit in MC bytes 0 and 1; RC, MAC_A and STATE always; ID and
SER_C while MC_ALL = `FF`; CKV and CK then or with MC byte 5 = `01`; MC then or with byte 1 bit 7. Never: MAC, D_ID, SYS_C, WCNT, CRC_CHECK.

### Blocks

| block | name | bytes | factory value | plain write (MC still factory) | mark |
|---|---|---|---|---|---|
| `00`–`0D` | S_PAD0–13 | 16 | all `00` | yes, if its MC bit is RW | D LSM 3.1.1, 3.1.2 |
| `0E` | REG | 16 | all `FF` | only if RegA' ≤ RegA and RegB' ≤ RegB (bytes 0–3 and 4–7, little-endian unsigned); RegC (8–15) only together. Otherwise `01 A9` | D LSM 3.1.3, table 4-6 |
| `80` | RC | 16 | undefined | yes; read gives `00`; lost at power off; challenge for the MAC | D LSM 3.1.4 |
| `81` | MAC | 16 | | read only; MAC over the blocks read with it, `00` if it is read alone | D LSM 3.1.5 |
| `82` | ID | 16 | IDd in 0–7, `00` in 8–15 | bytes 8–9 DFC (data format code, `0000` if unused), 10–15 free; **bytes 0–7 accept a write but are not stored** | D LSM 3.1.6 |
| `83` | D_ID | 16 | IDd (= IDm) + PMm | read only, never changes | D LSM 3.1.7 |
| `84` | SER_C | 2 | `0000` | yes; upper 10 bits = the service number the card answers to. Sony: keep the default | D LSM 3.1.8 |
| `85` | SYS_C | 2 | `88 B4` | read only | D LSM 3.1.9 |
| `86` | CKV | 2 | `0000` | yes | D LSM 3.1.10 |
| `87` | CK | 16 | a fixed value ≠ 0 | yes; reads as `00`; the card key for MAC and authentication | D LSM 3.1.11 |
| `88` | MC | 16 | `FF FF FF 00 FF 00 …` | yes, bytes 0–12; **takes effect at the next power on** | D LSM 3.1.12 |
| `90` | WCNT | 3 used | `00 FE FF` | read only; counts writes | D LSM 3.1.13 |
| `91` | MAC_A | | | second block of a Write With MAC; MAC of reads | D LSM 3.1.14 |
| `92` | STATE | 16 | `00` | yes; lost at power off. Byte 0 EXT_AUTH, byte 8 POLL_DIS: `01` = no answer to Polling | D LSM 3.1.15 |
| `A0` | CRC_CHECK | 1 used | | read only: `00` memory good, `FF` bad | D LSM 3.1.16 |

- **The IDm of a genuine Lite-S cannot be changed** (D LSM 2.3.2 "IDm and PMm cannot be changed"; 3.1.7). Copying another card's IDm onto a
  Lite-S is impossible; WRITE can copy the user blocks only (S).
- LSM 4.4.4 lists `86h(CK), 87h(CKV)` among writable blocks, against 3.1.1 (`86` = CKV, `87` = CK). The block table is taken here (?).

### MC (block `88`), the irreversible part

| byte | name | effect | can be undone | mark |
|---|---|---|---|---|
| 0–1 | MC_SP_REG_ALL_RW | one bit per S_PAD0–13 (byte 0 bit 0 = S_PAD0 … byte 1 bit 5 = S_PAD13), byte 1 bit 6 REG, bit 7 MC bytes 0–1 and 6–12. 1 = RW, 0 = RO | **no**: a 0 is fixed at the next power off | D LSM 3.1.12, table 3-2 |
| 2 | MC_ALL | `FF` = system blocks (`82 83 84 86 87`) and MC 2–5 RW; `00` = RO and WCNT reset to 0 | **no**: `00` is fixed at power off; this ends the "1st issuance" | D LSM 3.1.12, 3.1.13, 7.3 |
| 3 | SYS_OP | `01` = also answer system code `12FC` (NDEF), `00` = only `88B4`. Request `01` then gives `12FC` to a Polling for `12FC`, `12FF` or `FFFC`, and `88B4` to `FFFF` (D LSM 4.4.2) | while MC_ALL = `FF` | D LSM 3.1.12 |
| 4 | RF_PRM | lower 3 bits are an RF parameter; **write only `07`** | | D LSM 3.1.12 |
| 5 | MC_CKCKV_W_MAC_A | `01` = CK and CKV need Write With MAC | while MC_ALL = `FF` | D LSM 3.1.12 |
| 6–7 | MC_SP_REG_R_RESTR | 1 = block needs authentication to read | **no**: a 1 stays | D LSM 3.1.12 |
| 8–9 | MC_SP_REG_W_RESTR | 1 = block needs authentication to write | **no** | |
| 10–11 | MC_SP_REG_W_MAC_A | 1 = block needs Write With MAC | **no** | |
| 12 | MC_STATE_W_MAC_A | `01` = STATE needs MAC | **no** | |
| 13–15 | | reserved, read `00` | | |

**What OpenKey refuses (S), so that no tag gets locked by accident:**

| write | rule |
|---|---|
| S_PAD0–13 | allowed |
| REG | allowed only when RegA and RegB do not grow (the card refuses otherwise); warn that a smaller value can never be raised again |
| RC, STATE | not needed for a copy; never write POLL_DIS = `01` |
| ID bytes 8–15 | allowed while MC_ALL = `FF` (DFC); bytes 0–7 are not stored anyway |
| SER_C | refuse: a new service number makes `0009`/`000B` stop working (D LSM 3.1.8) |
| CK, CKV | refuse in WRITE; they are keys, not card data |
| MC | **refuse** in WRITE. Any MC write that changes byte 0–2 bits towards 0, byte 6–12 bits towards 1, or byte 4 from `07` locks or harms the tag for good |
| SYS_C, D_ID, MAC, WCNT, CRC_CHECK | read only on the card |

- Before writing, read MC with `000B`: a 0 bit in bytes 0–1 means that block is RO; the card answers `01 A8` to a write (D LSM table 4-6).
- A copy that should look like the source with NDEF needs SYS_OP; leave it out of WRITE, it is MC (S).
- After MC_ALL = `00`, WCNT counts again from 0; at `FFFE00` Write With MAC ends, plain writes continue; status `FF 71` is a warning from
  `002710` on (D LSM table 3-3).

### Exchanges on air (D LSM 6.3, 7.3.7)

| step | packet data (without LEN and CRC) |
|---|---|
| Polling | `00 88 B4 00 00` → `01` IDm PMm |
| read CRC_CHECK | `06` IDm `01 0B 00 01 80 A0` → `07` IDm `00 00 01` + 16 bytes |
| read MC | `06` IDm `01 0B 00 01 80 88` |
| write S_PAD5 | `08` IDm `01 09 00 01 80 05` + 16 bytes → `09` IDm `00 00` |

## 5. Answering as a card (card mode)

The chip set-up is that of `card_mode.md` section 3 (FM17550 in U5): `0C` bit 4 (Initiator) = 0, `25` bit 7 = 1 (clock from the reader's field),
own field off. Do not wait for the field bit in `07` (`card_mode.md` 9).

### What the chip offers

| point | fact | mark |
|---|---|---|
| card side at 212/424 | reader → chip 8–30 % ASK Manchester; chip → reader load modulation > 12 %, Manchester | D17550 2.5.6, table 2-8 |
| AutoColl `0D` | handles the FeliCa Polling itself, then turns into Transceive. The FIFO then holds the first command after the Polling; Status2 `08` bit 4 TargetActivated = 1 | D17550 13.3.9 |
| its data | Configure `01` with 25 bytes in the FIFO: SENS_RES 2, NFCID1 3, SEL_RES 1, **Polling answer 18: `01 FE` + 6 bytes NFCID2 + 8 bytes pad + 2 bytes system code**, NFCID3 1 | D17550 13.3.2 |
| system code | compared with bytes 17–18 of that buffer; `FF` in the Polling's system code is a wildcard. No match: no answer | D17550 5.7.2 |
| time slot | chosen at random by the chip, 0 to the number given in the Polling | D17550 5.7.2 |
| another valid command instead of Polling | no answer; AutoColl stops; the packet is in the FIFO | D17550 5.7.2 |
| field gone | AutoColl resets its state but keeps running | D17550 13.3.9 |
| speed | found by the mode detector during AutoColl (ModeDetOff `11` bit 2 = 0) | D17550 5.4, 13.3.9 |
| 424 slot width | FelNFC2 `1B` bit 6 ShortTimeSlot: 1 = half the 212 slot, 0 = the same as 212 | D17550 3.2.2.12 |
| 25-byte buffer | kept by SoftReset and hard power-down, lost in deep power-down | D17550 13.3.2, 13.3.11 |

- Read as a whole (S): the 18 bytes are IDm (8) + PMm (8) + system code (2), and **the IDm always starts with `01 FE`**: an NFCIP-1 style
  random IDm (D CODES table 1-1). The chip adds LEN, answer code `01` and CRC (S, ?). Whether `01 FE` is forced by the chip or only expected
  from the MCU is not stated (?). On the unit AutoColl gave its ISO 14443-A side as expected (`card_mode.md` 9, step 6); its FeliCa side is untested.
- Whether AutoColl appends the system code when the Polling asks for it (request `01`): 5.7.1 speaks of 18- or 20-byte answers (?).

### Answering in software, for any IDm (S)

A card's real IDm (manufacturer code other than `01FE`) needs the software way:

1. Card mode as above, then TxMode `92`, RxMode `92` (212, FeliCa framing, CRC on), Receive `08`. At 424: `A2`. Whether the receiver needs
   other `19`, `26`, `1C` values on the card side at 424: ? At 212 those of `card_mode.md` section 3 (`18` = `85`, `19` = `61`, `1C` = `92`,
   `26` = `55`) heard every Polling of a Proxmark without an error (U). The FIFO then holds LEN and the packet, no CRC (U).
2. A received packet `06 00 S1 S2 RC TSN`: compare the system code with wildcards like the chip (D CUM 4.4.2). No match: stay silent.
3. Answer in **slot 0**, which exists for every TSN (D CUM table 4-6): start the Transmit so the answer lies between 2.417 ms and
   2.417 + 1.208 ms after the end of the command. At 212 the answer with preamble takes 1.06 ms, so start at 2.42 to 2.55 ms (S).
   The FIFO holds LEN `12` (or `14` with request data), `01`, IDm, PMm (S).
4. After the Polling, answer Request Response `04` with mode `00` and stay silent to anything with another IDm (D CUM 2.3.5, 4.4.4).

- Timing is in milliseconds, unlike ISO 14443-A: the MCU's timer is accurate enough (S).
- Load modulation at 212 with TxMode `12` already reached a stock X6 (NSC, `nsck.md` 6.1 point 9); the chip put preamble and sync before each
  burst. A reader's FeliCa frame is received in card mode, and a Polling answered
  this way is accepted by a Proxmark (U). From Transmit to the first bit of the preamble the chip takes about 50 us (U).

### What a reader that uses only the IDm checks (S, ?)

| step | likely check |
|---|---|
| Polling with its own system code (or `FFFF`) | the answer must come within the slots and carry that system code if it asked for it |
| IDm | compared with its list: the whole 8 bytes |
| PMm | some readers check the IC type, e.g. to refuse a phone (`01 FE` = Android HCE-F, D HCEF 4.2) |
| further commands | Request Response, Request Service or a Read; a reader that reads data needs those answered too |

### Serving blocks in software (S)

- The FIFO takes a command of at most 63 bytes behind LEN: 26 nodes in a Request Service, 11 services with 15 blocks in a read.
- LEN is one byte, so a read answer has at most 15 blocks: 253 bytes, 9.9 ms on air with preamble and CRC. A byte takes 37.7 us; the FIFO's
  64 bytes last 2.4 ms and must be refilled meanwhile. LEN counts all of it from the start.
- A Write Without Encryption with one service and 2-byte elements has 13 + 18 n bytes, so 2 blocks fit (49 bytes), 3 do not (67). A Lite-S needs one, or two with MAC_A.
- The time limit runs to the end of the answer's sync, which comes 0.35 ms after Transmit. With PMm byte 5 = `01`, as on a Lite-S, and one block it is
  0.91 ms, so Transmit must come within 0.55 ms of the command's end. A real Lite-S answers after 0.46 to 0.8 ms (U).

## 6. IDm-changeable FeliCa tags

- Genuine Lite and Lite-S: IDm and PMm fixed at manufacture (D LSM 2.3.2). The IDd copy in block `82` bytes 0–7 accepts a write but does not
  keep it, and the Polling IDm is not affected (D LSM 3.1.6, 3.1.7).
- Tags or cards sold as "FeliCa with changeable IDm": **no public description was found** (?). Their commands, which blocks they emulate,
  and whether they answer at 424 are not known.

## 7. Not known

| what | how to find out |
|---|---|
| best depth (`27`, `29`) and gain (`26`, `19`) on this antenna | `F3 10 48 4D` reads a Lite-S, a Standard card and a Proxmark (U); no sweep was made |
| CRC bytes left in the FIFO with RxCRCEn | none: a Polling answer with the system code leaves 20 bytes, LEN included (U) |
| Search Service Code format | not public; use Request Service |
| whether a Standard card checks a write in the order of a read, and what it says to a write to a read only, cyclic or purse service | writes to a card that may be written |
| whether `xx09` and `xx0B` show the same blocks; what a write does to a cyclic or purse service | a Standard card with such services that may be written; Sony's CUM |
| IC type value of Lite | read one |
| Lite (RC-S965) memory map, system code, answer to request `02` | a sample Lite card |
| AutoColl FeliCa: `01 FE` forced or not, request data, 424 | Proxmark `hf felica reader` against AutoColl with a chosen IDm |
| card-mode receiver settings at 424 | wait for a Polling at 424 with the set-up of section 5 |
| IDm-changeable tags | a sample tag |
| ISO/IEC 18092, JIS X 6319-4, NFC Forum Digital and Type 3 Tag texts | not at hand; facts here are from Sony's manuals |

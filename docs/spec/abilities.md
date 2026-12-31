# What the CopyKEY and the reference firmware can do

Written by the reference session as a basis for planning: abilities only, not how they are built.

| column | meaning |
|---|---|
| **X6**, **X100** | the maker's program for that model. X6: two versions read; the newer one can do less, see section 4 |
| **ref** | a reference firmware for the X6 |
| **alone** | works without the maker's server |
| **proof** | see below; where the programs differ, it is about the reference firmware |
| **spec** | file in this folder with the details; **no** = nothing yet, ask for it; "part" = something is missing |

| proof | meaning |
|---|---|
| **H** | tried on hardware, with the reference firmware on the one unit of `board.md` |
| **C** | only seen in the program |
| **N** | known not to work |
| **D** | data sheet |
| **S** | conclusion |
| **?** | uncertain; the text says why |

**The maker's programs were not tried for this list**: every "yes" under X6 and X100 is C. One exception: an unchanged
X6 was seen to show a 125 kHz reader rightly. In the other columns: yes, – (no), part.
The X100 was compared with the X6 function by function; a "–" there means that no such function was found and no menu leads to one.

## 1. Recognising and reading

### 13.56 MHz

106 kbit/s; NSC 212. "Recognise" = shown with a type name.

| card | recognise X6 / X100 / the reference firmware | read X6 / X100 / the reference firmware | how much | alone | proof | spec |
|---|---|---|---|---|---|---|
| Mifare Classic 1K, 4-byte UID | yes / yes / yes | yes / yes / yes | all sectors whose keys are known, see section 4 | yes | H: 64 of 64 blocks | `reader_hf.md` |
| Classic 4K | yes / yes / yes | yes / yes / yes | the same | yes | H: 161 of 161 blocks tried | `reader_hf.md` |
| Classic Mini, 1K with 18 sectors, 7-byte UID | yes / yes / yes | yes / yes / yes | the same | yes | C | `reader_hf.md` |
| Gen1a blank or copy | yes / yes / yes | yes / yes / yes | everything, without keys | yes | C; one was selected (H) | `mifare_blanks.md` |
| Classic together with a CPU part | yes / yes / yes | Classic part only | as above | yes | C | part |
| Ultralight, EV1, Nano, NTAG 203 to 216, NTAG I2C | 22 types / one common name / 22 types | yes / – / yes | all pages up to the first one that is refused; no counters, no signature | yes | H: NTAG213, 43 of 43 pages; others C | **no** |
| Ultralight C | as Ultralight | yes / – / yes | open pages only, no 3DES login | yes | C | **no** |
| DESFire, Mifare Plus in higher levels, bank and other CPU cards | "CPU" / "CPU" / "CPU" | – / – / – | UID, ATQA, SAK | yes | C | **no** |
| ISO 14443-B, Chinese ID card | yes / yes / yes | – / – / – | an 8-byte serial number, nothing else | yes | C | **no** |
| Chinese SM7 card (ATQA `0003`) | yes / yes / yes | – / – / – | UID | yes | C | **no** |
| NSC | yes / yes / yes | yes / yes / yes | the whole 5-byte ID | yes | C | `nsck.md` |
| ISO 15693, iCLASS, FeliCa, LEGIC | – / – / – | – | | | N, section 10 | |

- Type and kind are guessed from ATQA, SAK and the number of sectors that answer. A true "what chip is it" function has a menu entry in the X6 program that
  only says it is not available; the reference firmware is the same.
- "CPU" is shown for every card whose SAK says ISO 14443-4. No program tells DESFire from a bank card.

### Low frequency

| card | carrier, coding | X6 | X100 | ref | alone | proof | spec |
|---|---|---|---|---|---|---|---|
| EM4100 | 125 kHz, Manchester, 64 periods per bit | yes | yes | yes | yes | H, 5 of 5 | `lf_125k.md` |
| EM4100 | 175 kHz, same coding | yes | yes | yes | yes | H, 5 of 5 | `lf_125k.md` |
| EM4100 | 250, 300, 375, 500 kHz, same coding | yes | yes | yes | yes | tags: C; carrier H | **part**: carrier yes, limits and tries no |
| EM4100 with 32 or 16 periods per bit | 125 kHz | – | – | – | | C | `lf_125k.md` |
| HID Prox | 125 kHz, FSK, 8 and 10 periods, 96 bits raw; no facility or card number is shown | yes | yes | yes | yes | C, simulator | **no** |
| "SID" 32, 40, 50, 64: names of the maker, no known product | 125 kHz, Manchester as EM4100, with sequence terminator, N periods per bit, 4 to 20 bytes raw | yes | yes | yes | yes | H, all four | **no** |
| "GID" 32, 40, 50, 64: the same | 125 kHz, same coding, without start mark: the bytes come out rotated | yes | yes | yes | yes | H, 32 stable, the others not always | **no** |
| FDX-B, animal tag | 134.2 kHz, biphase, 32 periods, 128 bits with CRC-16 | – | – | yes | yes | H, 5 of 5, number equals the printed one | **part**: carrier only |
| T5577, single blocks | Manchester only | – | – | only by command from a PC | yes | H, all 8 blocks right | `lf_125k.md` |
| Indala, AWID, ioProx, Pyramid, Paradox, Viking, Jablotron, Noralsy and others | | – | – | – | | not in any program | **no** |
| Hitag, EM4305 data | | – | – | – | | not in any program | `k8678.md` for Hitag S |

- AWID, ioProx, Pyramid, Paradox are FSK like HID: possible (S). Viking, Jablotron, Noralsy: Manchester or biphase: possible (S). Indala is PSK, see section 10.
- 625, 750, 875 and 1000 kHz are in the list of carriers but do nothing (N).

## 2. Writing, formatting, erasing

No program looks at the blank first; for Mifare Classic and EM4100 they send the ways of all known blanks one after the other. See `mifare_blanks.md`.

### 13.56 MHz

| card → blank | X6 | X100 | ref | alone | proof | spec |
|---|---|---|---|---|---|---|
| Classic 1K, 4K → Gen1a | yes | yes | yes | yes | C | `mifare_blanks.md` |
| Classic → directly writable (Gen2, CUID, newer FUID) | yes | yes | yes | yes | C; ordinary block write H | `mifare_blanks.md` |
| Classic → UFUID, PFUID, USCUID | yes, seals them | yes, seals them | yes, seals them | yes | C | part |
| Classic → M+ | yes, with lock setting | – | yes, with lock setting | yes | C | part: access bits |
| Classic, 7-byte UID → M+7B | yes | – | yes | yes | C | `mifare_blanks.md` |
| Classic → QL88, HUID | yes | yes | yes | yes | C | `ql88_huid.md` |
| Classic → a further kind with login command `80` and write command `A8` | yes | yes | yes | yes | C; kind of chip not known (?) | **no** |
| only a UID typed by hand → any of the above | yes | yes | yes | yes | C | needs nothing new |
| NTAG 21x, Ultralight → UL11, UL21, N213, N215, N216 copies with changeable UID | yes | – | yes, refuses unsafe cases | yes | H: NTAG213 onto itself, 43 of 43 pages equal afterwards; UID refused by that tag. No copy with a changeable UID was tried | **no** |
| NSC → NSCK | yes | – | yes | yes | C | `nsck.md` |
| Type B, CPU, SM7, DESFire → anything | – | – | – | | not in any program | |
| **format** a Classic: blank data and factory keys, with the keys of every card saved in the unit | yes | yes | yes | yes | C | part: `reader_hf.md` has all commands |
| part of formatting: a 4-byte card that takes the USCUID wake-up gets a complete blank image, block 0 too | yes | yes | yes | yes | C | part |

### Low frequency

| card → blank | X6 | X100 | ref | alone | proof | spec |
|---|---|---|---|---|---|---|
| EM4100, 125 kHz → T5577 | yes, sets a password | yes, sets a password | yes, password can be switched off | yes | C; the same way of writing with other data is H | `lf_125k.md` |
| EM4100 → EM4305 | yes | yes | yes | yes | C; the chip is a conclusion from the length of the commands (S) | **no** |
| EM4100 → K8678, ID8211 | yes | yes | yes | yes | C | `k8678.md` |
| EM4100 → ID8265, ID8210 | yes | yes | yes | yes | C | `id8265_id8210.md` |
| EM4100, 175 to 500 kHz → the same blanks at that carrier | yes | yes | yes | yes | C | part: times only |
| HID → T5577 | yes | yes | yes | yes | C, simulator | **no** |
| SID 32 to 64 → T5577 | yes | yes | yes | yes | H, all four read back exactly | **no** |
| GID 32 to 64 → T5577 | yes | yes | yes | yes | H, all four; read back rotated | **no** |
| FDX-B → T5577 | – | – | yes | yes | H, number and CRC right | **no** |
| EM4100 number typed by hand, hex, decimal or "facility,number" → as above | yes | yes | yes | yes | C | needs nothing new |
| **erase** a T5577 or any other low-frequency tag | – | – | – | | not in any program | `lf_125k.md` is enough |

## 3. Imitating a card

| what | X6 | X100 | ref | done by | alone | proof | spec |
|---|---|---|---|---|---|---|---|
| EM4100, 125 to 500 kHz | yes | yes | yes | PB4 switches a load on the 125 kHz antenna, timed by the processor; own carrier off | yes | C | part: `lf_125k.md`, section 6 |
| FDX-B | – | – | yes | the same | yes | **H**: read by a Proxmark3, number and CRC right | **no** |
| HID, SID, GID, T5577 | – | – | – | would be the same way | | possible (S) | **no** |
| NSC | yes | yes | yes | reader chip and PC9 (TIM3) together; which of the two the reader sees is not known (?) | yes | C | **no**: `nsck.md` only reads and writes |
| Mifare Classic, NTAG, CPU, Type B | refused | refused | refused | | | **?**, see below | `card_mode.md` |

**A stock X6 can act as an ISO 14443-A card.** It was seen with "KeySniff" of the maker's program: read a card, take it away, hold the X6 to a
Proxmark running `hf 14a reader -@`; the Proxmark reads the UID. Everything below about ISO 14443-A holds only for units with the FM17580. Which reader chip the
X6 has is not known (?), but not an FM17580 like the unit's: that one cannot do it (`card_mode.md`, section 9).

**What is really possible on this board**

- **Low frequency: yes**, every coding that only needs the load switched on and off. This is the one kind of imitation with a proof.
- **ISO 14443-A: yes on a stock X6, no with the FM17580** (`card_mode.md`, section 9). The FM17580 has no command for card mode (D). Both chips of the unit never showed a foreign field in their status, and under a
  reader they delivered at most one meaningless byte, never a REQA (H). A program for answering a reader is in the X6 and in the reference firmware, but it can never start.
- NSC is no counter-example: such a card only repeats 64 bits for ever and never has to listen.
- An FM17550 (manual of 2014) has the same footprint and does have card mode (D). The pins it needs beyond an FM17580 are already wired on the X100
  print (U): `card_mode.md`, section 8. Not tried.
- The maker's menu entry for "imitating NFC" does not imitate: it prepares a phone or wristband, see section 6.
- The maker's programs imitate a card only right after reading it or typing its number, never one from the memory.

## 4. Getting keys

### What the unit does without the maker's server

| way | X6 | X100 | ref | proof | spec |
|---|---|---|---|---|---|
| factory key on all sectors | yes | yes | yes | H | `reader_hf.md` |
| Gen1a: read everything without keys | yes | yes | yes | C | `mifare_blanks.md` |
| keys saved earlier for the same UID | yes | yes | yes | C | needs nothing new |
| list of 6 or 12 built-in and up to 3 own keys, calculated keys | **only after the connection to the server stands** | the same, and it has no page for WiFi | the same | C | `reader_hf.md`, `ql88_huid.md`, `mfc_sector_keys.md` |
| long key list from a PC | – | – | yes, by command: 7761 keys in 70.7 s, 9 ms each | **H** | needs nothing new |

So without the server a CopyKEY opens only cards with factory keys, Gen1a cards and cards whose keys it already has. **OpenKey's `READ.md` goes further already.**

### Attacks

"Collects" = the unit; "calculates" = who turns the collected numbers into a key. **No program calculates a key from an attack on the unit.**

| attack | needs | X6 | X100 | ref | calculates | alone | proof | spec |
|---|---|---|---|---|---|---|---|---|
| darkside | an old card, no key | collects | collects | collects, stops by itself | server, or PC/phone program | no | C | **no** |
| nested | one known key, weak random numbers | collects 2 samples | the same | collects | server, or PC | no | C | **no** |
| static nonce (common Fudan copies) | one known key | by server only | – | collects by command, a PC calculates with public tools | server; the reference firmware: PC | the reference firmware with PC | **H**: two cards, one of them with a key set for the test | **no** |
| FM11RF08S, FM11RF08, fixed key of the chip maker | nothing | collects | collects, only by the server page | collects | server | no | C; one sample Fudan copy refused the special login (H) | part: the two keys |
| hardnested | one known key, newer cards | – | – | – | PC program of the maker | no | not on the unit | |
| key list or finished card from the server, by UID | card known there | yes | – | yes | server | no | C | not wanted |
| keys for named Chinese door systems, chosen from a list of about 20 | UID | server | server | server | server | no | C | not known: the calculation is not in the unit |

- **Privacy:** after a complete decryption the X6 program sends the whole content of the card and the unit's serial number to the server, without saying so (C). The reference firmware still
  has the code, too. OpenKey: never.
- The newer X6 version no longer decrypts on the unit: it saves the blocks and sends the user to a PC or phone. The code for collecting is still in it.
- Both programs refuse the whole search for cards that open with one further calculated key: they wait 10 s and stop. Which cards these are is not known (?).

### Listening to and answering a reader

| what | X6 | X100 | ref | proof | spec |
|---|---|---|---|---|---|
| **Mifare keys from a reader**: play the card, collect 2 or 8 logins, server calculates | menu entry | – | menu entry | **N** with FM17580: needs card mode, section 3. It can never collect anything on the unit examined | |
| **T5577/EM4305 password from a writer** | menu entry | – | menu entry | **N**: the function only shows the signal strength. It receives, decodes and saves nothing | |
| hearing the commands of a foreign 125 kHz writer at PB5 | – | – | by command, raw edges | H, but unusable so far: whole commands appear as one long low, single gaps do not show | `k8678.md`, section 11 |
| password of a T5577 by trying | one fixed password when writing | the same | the same | C | `lf_125k.md` |

Both menu entries exist in the vendor's X6 program and look as if they worked. Whether other units carry another reader chip is not known (?).

## 5. Reader detection, frequency, field strength

| what | X6 | X100 | ref | alone | proof | spec |
|---|---|---|---|---|---|---|
| frequency of a foreign reader, about 100 to 500 kHz | yes | – | yes | yes | H at 125.0 kHz, X6 and the reference firmware | `lf_125k.md`, section 7 |
| field strength of it, bar | yes | – | yes | yes | H | `lf_125k.md`, section 7 |
| notice a 13.56 MHz reader | shows it, but **N** with FM17580 | – | yes, yes/no only | yes | H, 10 of 10; one that sends no commands is not noticed | `reader_hf.md`, section 7 |
| strength or exact frequency at 13.56 MHz | – | – | – | | N | |

The low-frequency part needs U8, which an X100 lacks (`board.md`, section 10).

## 6. Phones, wristbands, special modes

| what | X6 | X100 | ref | alone | proof | spec |
|---|---|---|---|---|---|---|
| phone or wristband, step 1: write UID and factory trailers onto a changeable card, which the phone then reads as a new card | yes | yes | yes | yes | C | **part**: commands yes, workflow no |
| step 2: write the sectors onto the phone; only block 0 may be refused | yes | yes | yes | yes | C | the same |
| "anti rolling code" on M+: lock all, only sectors with own keys (default), or nothing | setting | – | setting | yes | C | part: `mifare_blanks.md` |
| the same on sector 0 of QL88, HUID | always | always | always | yes | C | `ql88_huid.md`, 4.1 |
| seal UFUID, PFUID | always, without a word | the same | the same | yes | C | `mifare_blanks.md` |
| choose sectors, edit data or access bits on the unit | – | – | – | | not in any program; only the number can be typed | |
| compare the finished copy with the original | – for Classic, yes for low frequency | the same | the same | | C | OpenKey does it: `WRITE.md` |

"Rolling code" here means a door system that writes a new value into the card at each use. Locking the copy keeps the old value: it helps only where the reader does not
insist on writing (S). No program follows a changing code.

## 7. By command

### USB

| function | X6 | X100 | ref | also on the unit | proof |
|---|---|---|---|---|---|
| log in to the unit, device data, restart | yes | yes | yes | device data | H |
| new firmware | yes | yes | yes | X6: from the server | H, about 54 s |
| switch to USB drive | yes | yes | yes, also two drives at once | yes | H |
| Classic: find, select, halt, log in, read and write one block, test keys | yes | yes | yes | **PC only** as single steps | H |
| any command to a 13.56 MHz card, about 56 bytes out, 57 back | yes | yes | yes | **PC only** | C |
| Gen1a: read a block | yes | yes | yes | **PC only** | C |
| nested: collect samples | yes | yes | yes | **PC only** as single steps | C |
| put a finished card with keys into the unit, read it back; erase the key memory | yes | yes | yes | **PC only**, except erasing | C |
| read a low-frequency or NSC card, write one (WRITE has to be pressed on the unit) | yes | yes | yes | yes | H |
| set up the copy protection of the unit, two values of unknown meaning | yes | yes | yes | – | C, never use |

**This is the maker's real division of work:** the PC program sends single commands, calculates or asks the server, and puts the finished card into the unit.

### Phone, over Bluetooth

| function | X6 | X100 | ref | proof |
|---|---|---|---|---|
| nearly the same set as USB | yes | – | yes | C, never tried |
| in addition: battery, field on and off, Gen1a write a block, settings of USCUID, darkside, single random numbers | yes | – | yes | C |

### WiFi

| function | X6 | X100 | ref | proof |
|---|---|---|---|---|
| choose a network and join, up to 6 saved, passwords in plain text | yes | – | yes | H with WPA2; a WPA3-only network is refused by the module |
| server: keys, saved cards, firmware | yes | no way to join | yes | C |
| anything of its own, for example a web page on the unit | – | – | – | |

### Only in the reference firmware, all by USB

Picture of the screen, open any page, reset cause, self-tests, registers and type of both reader chips, raw edges of the 125 kHz side, antenna
sweep, T5577 block read, NTAG read and write by page, long key list, static nonce samples, WiFi tests.
Most of it H; sections 1 to 6 name the exceptions. OpenKey has its own commands in `UI.md`.

## 8. Settings, storage, other

| what | X6 | X100 | ref | proof | spec |
|---|---|---|---|---|---|
| Classic, Ultralight and NTAG cards saved with all data | 16 | 16 | 16 | C | `SAVE.md` replaces it |
| cards with only their keys | 1920 | 1920 | 1920 | C | |
| own keys for every search | 3 | – | 3 | C | |
| low-frequency and NSC cards saved | **none** | none | none | C | OpenKey can: `.rfid` |
| list, name, choose or delete a single saved card | – | – | – | C | OpenKey can |
| brightness, sound (all, keys, off), switch-off after 60 s, 120 s or never | yes | yes | yes | C | |
| languages: Simplified and Traditional Chinese, English | 3 | 3 | 3 | C | |
| USB drive with pictures and fonts | yes | yes | yes | H | |
| erase saved cards, keys, networks, settings | yes | not networks | yes | C | |
| own keys, network, M+ lock, update in the settings | yes | – | yes | C | |
| key test; T5577 password on or off | – | – | yes | H for the key test | |
| recovery mode when the program is broken | – | – | yes | H | |

- Cards are found only by their UID: the unit uses a saved card when the same card is read again. A 17th card replaces the first without warning.
  Every new card also erases the next place, so 16 are not reached reliably (C).
- When the key memory is full, all 1920 records are erased at once without warning (C).

## 9. The reference firmware compared with the maker's programs

### More than the maker

| what | proof |
|---|---|
| FDX-B: read, copy to T5577, imitate | H |
| 13.56 MHz reader detection that works | H |
| NTAG copy refuses what would ruin the target: larger image, password limit, mirrored content | H, the password limit only in the simulator |
| imitates EM4100 only from an EM4100 card; the maker's sends nonsense for HID, SID, GID at the higher carriers | C |
| T5577 without password; T5577 blocks readable | H for reading |
| static nonce key with a PC, without the server; long key lists | H |
| random and long-running steps end by themselves; BACK stops darkside | C |
| no copy protection of the unit; recovery mode; two drives over USB; bench commands | H |

### Left out by the reference firmware

Nothing on purpose except the copy protection of the unit. What depends on the server is still in the reference firmware but useless without it.
From the newer X6 version nothing is missing that would be more than wording; it was not read line by line (?).

## 10. Limits of the board

With the FM17580, as in the unit of `board.md`. A stock X6 can do more, see section 3.

| not possible | why | proof |
|---|---|---|
| imitate Mifare, NTAG or any ISO 14443 card | no card mode in the FM17580, answers would be needed within about 90 µs | D, H |
| get Mifare keys from a reader | the same | D, H |
| listen to a reader and a card at 13.56 MHz | the chip hears no reader commands | H |
| ISO 15693, iCLASS, FeliCa, LEGIC, 13.56 MHz peer to peer | not in the chip | D |
| 13.56 MHz faster than 424 kbit/s | the same | D |
| hardnested on the unit | public tools use far more than 96 KB of memory | S |
| decrypt DESFire, bank cards, Mifare Plus | needs keys no one can calculate; also on any other device | S |
| strength of a 13.56 MHz field | no detector | D, H |
| UHF, other radio | no part for it | D |
| foreign 125 kHz frequency on an X100 without U8 | part missing | S |

| difficult, not proven impossible | state |
|---|---|
| Indala and other PSK tags | PB5 gives only edges of the envelope, no phase, and no sampling input is known for it. Reading very doubtful (?), writing a T5577 with PSK data possible (S) |
| T5577 password from a foreign writer | the coil hears the writer, single gaps do not show at PB5. PC1 or PA10 instead of PB5 was not tried (?) |
| nested, static nonce and darkside calculated on the unit | not in any program. Public programs do such calculations on similar small processors, in minutes for one key (from memory, not looked up). Memory is the question: 96 KB |
| DESFire: name, version and free space, open files | the chip can do ISO 14443-4 with a program for it (S); nobody wrote one here |
| ISO 14443-B beyond the serial number | the same |

## 11. Not in our specifications yet

In the order in which they would add most for the user:

1. HID, SID, GID: reading, raw data, T5577 settings.
2. NTAG and Ultralight: types, pages, passwords of the copies, what must be refused.
3. Imitating: EM4100 in detail, FDX-B, NSC.
4. FDX-B: frame, CRC, T5577 settings.
5. Nested, static nonce, darkside: exchange with the card, times, form of the samples.
6. Phone and wristband workflow.
7. EM4305 commands; EM4100 at 250 to 500 kHz.
8. ISO 14443-B serial number; login `80` with write `A8`; access bits of M+.

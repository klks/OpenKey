# Reading a card

How a card is found and read. The page, its keys and what starts a pass: `CARD.md`. Covered: Mifare Classic, Ultralight and NTAG on both 13.56 MHz readers, EM4100 at 125 to 500 kHz,
HID Prox, SID and GID at 125 kHz, FDX-B animal tags at 134.2 kHz and NSC cards at 13.56 MHz (back only). Told but not read: ISO 14443-B, CPU and SM7 cards.
Hardware and card facts: `spec/reader_hf.md`, `spec/ntag.md`, `spec/lf_125k.md`, `spec/lf_formats.md`, `spec/nsck.md`, `spec/board.md`.

## Never writes

Reading must be harmless for every card, single-use blanks (FUID, QL88) included.

- 13.56 MHz: only REQA, WUPA, anticollision (`93`, `95`, `97` with NVB `20` to `67`, as many bytes and bits as the NVB says,
  no CRC), select (NVB `70`), HALT, login (`60`, `61`, and the chip maker's `64`, `65`), read (`30`) and the Gen1a wake-up
  (`40` as 7 bits, `43`, no CRC; "The Gen1a backdoor") are sent. One list of allowed commands in the lowest layer refuses
  all others, and `40` and `43` too except during the backdoor's wake-up. No other wake-up and no configuration command of a special blank; WRITE is another matter (`WRITE.md`).
- Ultralight and NTAG have a second list: GET_VERSION (`60`), READ_CNT (`39`, counter 0 to 2), READ_SIG (`3C 00`), the first step of the
  Ultralight C authentication (`1A 00`), and in WRITE, `nt magic` and `nsc raw` only RATS (`E0 50`). WRITE and `nt magic` also read pages `F0`
  and `FC` and send `40`, `43` to tell a changeable tag (`WRITE.md`). PWD_AUTH (`1B`) has a function of its own, used under the
  conditions below and in `WRITE.md`, and by nothing else.
- ISO 14443-B: only REQB `05 00 01`, ATTRIB, and the serial read `00 36 00 00 08`; the only free bytes are the PUPI in ATTRIB.
- NSC: nothing is sent. The reader chip makes the field and receives.
- 125 kHz: the only commands are the 6-bit reads of a T5577: `10 0` with block 0 to 7, `11 0` with block 1 or 2. The lowest layer
  takes page and block, checks them and builds the frame itself; it cannot send another length. Never a password.
  The measuring command `lf hts` has frames of its own (`spec/k8678.md`): UID request, SELECT, page read, and the login, which has the form of a
  write to page 64 but changes nothing. No other page can be put into that frame. It cannot write; only WRITE writes such a blank (`WRITE.md`).
  Only a tag that was heard and has no EM4100 number is asked.

## Finding

- Only on a key press or command, one pass, never repeated by itself.
- Back reader, front reader, ISO 14443-B on both, FeliCa on the back, NSC, 134.2, 125, 175, 250, 300, 375, 500 kHz, in turn, only one field on at a time. A pass takes at most 2.7 s.
- 134.2 kHz comes first, so that a T5577 that holds an FDX-B number is not taken for a tag without one. An FDX-B number found ends the low frequency part.
- Low frequency: 100 ms after the carrier comes on, then up to three frames long. A number found at 125 kHz ends a DETECT there. Above that all carriers are
  tried; a tag that answers at several is listed once, with the highest of them.
- **Made for which carrier:** READ of an EM4100 tag looks at the other carriers too, about 1 s more, and keeps the lowest and the highest one at which the
  same number came. A tag answers above and below its own carrier, and how far depends on the tag and on where it lies, so one reading
  cannot name it: "made for X to Y kHz", Y the highest heard, X two carriers below it and not below the lowest heard. Where that leaves one
  carrier: "probably made for X kHz". For its own use (the order of WRITE's look, acting as a card, the saved file) the card keeps one
  guess: one carrier below the highest (`spec/lf_125k.md`, section 4).
- Nothing found: "No card found."
- A missing reader chip is left out. If both are missing, 125 kHz is still tried.
- A 13.56 MHz card that is neither Mifare Classic nor Ultralight or NTAG: show UID, ATQA and SAK, and its name ("Names of cards") or "Type not supported yet."
- Several cards on one reader: listed one by one, see `CARD.md`.
- EM4100 counts only when two equal frames came, with all parities right.
- **HID**, 96 bits, section 3 of `spec/lf_formats.md`: listened for beside EM4100 at 125 kHz, from the distance rising to rising. Counts when the start and all 44
  pairs are right and the same frame came twice; the two need not follow each other. A number found ends a DETECT as with EM4100. It is looked for at 125 kHz only.
- **FDX-B**, section 4: PB4 high while its carrier is on, low afterwards. Counts when start, the 13 fixed bits and the CRC are right and the same frame
  came twice. The application bits and the reserved bits are kept.
- **SID and GID**, section 2 of `spec/lf_formats.md`, at 125 kHz only, 32, 40, 50 or 64 periods per bit, 4 to 28 bytes. A tag that answers as a T5577 stays a
  T5577 (see below); one that does not is SID or GID if its content fits:
  - SID: two passes in a row, each behind the terminator, are equal.
  - GID: the last 448 bits, without any run of 3 half bits, repeat with a period of whole blocks, the shortest one. There is
    no start mark, so the smallest of all rotations is taken as the content.
  - Refused: all bits equal; 4 bytes of alternating bits, which is also the same at twice the time; an EM4100 frame, whole or
    with up to two wrong parities; FDX-B heard as Manchester.
  - While something that could be one has been heard, the listening goes on for up to 250 ms. A number found wins.
- No EM4100 within the listening time, but at least 64 distances in a row (rising to rising) that are 2, 3 or 4 half bits of one rate (16, 32,
  40, 50 or 64 periods per bit), each within 12 µs (8 µs at 16 periods per bit): a tag without a number. At least 95 % of them 2 half bits: probably blank. Only at 125 kHz.
- Such a tag is then asked whether it is a T5577, see below.
- When reading ends, for whatever reason, all fields are off and both reader chips asleep.

## Mifare Classic

- Size: by asking for blocks as in `spec/reader_hf.md`, not by SAK. Mini, 1K, 1K with 18 sectors (QL88, EV1), 2K, 4K.
- Keys in the order of `spec/reader_hf.md`, section 6, then the calculated keys of `spec/ql88_huid.md` (source cards, HUID,
  QL88; on cards with 18 sectors QL88 first). Sector by sector, each key as A, then as B. A key that opened one sector is
  tried first on the others. The 18-sector keys only on cards with 18 sectors, first on sectors 16 and 17, last elsewhere.
- Then the remembered keys of earlier cards, newest first, then the keys of the user's lists in `keys/`, in file order
  (`KEYS.md`). The keys a pass finds are remembered. Only a sector that the keys before them do
  not open gets to them: about 20 ms a key, so some 10 s a sector with a full list. The percentage moves within the
  sector, and BACK cancels. Reading has no overall time limit: a long list on a 4K can take minutes.
- The built-in keys are one table with name, use and source (public, or found only in the vendor's program).
- Every sector is tried with key A and key B. A block is read with whichever key may read it.
- Key A is never readable and key B only sometimes: known keys are filled into the trailer. A key B that can be read
  from the trailer is data: it is shown as "data" and counted by itself, not as a key found.
- What could not be read stays marked as unknown, block by block. It is never shown as zeros.
- Card taken away: go on when the same UID comes back within 5 s, else keep what was read and say so.

### The Gen1a backdoor

A Gen1a copy whose keys are not known is read without them (`spec/mifare_blanks.md`). The wake-up and `30` write nothing.

- Only a 1K (16 sectors) with a 4-byte UID, once a pass, and only if a sector is not read in full.
- After the key search, as most cards are no Gen1a and known keys are found quickly. With more than 100 keys from the
  memory and lists, instead at the first sector without any key that comes to them: the rest of such a list takes minutes.
- HALT, `40`, and `43` only if `40` brought the 4-bit A. Without an A nothing more is sent and the key search goes on
  as it was. About 20 ms more for a card that is no Gen1a.
- `40` answered but not `43` (a Gen1b): no block is read. Field off and on, the card is selected again and the key search
  goes on.
- Then blocks 0 to 63 with `30`, no login. The keys A and B in the trailers are stored as they are and count as found:
  they are saved, written and remembered. A key B that is data stays data. A block that was not read is unknown, its
  keys too.
- Then field off and on, and the card is selected by the same UID.
- A card taken away: as above; it is woken again when it is back. A block that stays refused ends the backdoor, and the
  key search goes on.
- The card keeps which sectors came this way: those that were not read in full before it.

### The chip maker's key

Fudan chips take a second login, `64` (key A) and `65` (key B), with a fixed key of the maker
(`spec/attacks.md`, section 7). READ uses it, `64` only, for what the other keys leave:

- Only after the key search, and only if a sector is not read in full. A card that is read in full gets no `64`.
- The keys in turn: `A396EFA4E24F`, `A31667A8CEC1`, `518B3354E760`, `73B9836CF168` (not verified). Each is tried with
  one login to block 0; the first that logs in and reads block 0 is used for the rest, with one login a sector.
  The login and the reads have Crypto1 on the unit's side (`KEYS.md`).
- A card that takes none costs four failed logins, under 0.1 s. That includes genuine NXP cards and many copies.
- It reads every data block, whatever the access bits, and the access bits and fourth byte of the trailer. The key
  bytes come back as zeros and are dropped: **the sector keys stay unknown**, also a key B that is data.
- The card keeps which sectors were read this way, and the chip as block 0 names it: FM11RF08S, FM11RF08S-7B,
  FM11RF08, "FM11RF08 AV" (advanced verification), FM11RF08-7B, FM11RF32N, or nothing if no mark fits. A chip is
  only named after it took the maker's login.
- Blocks 128 to 135 of a 1K (the maker's own) are not read.
- Nothing is written. Finding the unknown keys: `KEYS.md`, "FM11RF08S".

## Names of cards

`spec/reader_hf.md`, section 10. No RATS is sent.

| card | name |
|---|---|
| no Classic sectors, ATQA `0003` | SM7 card |
| no Classic sectors, SAK bit `20` | CPU card |
| Classic sectors and SAK bit `20` | Mifare Classic 1K + CPU (Mini, 2K, 4K, 18 sectors the same way); read as a Classic |

- Whether there are Classic sectors and how many is found as in "Mifare Classic". "1K + CPU" in the list of DETECT is shown as "1K+CPU".
- DETECT does not log in: it names by ATQA and SAK alone (SAK `28` "1K + CPU", `38` "4K + CPU"), and READ may correct it.

## ISO 14443-B

`spec/reader_hf.md`, section 9, with its registers and times.

- Asked only when neither reader brought a Type A card, and before NSC: back, then front, as DETECT and READ look. A card
  that answers ends the search for NSC. Adds about 23 ms a reader to a pass without a card.
- REQB, then ATTRIB, then the serial read. A card is one that answers REQB with exactly 12 bytes. The 8-byte number is shown if the
  serial read brought exactly 10 bytes.
- Shown: "ISO 14443-B", PUPI, side, the ATQB, and "ID card number". `found` adds the lines `atqb` and `number` under the card.
- One slot, so one card a reader. READ from the list takes the card on that side, whatever its PUPI: a PUPI may be random.
- Not saved, not edited, not written.

## FeliCa

`spec/felica.md`. Only the back reader, and only an FM17550 (version `88`); with an FM17580 nothing of this is sent.

- Asked once a pass, after ISO 14443-A and -B and before NSC, when nothing answered on the back. The chip is reset and
  set to 212 kbit/s (TxMode and RxMode `92`, TxASK `00`, registers 27, 29, 26, 19 `F3 10 48 4D`), the field is on 21 ms,
  then one Polling for system `FFFF`, slot 0, asking for the system code. Adds about 35 ms to a pass without a card.
  A card that answers ends the search for NSC. Afterwards the registers of ISO 14443-A are back and the chip in reset.
- Every command waits at least 600 µs after an answer (the spec's 501 µs gap), timed by the chip's timer. Each answer
  has a time limit: Polling 2.4 ms and 1.2 ms a slot, the others from the PMm byte of the command, at most 250 ms.
- Shown: "FeliCa", IDm, PMm. `found` adds `pmm` under the card.
- READ, never writing:
  - **Lite-S** by behaviour: Polling for system `88B4` brings the same IDm, Request Response gets no answer, and block
    `A0` (CRC_CHECK) is readable through service `000B`. Then the blocks `00`-`0E`, `82`-`86`, `88`, `90`, `92`, `A0`
    through `000B`, three a command. A block refused alone stays unknown.
  - **Standard and others:** Request System Code (without an answer: the system of Polling), a Polling per system for
    its IDm, then every service code: service numbers `000`-`3FF`, attributes `08`-`17`, 25 a Request Service, 656 of
    them a system. A service with an odd code is read without a key, three blocks a command until the card says
    `A8` (no such block); one a command after another error. A service with a key is only listed as locked. Up to 160 services
    of 4 systems; `card` says `more services than 160` if there are others.
  - Services and blocks share the 4 KB of the card in memory: 8 bytes a service, 16 a block. All services are found before
    the first block is read, so 24 services leave room for 244 blocks, 160 for 176. Out of room, the service being read
    and the open ones after it are marked `cut` and the reading ends.
  - Taken away in the middle: up to 5 s of Polling for the same IDm, then it goes on where it was; else `partial`.
- Shown: "FeliCa Lite-S" or "FeliCa", IDm, PMm, IC type (PMm byte 1), systems, services, and
  "Read: N blocks, M services locked"; of a Lite-S only "Read: N blocks", no services.
- Saved as `.nfc` (`SAVE.md`), not edited. WRITE only from a Lite-S onto a Lite-S (`WRITE.md`).

## NSC

- An NSC card answers no REQA; it repeats 8 bytes at 212 kbit/s (`spec/nsck.md`). Reader 1 (back) is set to pass its received signal to PA8,
  where the edges are timed (TIM1 channel 1, DMA2 stream 1). Field on, 20 ms, then tries of 400 edges for up to 30 ms. Two equal frames
  in a row, with the fixed bytes and a right CRC, count. Either polarity is taken.
- Looked for once a pass, after the two 13.56 MHz readers and before 125 kHz, and not when a card answered on the back. A pass that
  finds a card on the back is no slower. The chip is in reset again afterwards; its next use sets it up from the start.
- The result is the 5-byte ID in hex, and as decimal numbers of its "Last 3 bytes" (8 digits) and "Last 4 bytes" (10 digits); `card` calls them `decimal3` and `decimal4`.
- A written NSCK blank is such a card. It may still answer as an ISO card, so where one with ATQA `44 00`, SAK `20` and a 7-byte UID
  (or several cards) answers on the back, the signal is listened for 100 ms, and four tries at least, before the card is read or listed. Heard: it is an NSC card.
- An NSC card's signal can make REQA look like colliding cards: for several cards the 100 ms are listened once more before that is said.

## Ultralight and NTAG

- Tried for SAK `00` with a 7-byte UID. What answers none of its commands is read as Mifare Classic instead (copies with a wrong SAK).
- A refused or unknown command silences the tag: the field goes off for 35 ms and on and the tag is selected again. A refusal counts when it came twice.
- Type: page 0 is read, then GET_VERSION. Without an answer to that: `1A 00` (Ultralight C), else page 38 (plain Ultralight), page 44 (NTAG203),
  page 48 (Fudan FM11NT021). DETECT does the same, so that its list names the type. An unknown version is read until refused, at most 232 pages.
- Every page with its own READ, of which only the first 4 bytes are kept: near the end and before a read protected area a READ rolls over to
  page 0 without an error. FAST_READ is not used.
- The first page that stays refused ends the reading; it and all after it are unknown.
- Password and PACK read as `00`, so they are unknown unless a password is at hand. NTAG I2C 2K and plus 2K: sector 1 is not read.
- Then the signature, and the counters: of an NTAG213, 215, 216 only counter 2 and only if it is on, of an Ultralight EV1 all three.
- **Password:** only one that came with the card in memory (a file, or an earlier read of the same UID), only for UL11, UL21, NTAG213, 215 and 216,
  only for that UID. It is not sent if AUTHLIM of the tag is not 0; if the configuration cannot be read, not if the file has another AUTHLIM
  than 0. A refused password is not sent again for that UID until another one comes, or the unit restarts. It is sent too when the tag is only
  protected against writing, so that it can be kept.

## T5577

Facts and frames: `spec/lf_125k.md`, sections 3 and 5.

- Asking: read page 1, block 1. A T5577 is one that answers with `E0` and a known maker, the same 32 bits at least three times in a row,
  and did not send this before the question. Both polarities and 16, 32, 40, 50 or 64 periods per bit, Manchester. Up to 3 tries.
- Both forms of answer: a word every 32 bits, or every 36 with the sequence terminator (`spec/lf_125k.md`, section 5). With the terminator it
  gives the place where a word starts, in every answer anew. Without it the place comes from the first word, measured from the end of the command.
- The first word gives the polarity.
- READ then reads page 1 block 2 and page 0 blocks 0 to 7. A block counts when the same 32 bits came three times in a row, else it stays unknown.
- Settings (block 0) are shown only if they fit the rate and coding that were received. `000880E0` and `000880E8` are the
  factory settings.
- Blocks 1 to 7 are in use if they are not all zeros. Block 7 may hold a password, block 0 says whether it is on.
- No answer: the tag stays "Blank tag?" or "Unknown tag". Never "not a T5577".
- The edges of a command come from a timer. Field off at the end, as always.

## Pages

| page | shows |
|---|---|
| `card` | while reading: type, UID, bar; then the result, see below; the rest in `CARD.md` |
| `card_keys` | list: two rows for each sector, "0 A" with the key, or "unknown" |

Result for Ultralight and NTAG: type, UID, side, pages read of all, "Password:" none, for writing, read and write, set, protected (pages could
not be read) or unknown, "Locked:" yes if any lock bit is set, and the first NDEF record if it is a text or an address, cut to one line.

Result for Mifare Classic: type and size, UID, side (front, back), sectors read of all, keys known of all. After the
Gen1a backdoor: "Gen1a: read without keys" and the sectors. After the
chip maker's key also: the chip, how many sectors were read with it, and in how many of them a key is unknown.
With no key known at all, and not read with the chip maker's key: "Find keys on a PC: unit.py keys" (`KEYS.md`).
Result for HID: the 44 bits as 11 hex digits; facility and number if it is the 26-bit form with both markers and both parities right.
Result for FDX-B: country, 3 digits, and national number, 12 digits, as printed on tags; animal yes or no; the application bits if they are not 0.
Result for EM4100: ID in hex, decimal number (the lower 32 bits) and the usual "facility,number" form (8 and 16 bits), the carriers it answers at and those it may be made for, periods per bit.

- BACK while looking or reading cancels and stays on the page. Opening another page, or an update that arrives, cancels too.
  What was read so far stays, marked "Stopped".
- The last card stays in memory until the next one is read or the unit is switched off.
- The unit neither dims nor switches off during a pass.

## Commands

| command | does |
|---|---|
| `read` | the same as the READ key; answers at once. More forms: `CARD.md` |
| `read stop` | cancels |
| `card` | state (`none`, `searching`, `reading`, `done`, `removed`), then type, UID, ATQA, SAK, side, counts; `partial` if cancelled. After the Gen1a backdoor: `Gen1a: read without keys, sectors 3 9`. ISO 14443-B: `pupi`, `atqb`, `number`, side. Mifare after the maker's key: `chip <name>`, `maker key sectors 0-15` and `maker key sectors without keys <n>`. EM4100: `answers 125-375` and `made_for 250-375` (one number where it is one), `none` if not measured. FeliCa: `type`, `idm`, `pmm`, `ic`, `systems`, a `service` line each (code, system, `open` or `locked`, blocks), `read <n> blocks, <m> services locked` |
| `card keys` | one line for each sector: number, key A, key B, access bits; `-` for unknown |
| `card data` | one line for each block: number and 16 bytes; `??` for unknown bytes. Ultralight and NTAG: one line for each page, 4 bytes. FeliCa: service code, block number and 16 bytes of each block read |
| `felica poll [212\|424]` | back reader, FM17550 only, never writes: chip version, speed, the four tuning registers, then one Polling for `FFFF`: `idm`, `pmm`, `system`, the FIFO level and error bits, or `poll none`, `poll bad`, `poll dead`; for measuring |
| `felica read <service> <block> [<block> <block>] [212\|424]` | the same Polling, then one Read Without Encryption of 1 to 3 blocks (hex): `read <service> status <1> <2>`, then `block <n> <16 bytes>` each |
| `felica tune <27> <29> <26> <19> [212\|424]` | the same Polling with the four registers so (hex), which stay until the next start; `felica tune first` the values tried first |
| `felica listen [<18> <19> <1C> <26>]` | as a card, for measuring a foreign FeliCa reader; needs a reader chip with card mode (`SIMULATE.md`). For 3 s at 212 kbit/s it takes frames down and answers none, with these four registers (hex) for this run, else those SIMULATE uses. `listening` each second, then `receive`, `heard <n>`, `error bit <b>: <n>` (frames with that bit of register `06`; bit 3 is always set), the last three frames as `frame level <bytes in the FIFO> error <06> <first 20 bytes>`, and `gap <us>`, the time between the last two |
| `nsc raw [off ms]` | back reader, never writes: first the NSC signal, after 100 ms (or so many, at most 3500) without field, for up to 300 ms; then (not with `nsc listen [off ms]`, which says nothing to the card) the ISO 14443-A card there (UID, ATQA, SAK, `iso looks` with how many had no card or a collision, `iso ignores HALT` if it came again, `iso several` if another did; and if the SAK has bit `20` what RATS brought: `ATS` and the bytes, `no ATS`, or `RATS failed`), and of the signal: tries, tries with a frame, `repeats` with the 8 bytes that came twice over in tries without a frame, edges of the last try, the ID, the bits of its first whole run and its first 128 distances in 84 MHz counts; for measuring |
| `readers` | version register and FIFO test of both chips, and for reader 1 whether it has card mode (`SIMULATE.md`); only while nothing is being read |
| `lf em <kHz>` | 1 s at one carrier: ID, good frames, bits that did not fit, mean and spread of the high and the low half bits, antenna level at PC1; for measuring |
| `lf hid [low]` | 1 s at 125 kHz, PB3 high, or low with `low`: the 44 bits, good frames, bad pairs, mean of the short and the long waves; for measuring |
| `lf em4305 info [40\|55] [raw]` | asks an EM4305 for every word but 2, with a login where one is needed; reads only (`WRITE.md`) |
| `lf hts` | for measuring a K8678: field off (20 ms) and on, UID request, SELECT; then the options in force, the UID, configuration, CRC right or wrong, the time from the end of each frame to the first edge, and the first 24 distances of each answer with their level. Sends no login. Options below |
| `lf hts page <n>` | the same, then page n, 0 to 63. If the configuration has AUT set, `needs login` instead |
| `lf hts login page <n>` | the same with the login `BB DD 33 99`, sent only when AUT is set, once |
| `lf hts login page <a>-<b>` | the same, then the pages a to b with one login, also without `login` where none is needed. One line each, `page 4: FF800000 crc right`, no distances; a page that fails is asked once more, then `not decoded` or `crc wrong`, and the next one follows |
| `lf fdxb` | 1 s at 134.2 kHz: country, number, application bits, good frames, CRC errors, mean of the short and the long distances; for measuring |
| `lf read <page> <block>` | one T5577 read command, then the word, its rate and polarity, the time of its first bit after the command, `terminator` if there is one, or `no answer`. Another repeating word than the production data is shown as `heard`; for measuring |
| `lf read <page> <block> raw` | the same read, then the first edge after the command, the number of edges until the answer was known and the first 24 distances with their level, as `lf hts` prints them |
| `lf` | carrier on for 1 s, then the distances between rising edges as a table of counts; for measuring |

`lf hts` (`hitags.c`, sent by `rf_hw.c`). Options, in any order, each at most once:

| option | |
|---|---|
| `high` | PB3 high; else low |
| `load` | PB4 high from before the carrier comes on until it is off; else low |
| `break <6..10>` | carrier periods of a break, else 8 |
| `wait <280..520>` | carrier periods before the first frame, else 400 |
| `warm` | first 100 ms of carrier and 5 ms without, PB3, PB4 and the switches as they are; then the wait and the frames as usual |
| `repeat <1..8>` | the UID request up to so many times in one field, until one is decoded; else 5 |
| `khz <125\|175\|250\|300\|375\|500>` | at that carrier, else 125. Breaks, bits and the field-on wait as `spec/k8678.md` "Other carriers"; listening times and the expected answer times are those of 125 kHz counted in carrier periods. The distances printed are in µs as measured. `wait`, `break` and `repeat` apply as above. No write frame at any carrier. Of an answer's time 26 us are the unit's own and are not scaled; PB5 may stay high after a long frame past the start mark and into the data, and then lets short lows pass: a 0 is known by its rise, what has none counts as 1, and the CRC tells. At 500 kHz the UID request is sent up to 8 times unless `repeat` says otherwise. After a password it listens 8 ms and takes the `01` at the programming time counted in periods or in us; without it the pages are read all the same. A page that does not decode with a right CRC is asked once more, a single one too |
| `none` | no frame: 40 ms from carrier on, then first edge, number of edges and distances. With `high`, `load`, `warm`, `khz` only |

- The whole session is run by TIM3 and its interrupt, not by the main loop, the times of `warm` included.
  After each frame the unit listens 22 ms (UID request), 16 ms (SELECT, page), 8 ms (login) or 12 ms (password), then sends the next one, so
  the pauses are these plus the decoding.
- Of the UID requests before the last one only the first edge and the number of edges are kept and printed.
- UID: AC at 64 periods. All other answers: Manchester at 32. Edges of the first 1 ms after a frame are not used.
- A Manchester answer is placed by its time, 1622 µs after the frame at PB5, or 5728 µs after the password, which is answered after the programming time: after a long frame the receiver stays high into it. Up to four of
  the six ones of the start mark may be missing at the front. The first rise used is the first one within 40 µs of the start of a mark one, the
  others have to be within 48 µs of the half bits counted from it.
- The session ends at the first answer that is missing or cannot be decoded, for the UID request at the last one. A configuration with a wrong
  CRC ends it too: no login.
- An answer that cannot be decoded is shown with its distances and `no answer: not decoded`. The times printed are from the end of the frame,
  the last break; with `none`, from carrier on.

## Structure

- Layers: chip registers (`fm17580.c`, hardware only through a small bus interface), ISO 14443-A, Mifare Classic,
  the reading job. 125 kHz: capture (hardware), EM4100 decoder (distances in, ID out), job.
- The job is a state machine called from the main loop, no step over 20 ms. USB, keys and pages go on.
- Edges at PB5 come from TIM3 by interrupt, before USB in priority, so drawing a page does not lose any. The carrier is
  TIM4. PB4 is a low plain output
  meanwhile.
- SPI2 for the readers at 5.25 MHz, FIFO reads in one burst. The panel's bus is separate.
- A card in memory: 4 KB of data, a bit for each byte or block that is known, two keys for each sector with a flag.
- A card type is one entry in a table, so further types can be added.

## Tests on the PC

- A model of each Ultralight and NTAG type (`tests/app/fakes/fake_nt.c`): roll-over, protected pages, password with a limit, wrong answers,
  taken away at every step, a second card.
- A model of the reader chip at register level with a card behind it: 1K, 4K, 18 sectors, 7-byte UID, wrong SAK, unknown
  keys, access bits that forbid reading, card taken away at every step, no chip, a chip that never answers.
- The model fails the test when any command arrives that is not on the allowed list.
- A Gen1a copy with unknown keys, a genuine card and a Gen1b: who is sent `40`, what is read, the card taken away at every
  exchange. Cards that are no 1K with a 4-byte UID get no wake-up.
- Fudan chips with each of the maker's keys, an NXP card and a copy that refuse `64`: what is read, what is never
  claimed, the card taken away, the file, WRITE and `keys maker`.
- FeliCa (`tests/app/fakes/fake_felica.c`): a Standard card with two systems, open and locked services, and a Lite-S, behind
  the chip model at 212 and 424 kbit/s; CRC bytes left in the FIFO, a modulation window, the card taken away and back.
  Cards with 160 services in three systems, with more, and with more blocks than fit: read, listed, saved and loaded.
  The model checks the set-up, the 20 ms after field on and the gap after each answer, and ends the run at any
  Authentication or a write to a Standard card or a system block. An FM17580 sends no FeliCa.
- EM4100 from the distances in `spec/lf_125k.md`: all three rates, falling edges shifted, noise, start in the middle,
  wrong parity, noise only.
- HID and FDX-B from the test values in `spec/lf_formats.md`, and 1000 random ones each: start in the middle, jitter, a lost edge, one wrong bit, wrong CRC,
  wrong pair, noise only. No decoder takes the frames of another kind, nor SID and GID of all rates, for its own.
- A model of a T5577 behind the carrier: it decodes the gaps with the limits of the data sheet, answers reads and fails the test on
  any other frame, on a lock bit and on a wrong length. With a password, without production data, at three rates, taken away at every step.
- Pages and commands as in the `ui` suite, with pictures.

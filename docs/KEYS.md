# Finding Mifare Classic keys

For cards you own or may test. The unit collects, a PC calculates, the unit tries each candidate with a login. Nothing is
written to the card, and nothing goes to a server: the numbers stay on the unit and on your own PC.

Facts: `docs/spec/attacks.md`; reader chip: `docs/spec/reader_hf.md`. Cards of Fudan chips that take the maker's login
have a way of their own, "FM11RF08S" below, which needs no known key.

## Key memory

The unit keeps the Mifare Classic keys it has found and tries them on later cards.

- **Added:** every key A and B that READ finds, also of a pass that was cancelled or whose card was taken away, and a key
  that `keys try` or `keys any` proves. Built-in keys are left out, the calculated ones of the card too.
- **Used:** by READ, WRITE and ERASE, after the built-in keys and before the key lists, the newest first. It is the same
  mechanism as for the lists, about 20 ms a key on a sector that nothing before opens.
- **The file** is `keys/remembered.txt` on the drive, in the form of a key list. It can be read and edited; changes are
  picked up like those of a list. When a new key is found the unit writes the file again, with keys only: comments and
  bad lines do not stay.
- **Limit:** 1000 keys. A new one puts the oldest, at the end of the file, out. Lines beyond 1000 are not used.
- **Writing it:** at once without a PC, else when the PC has been quiet for 2 s; the PC sees no drive for that moment.
  Until then the new keys are held in memory, at most 80, and are not tried yet. They are lost if the unit is switched off first.
- **Off** (setting "Key memory"): nothing is added and the file is not used; it stays.
- **Forget** (setting "Forget key memory", or `keys forget ok`): deletes the file. The lists stay.

## Key lists

Put text files into the folder `keys/` of the drive: `.txt` or `.dic`, one key of 12 hex digits a line.
`remembered.txt` is the key memory above and counts apart from these.
Dictionaries such as Proxmark3's come with a checkout of it, in `client/dictionaries`: copy them to `keys/` yourself.

- Read: a key, and nothing of what follows it after a blank or a sign. Empty lines and lines that start with `#` are
  skipped. Any other line is bad: it is counted and skipped.
- A key that is built in (for every card) or listed before is a duplicate: counted and skipped. The keys for 18-sector
  cards are not: listed, they are tried on every card. Duplicates are found through a table of 8192 places, at most
  128 looked at per key: in a list made so that its keys collide, a later copy of such a key is taken twice.
- Limits: 4000 keys, 16 files, 192 KB together (comments count), 256 entries in the folder. What is beyond is left out, and `keys list` says
  which limit. Files in the order of the folder; no subfolders, no hidden files and none that start with `.`.
- All try the built-in keys first. Below, "the list" is the remembered keys followed by the lists. READ then the list;
  ERASE the list, then the keys of the card in memory; WRITE the keys of the card in memory, then the list.
- Cost: a sector that none of the earlier keys opens takes about 20 ms a listed key (key A and key B). With 2511 keys
  and no hit that is about 50 s a sector, 13 minutes for a 1K with no listed key at all; with 4000 keys 80 s a sector.
  A key that opened a sector is tried first on the next ones. BACK ends it at any time.

The unit does not search the files during a card: it keeps a copy outside the drive (`SPI_LAYOUT.md`). It looks at the
drive after the start, after a format, and after the PC has written, once the PC has been quiet for 2 s and nothing
else runs. The copy is written only if the lists differ, a little at a time: keys and USB go on, and 4000 keys take
about 1 to 2 s. Until the new copy is whole the old one is used; so it is while the drive cannot be read. No need to eject, but `keys list` shows when the new list is there.

## The way

1. The card is read into memory first (READ). At least one key must be known: a key from the key lists, or one entered.
   With none, a weak card gets one by darkside first (below).
2. **Kind of card**: the card's number for a login in clear, after a field reset, up to 8 times.

   | kind | numbers | way |
   |---|---|---|
   | static | always the same | static nested |
   | weak | from the 16-bit register, a new one each time | nested |
   | hard | not from the register | none here |

3. **Collecting** with the known key:
   - static nested: a login in clear with the known key, n logins inside with the known key, then a login on the target. The
     card's number of the last login is the first number 160 × (n + 1) steps on. Two samples, n = 0 and n = 1.
   - nested: 17 rounds of a login inside a login on the known sector measure the distance between the two numbers. It spreads by
     about 30 steps on a unit, so the window is the least to the most distance measured, 8 more on either side. Then a login in
     clear and one on the target: the numbers in the window whose first three parity bits fit are its candidates, about one in
     eight; a round without any does not count. Three samples.
   - Each sample is the target's number `nt` and the key stream `ks` that encrypted it; for nested, `nt` is only the candidate
     nearest the average.
4. **Calculating** on the PC: one sample leaves about 65,000 keys, the second one leaves the key. For nested, the sample with the
   fewest candidates is calculated for one candidate after the other, nearest the average first; a key must also fit a candidate
   of each other sample and the fourth parity bit. Static nested takes about 2 s on an ordinary PC, nested 2 to 12 s. If no key
   comes out or none opens the sector, `unit.py keys` collects again for nested, up to 4 times in all.
5. **Trying**: each candidate with one login on the target. Only a key that opened its sector is stored into the card in memory
   (`edit key`), and then tried on every sector still missing a key.

The login on the unit's side runs Crypto1 in software: the FM17580 sends and receives the parity bits as data (RxReg `1D`
bit 4), and the unit encrypts them itself. Only login commands (`60`, `61`) can go out encrypted.

## Commands

| command | does |
|---|---|
| `keys memory` | the key memory: on or off, the number of keys, the first 10, and `up to date` or why not |
| `keys forget ok` | forget the remembered keys |
| `keys list` | the key lists: files, keys, bad lines, duplicates, limit hit, and `up to date`, `drive not looked at yet` or why not |
| `keys` | the state and results of the last job |
| `keys kind` | which kind of card |
| `keys check <block> <a\|b>` | one login with the key in memory, Crypto1 on the unit's side; `check good` proves the way works |
| `keys try <block> <a\|b> <12 hex digits>` | one login with this key, the chip's own Crypto1 |
| `keys any <block> <a\|b> <keys>` | 1 to 23 keys, 12 hex digits each with nothing between, one login each until one opens |
| `keys maker` | the samples of every sector of the card in memory, with the chip maker's login |
| `keys static <block> <a\|b> <block> <a\|b>` | known block and key, target block and key: two samples, static nested |
| `keys nested <block> <a\|b> <block> <a\|b>` | the same for nested |
| `keys darkside <block> <a\|b>` | no key needed: the kind of card, then 8 rounds of darkside on the block |
| `keys stop` | ends a job; so does BACK on any page |

A job runs at most 30 s, darkside 10 minutes. It ends with both fields off. The card in memory gives the reader, the UID and the known key; a job
refuses to start without a Mifare Classic in memory, without the known key, or while something else runs.

The answer to `keys`:

    state done
    job static
    uid 04A1B2C3
    known 7 A
    target 11 B
    sample 0 first 01200145 enc ... par 1101 err 0100 nt 7EEF3586 ks ... fits yes
    sample 1 first 01200145 enc ... par 0111 err 1110 nt 322BC14D ks ... fits yes
    fails 0

- `first`: the card's number of the login in clear. `enc`: the number of the login on the target as received. `par`: its four
  parity bits as received, byte 0 first. `err`: 1 where a parity bit is not the odd parity of the byte as received (the form of
  `attacks.md` section 11). `nt`: the number as reckoned, `ks` = `enc` XOR `nt`. `fits`: the first three parity bits agree.
- `kind static|weak|hard|unknown`, with one `nt` line per number (`off`: not from the register).
- nested also gives `distances <least> <most> mid <average> from <rounds>, window <from> <to>`, three samples, and
  `cands <n>` at the end of each sample line: the numbers in the window that fit.
- `why <text>` when it failed.

## On the PC

    python tools/openkey/unit.py keys [--solver own|staticnested_2nt|fm11rf08s]

It reads `card keys`, asks for the kind, chooses static nested or nested, collects for each missing key, calculates, tries the
candidates on the card and stores the proven key. With no key at all on a weak card it gets the first by darkside. Each new key is tried on all sectors. At the end it says what is still missing.
`READ` the card again afterwards for the data of the opened sectors.

The calculation is `tools/openkey/mfsolve.py` (Python only, no extra packages), also on its own:

    python tools/openkey/mfsolve.py UID NT1 KS1 NT2 KS2

The key stream bits of even steps depend only on the odd bits of the state and those of odd steps only on the even bits. Both
halves are built on their own, 2^19 each, joined by the linear feedback, and stepped back to the key.

## Darkside

For a weak card when no key at all is known (`docs/spec/attacks.md` section 4). `unit.py keys` uses it by itself then.

1. `keys darkside <block> <a|b>`: first the kind of card as `keys kind`; a static, hard or unknown kind ends the job with the
   reason.
2. Each try: field off and on, select, the login on the block in clear. Only the number of the first try counts; a try with
   another number is dropped (the number goes by the time since the field came on). 3000 in a row without it end the job.
3. Then 8 bytes: the reader's number `00 00 00 xx`, `xx` the round number in its top 3 bits, and 4 zero bytes, with chosen
   parity bits. Only a 4-bit answer counts: those parity bits and the answer XOR `5` are kept. Round one tries all 256
   parity values, the others keep the bits of bytes 0 to 2 and try the 32 values of the rest. A round that runs out ends the
   job: the card does not send the 4-bit answer, and darkside does not work on it.
4. Done after 8 rounds. Each try takes about 50 ms; with the number every time, about 25 s at most. How often a card gives
   the same number again decides the time.

Answer of `keys`:

    state done
    job darkside
    uid 04A1B2C3
    kind weak
    target 11 B
    rounds 8 of 8
    darkside nt 01200145 par 3A3B... ks 0E05... sent 000000E000000000
    fails 0

`par`: one byte a round, round one first, bit k for byte k. `ks`: the answers XOR `5`, one byte a round. `sent`: the 8
bytes of the last round. This is the input form of `nonce2key` (`docs/spec/attacks.md` section 11): UID, `nt`, `par`, `ks`.

**The calculation is a program of its own**: `unit.py keys` starts `nonce2key` from the Proxmark3 project; build it as in
"Other solvers" below. Every 12-digit hex word of its output is a candidate, tried with a
login; with none that opens, it collects again, up to 4 times. The key found goes into the card in memory, then nested
finds the others. `nonce2key` assumes a reader number that is zero but for the round bits, which is what is sent; that it
fits a real card was not tried.

`nonce2key` works only if the key stream of the reader number's last byte does not depend on the round bits. On a card
model about one card number in five does not meet that; the program then prints a wrong key, which the login refuses.
Another collection helps only if the card gives another number.

## FM11RF08S

This chip sends the same encrypted number for every login inside a login, so static nested and nested fail on it.
It takes the maker's login (`docs/spec/attacks.md` section 7), and READ already gets its data that way (`READ.md`).
Its sector keys are found like this:

    python tools/openkey/unit.py keys --solver fm11rf08s

1. READ the card first. No key has to be known.
2. `keys maker`: for each sector and key A and B, the maker's login and a login inside it (the number in clear), then
   the maker's login again and an ordinary login inside it (the number encrypted, and its parity error bits).
   The first sample is taken twice; if the two encrypted numbers differ, the card is not of this kind and the job
   ends. About 1 s for a 1K and 3 s for a 4K; at most 30 s; BACK and `keys stop` end it.
3. `staticnested_1nt` on the PC, once a missing key: UID, sector, clear number, encrypted number, parity error bits.
   It writes tens of thousands of candidates to `keys_<uid>_<sector>_<number>.dic`, in a temporary folder.
4. Candidates found in more than one sector are tried first: a key used twice is found within seconds.
5. The rest, shortest list first, with `keys any`, about 60 keys a second: **10 minutes or more for one key that no
   other sector shares.** Ctrl-C ends it; the keys found so far stay in the card in memory.
6. Each key found is stored into the card in memory and tried on the other sectors. `save` keeps it.

Answer of `keys maker`:

    state done
    job maker
    uid 04A1B2C3
    backdoor A396EFA4E24F
    chip FM11RF08S
    maker 0 a nt 01200145 enc 5B53528E err 0101
    maker 0 b nt ...
    samples 32 of 32
    fails 0

`nt` is the number in clear, `enc` the one of the ordinary login as received, `err` as above. A sample that could not be
taken has no line. Answer of `keys any`: `any good <key>` or `any none`, and `tried <n>`.

`staticnested_1nt` is built as in "Other solvers" below.

The lists could be shortened before trying by `staticnested_2x1nt_rf08s` (two lists of one sector) and
`staticnested_2x1nt_rf08s_1key` (the other key of a sector once one is known). OpenKey does not call them: their
arguments and output are not in `docs/spec/` (`cut_pair()` in `tools/openkey/findkeys.py` is the place).

## Capture keys

A reader that opens a card runs the Crypto1 login the card would answer. If the unit acts as that
card, it can record the reader's logins, and a PC finds the reader's key from them, the way
Proxmark3 calls `mfkey32`. For cards and readers you own. The card side is `docs/spec/card_mode.md`.

- The unit shows a 4-byte UID to the reader (the Mifare Classic in memory, or a default) and answers
  each login with a fresh card number on the 16-bit register, not the maker's SysTick count whose
  last byte on air is always `00` (`attacks.md` section 2, `card_mode.md` section 4). It keeps up to
  8 logins: for each the UID, the block, key A or B, the number `nt`, and the reader's encrypted
  `{nr}` and `{ar}`.
- Two logins with the **same key** (same block, same key type) give the key. The two card numbers
  may differ; Proxmark3 calls that `mfkey32v2`.
- The card side answers the reader through reader 1's card mode (the ISO 14443-A side of SIMULATE),
  so it needs a reader chip that has it: an FM17550, not an FM17580 (`card_mode.md`). When reader 1
  has none, the page and `capture start` refuse with "Needs a reader chip with card mode."

On the unit:

| command | does |
|---|---|
| `capture` | the state, the UID, the login count, one line per login, and the saved file |
| `capture start` | begin a session (refused if reader 1 has no card mode) |
| `capture stop` | end the session and save the logins |

A session ends with `capture stop`, with BACK or OK on the page, when the page is left, and by itself after 5 minutes, which
the page then says. However it ends, the logins are saved to `logs/captured.txt` on the drive, one
line a login: `uid block key nt nr ar`, hex, the first byte on air first. After a format or an update that arrives, they are saved once it is through.

On the PC:

    python tools/openkey/unit.py capture [--solver own|mfkey32v2] [--add]

It reads `logs/captured.txt` (or the `capture` command), groups the logins by UID, block and key
type, solves each group of two or more, prints the keys and offers to add them to `keys/captured.dic`
so READ tries them (`--add`: without asking). The own solver `tools/openkey/mfreader.py` needs no
extra programs and takes a few seconds a key; on its own:

    python tools/openkey/mfreader.py UID NT1 NR1 AR1 NT2 NR2 AR2

`--solver mfkey32v2` starts that program from the Proxmark3 project instead, built as in "Other solvers".

## Other solvers

Not needed for static nested and nested: the own solver covers both. Darkside needs `nonce2key` (above). FM11RF08S needs
`staticnested_1nt`. `staticnested_2nt` and `mfkey32v2` are optional, chosen with `--solver`.

All four come from the Proxmark3 project (Iceman fork). Their source is in `tools/solvers/`, under GPL-3.0-or-later and apart
from the MIT code: OpenKey's scripts only start them as programs. Build them once:

    python tools/solvers/build.py

- It needs GCC or Clang with pthread: `CC`, else `cc`, `gcc` or `clang` on `PATH`. On Windows that is the MinGW 64-bit GCC of MSYS2
  or ProxSpace; Visual Studio cannot build them.
- The programs go into `tools/openkey/solvers/`, which git ignores. On Windows they need no DLL beside them.
- `staticnested_2nt` takes UID, number 1, key stream 1, number 2, key stream 2, hex in the order on air
  (`docs/spec/attacks.md` section 11); every 12-digit hex word of its output counts as a candidate; colour codes are dropped.
- `staticnested_1nt` is used by `fm11rf08s` only: for a static card two samples are far quicker.

## What cannot be found

- **Hard cards** (newer genuine cards, many "EV1" and "Plus"): hardnested is not part of OpenKey.
- **No key at all on a static or hard card**: darkside needs a weak card; find one key with the key lists first.
- **No key at all, and `nonce2key` not built**: darkside needs it (above).
- **FM11RF08 with numbers that are not static**, and other chips that take the maker's login: their data is read,
  their keys only by the ways above, with a known key. Keys of blocks 128 to 135 are not looked for.
- A key B that the access bits make readable data: it is no key and is not looked for.
- A weak card with static nested: the numbers do not fit. `keys kind` decides.
- Keys of a sector whose login the card refuses with every key, for example a damaged trailer.

## Measured on the unit

- The software login (RxReg `1D` bit 4, parity bits as data) works on the FM17580.
- Key bits: key byte 0 first, each byte least significant bit first. Logins with keys that are not all `FF` succeed.

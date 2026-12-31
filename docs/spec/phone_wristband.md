# Putting a Classic card onto a phone or wristband

Written by the reference session. The way the maker's program fills a phone's own card emulation. The unit is always the **reader** here; it does not
imitate a card. Commands for blanks are in `mifare_blanks.md`, reading and logging in in `reader_hf.md`.

| mark | meaning |
|---|---|
| **V** | seen in the maker's program and the reference firmware, which do the same here |
| **M** | text on the maker's screen |
| **P** | public: ISO 14443-3, Mifare Classic data sheet, Proxmark3 |
| **S** | conclusion or advice of this file |
| **?** | uncertain |

**Nothing here was ever tried: no run with a phone or a wristband is recorded, neither with the reference firmware nor with the maker's program.**

## 1. Why it takes two steps

A phone takes a new card in only by reading a real one, and it reads only cards whose keys it knows. It takes the UID from the card, but not the content of
sectors with other keys (M, S). So:

| step | who | what |
|---|---|---|
| 1 READ | unit, real card | read all sectors with their keys |
| 2 WRITE | unit, changeable card | UID of the real card, **factory keys in all sectors, no content** |
| 3 | person, phone | let the phone read this card as a new one, and **make it the standard card** |
| 4 SIMULATE | unit, phone | write all sectors into the phone; block 0 is refused, and that is right |

"SIMULATE" is the maker's name for step 4. It is an ordinary write.

## 2. Step 2: the card for the phone

### What the maker's program does (V)

1. Block 0: from the stored image of this UID, unchanged. Without an image: UID, XOR of the four UID bytes, SAK, ATQA, then `00`.
2. Select the card, halt it, wake it up as Gen1a (`40` with 7 bits, `43`), write block 0. If it fails: field off, once more.
3. Then the trailers of sectors 0 to 15, in the same way, each with a second try: `FF FF FF FF FF FF  FF 07 80 69  FF FF FF FF FF FF`.
4. If the card is not a Gen1a: write block 0 by an ordinary login with the factory key. **The trailers are then left alone.**

### What to do better (S)

| point | why |
|---|---|
| only cards with a 4-byte UID and 16 sectors | the program knows no other trailers; without an image, the check byte is wrong for 7 bytes |
| check the check byte (byte 4) before writing | a wrong one can make the blank unreachable (P) |
| clear the data blocks too | the program leaves the old content of the blank in place, and the phone takes it in |
| with an ordinary (CUID) blank: check that every sector opens with the factory key, and write the trailers too | else the phone cannot read it |
| read back UID, block 0 and trailers | the program reads nothing back |
| no blank that takes its UID only once | the card is needed for a minute only |

The blank is free again after step 3.

## 3. Step 4: writing into the phone

### What the maker's program does (V)

It uses the same function as for copying a card. Order of tries, until one succeeds:

| no. | way | on a phone |
|---|---|---|
| 1 | Gen1a: `40`, `43` | no answer expected (S) |
| 2 | `20`, `23` | the same |
| 3 | `40` alone | the same |
| 4 | another login kind of changeable cards | the same |
| 5 | M+, only if its settings block is found | not found (S) |
| 6 | **ordinary login and write, block by block from 0** | the one that should work (S) |
| 7, 8 | QL88, HUID | not reached if 6 succeeds |

In way 6 it tries for each block, until one works: factory key as A, factory key as B, key B of the card, key A of the card. So a second run after a
break finds the sectors that already have their new keys. Before each further try: halt, `52`, select. If all four fail: field off and once more.

- Block 0 may fail; the program goes on.
- If a **later** block fails while block 0 was refused, it stops at once.
- Success is shown only if **block 0 was refused and nothing else failed**. If the phone takes block 0 too, it says "write failed", although everything is
  written.
- The UID is not compared with the image. Another phone card, or another card, in the field would be written.
- Nothing is read back.
- Without a stored image of this UID it only tries to write the UID, which must fail here.
- The commands that seal some changeable cards are sent only if no block failed, so not to a phone that refuses block 0.

### Suggested order (S)

| step | what | if not |
|---|---|---|
| 1 | complete image: all 16 sectors read, both keys of each known | refuse |
| 2 | select; **UID must be that of the image** | "Choose the card on the phone" |
| 3 | `60` for each sector with the factory key, or the key of the card | say which sector |
| 4 | sector by sector: data blocks, then the trailer. Sector 0 without block 0 | field off, select, compare the UID, once more; then stop |
| 5 | read everything back except key A, log in with both keys | report |

- Only the ordinary commands `60`, `61`, `30`, `A0`. The wake-ups for changeable cards are of no use here and only take time.
- Do not write block 0 at all. The phone has chosen its UID, and a phone that did accept it would be changed for nothing.
- **Check the access bits of each trailer before writing:** each bit is stored twice, once inverted. A wrong set can close the sector for good on a real card (P);
  whether deleting the card on the phone undoes it is probable, not known (?).
- An image with unknown keys must not be written: key A always reads as `00` (P), and those zeros would become the key.

### How to tell the phone's state

| seen | probable reason | mark |
|---|---|---|
| UID starts with `08`, another one at each start of the field | random number: no such card is chosen on the phone | P for `08`; S for the reason |
| right UID, SAK not `08` | the phone adds a second card type, for example `28` = `08` + `20`; bit 3 (`08`) says Classic 1K | P for the bits; phones: ? |
| right UID, factory key refused in a sector | already written, or another content was taken in | S |
| no answer | display off, or another standard card | S |

So decide by bit 3 of the SAK, not by `08` exactly, or some phones may be refused.

## 4. Limits

| what | why | mark |
|---|---|---|
| Classic 1K with 4-byte UID only | see section 2 | V, S |
| whether a phone offers this at all | depends on maker and country; the maker's text only says "phone or wristband with NFC" | M, ? |
| 125 kHz cards | a phone has no such antenna | P |
| Ultralight, NTAG, DESFire | not covered by the maker's program | V |
| card whose content the door changes at each use | after step 4, card and phone go separate ways; the older one may be refused | S |
| the phone's own cards for payment and transport | another kind of card; nothing here touches them as long as the UID is compared first | S |

## 5. Test without a phone (S)

Step 4 can be checked with a card that behaves the same way: **a genuine Classic 1K with factory keys**. It refuses block 0 and
accepts the rest. Take an image, put the UID of this card into the image's block 0 for the comparison, and write. Expected:
63 blocks written, block 0 not tried, all read back equal. The trailers of the image must allow changing the keys, so that
the card can be set back afterwards.

## 6. Not known

| what | how to find out |
|---|---|
| UID, ATQA and SAK of a phone with a chosen card | hold it to the reader, `CARD` page |
| does the phone take all 63 blocks, and the access bits | the first real try, with a card of no value |
| does it keep the content after a restart, and after a new choice of card | read again |
| is the time limit for writing long enough for a phone | measure the time to the 4-bit answer; a card needs a few ms |

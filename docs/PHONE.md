# Copy to phone/wristband

Puts a Mifare Classic card in memory into the card emulation of a phone or wristband, the unit being the reader. Facts:
`spec/phone_wristband.md`. It is an ordinary write (`WRITE.md`) with fewer things allowed. Whether a phone or wristband
takes part at all depends on its maker and country.

Start: the card page, OK, "To phone/wristband".

Only a Classic 1K with a 4-byte UID, all 64 blocks and both keys of each sector known, a check byte that fits, and
consistent access bits. Anything else is said on the first page.

## Pages

| page | does | OK | BACK |
|---|---|---|---|
| `phone` | what it is | step 1; RIGHT goes to step 3, for a phone that has the card already | card page |
| `phone_card` | step 1: writes a spare changeable card | look, write, answer the question about the UID, next | `phone` |
| `phone_add` | step 2: the user adds that card in the phone's wallet and makes it the standard card | step 3 | `phone_card` |
| `phone_write` | step 3: writes the sectors into the phone | look, write, done | `phone_add` |

WRITE looks again. While writing BACK stops after the block in work. Waits end as in `WRITE.md`.

## Step 1: the card for the phone

- Written: block 0 of the card, zeros in all data blocks, trailers `FF FF FF FF FF FF FF 07 80 69 FF FF FF FF FF FF`.
  Then everything is read back.
- The card is only for the phone: it is not locked (setting "M+ lock") and no seal is offered.
- A blank without a wake-up gets block 0 first. Only when it has been taken and reads back are the data and trailers
  written; a card that refuses it is left as it was. A blank with a wake-up is known to take any UID.
- Sectors are opened with the built-in keys, those of the card and the lists.
- Refused: a blank whose UID goes only once; one that cannot take the UID; one with the card's UID that holds data or
  other trailers, which may be the original.

## Step 3: the phone

- Before anything: the UID must be the card's, bit 3 of the SAK set, and every sector must open with the factory key or
  a key of the card. Otherwise nothing is written, and the page says which.
- Only logins, reads and writes. No wake-up, no `80 00`, no block 255.
- Blocks 1 to 63; block 0 is never sent. All are read back and compared.
- A second OK is always asked: on the original card this writes the data in memory back. The page says also when what
  answers already has keys of the card.
- A refused write is retried as in `WRITE.md` (3 reselects), not the spec's field off, once more, stop.

Not known: what UID, ATQA and SAK a phone shows, whether it takes all blocks and access bits, whether it keeps them.
None of this was tried with a phone or a wristband.

## Commands

| command | does |
|---|---|
| `phone` | the page, and whether the card in memory can be copied |
| `phone start` | opens `phone` |
| `phone card`, `phone write` | looks, as OK on `phone_card` or `phone_write` |
| `phone add` | opens `phone_add` |
| `write`, `write go <uid>`, `write uid <uid\|no>`, `write stop` | the state, start, the question and stop, as for WRITE |

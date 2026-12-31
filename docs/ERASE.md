# Erasing a card

ERASE puts a card back to a blank state. The page is `erase`, the menu tile "Erase card". It has no engine of its own: the look, the lock, the writing and the
comparison are those of WRITE (`WRITE.md`), with an empty card as the source instead of the card in memory. The card in memory and saved cards stay as they are.

## Steps

One key press, one step. Nothing polls.

| step | what happens | writes |
|---|---|---|
| 1. OK | one look: 13.56 MHz on both sides, then 125 kHz on the back. The page shows kind, side, UID, what is erased and what stays | no |
| 2. OK | "Everything on this card is deleted. It cannot be undone." | no |
| 3. OK | the erase; BACK stops after the block in work and says what was read back | yes |
| 4. result | everything read back and compared | no |

- **Two chips** (a card with one for 13.56 MHz and one for 125 kHz): both are looked at and one is shown, 13.56 MHz first. "Two chips:" names it; LEFT and RIGHT show
  the other. Each has its own lines and its own start. OK erases the chip shown, only that one, and the last question names it. To erase the other, look again.
- A chip that answers and is refused is shown too, with its reason. Two cards on a 13.56 MHz side: no look at 125 kHz.
- 175 to 500 kHz are looked at too, to name such a tag; with a 13.56 MHz chip found, only for a tag heard at 125 kHz.
- The power key, `off`, `reboot`, `recovery` and a changed card in memory end an erase at the safe points of `WRITE.md`,
  "A stop from outside". "Stopped. Not finished." adds "Erase again to finish.".
- BACK leaves at every point. What forbids the start is red. The battery, dimming and power-off rules are those of WRITE.
- "It is also in memory." is said of a Mifare card with the UID of the card in memory, and of a 125 kHz tag with its EM4100 number. Saved cards are not looked at.

## Mifare Classic: 1K, 4K, Mini, M+

| | |
|---|---|
| data blocks | zero |
| trailers | key A and key B `FF FF FF FF FF FF`, access `FF 07 80 69` |
| block 0 | never written, on no card |

- Keys: the built-in list and the lists of `keys/`, as READ (`KEYS.md`), then those of the card in memory. A list that changes between the look and OK asks for a new look. In each sector the data blocks first, then the trailer; sectors from 1 up, 0 last. Equal blocks are not written.
- A sector stays as it is, and is listed before the start, if it opens with no known key, or its access bits forbid a block or its trailer, or hide a block, or it is sector 0
  with block 0 read only and access bits that can never change. If none can be erased, there is no start.
- M+ and M+7B: as a 1K, over all 18 sectors, blocks 0 to 71. Block 255 is only read, after a login, to know the kind.
- Gen1a, Gen1b, USCUID, UFUID, PFUID and M1-7B: the same content after the wake-up, also where the keys are unknown.
- GDM: as an ordinary card, its keys are needed; written after the login `80` where that works (`WRITE.md`).
- USCUID, UFUID, PFUID, M1-7B and GDM: the field goes off before the read back. Nothing is configured or sealed, and the UID, hidden blocks
  included, stays.
- A card with nothing to change: "Already empty."

Refused as a whole, before any write:

| card | told by |
|---|---|
| QL88, HUID | as in "Kinds of Mifare blanks" of `WRITE.md`; the two calculated keys are tried first on sector 0 |
| unused FUID | UID `AA 55 C3 96` |
| 2K; 18 sectors, but no M+ | the blocks the card has; the M+ marks |
| M+ that does not answer with 18 sectors | the M+ marks, the blocks the card has |
| Ultralight, NTAG (SAK `00`) | "Not erased by this unit." |

A HUID blank that still has the factory keys cannot be told from an ordinary card; its block 0 is not written, so its UID can still be set.

## T5577 (125 kHz)

A tag that answers the T5577 question is erased. One that does not, and is no K8678 or EM4305, may have a password: the page says
so and OK first sends the block 0 write (`00 08 80 E8`) without password, then the T5577 question: a tag without password
whose content cannot be asked (HID, FDX-B) answers now. Else the passwords of `WRITE.md`, "T5577 with a password", are
tried. Each try is only the block 0 write with password, then the T5577 question. No answer to any: "Not erased", nothing
else was sent. An ordinary EM4100 tag ends there too. Once open it is erased as below, and ends without password. "Opened
with password …" is said only if a password try opened it.
This holds too for a tag also heard at 175 to 500 kHz (`WRITE.md`, "Tags for another carrier").

- Blocks 1 to 7 are written to zero, then block 0 to `00 08 80 E8` (`spec/lf_125k.md` section 5). Block 0 to 7 are read back.
- Before the first frame the tag is heard again: its number, and its answer to the T5577 question. A listen that misses is repeated, three in all; another number ends it at once.
- Page 1 is never written, no password is set, no lock bit, whatever the setting "T5577 lock" says. A tag that answers is
  not tried with passwords when a block does not take.

## EM4305

Only a chip proven an EM4305 as by WRITE: chip type 9, words 0 and 1 read. An EM4205 or another EM4x05 is refused.

- Words 6 and 5 are written to zero, then word 4 to `0002008F`, the factory setting (`spec/em4305.md`, "Measured on one new blank"): biphase, 32 periods, no login. Logins and repeats are those of WRITE (`WRITE.md`).
- Words 4, 5 and 6 are read back. "Erased. Read back factory setting." only when all three are equal; a locked or refused word leaves it unfinished.
- Word 4 gets no value but this and the one of WRITE. Word 2 (password) is never written, no protect command is sent, other words stay.
- A blank that already reads so: "Already empty."

## K8678 and ID8211

Only with the full proof of WRITE (UID, configuration, page 43). Pages 4 and 5 get the number of a new one, `00000021E6`, through the same locked path. Nothing else is
written: settings, password and other pages stay.

At 125 kHz only: a K8678 made for 175 to 500 kHz is refused, though WRITE writes it.

A refused 125 kHz tag shows one line of ERASE's own that says why, never the lines of WRITE.

Where ERASE goes on after a look that failed goes by a reason code (`write_int.h`), not by the words; the words for a card
instead of a blank stand beside it.

## Commands

| command | does |
|---|---|
| `erase look` | step 1 |
| `erase` | state, card, lines, progress, result; with two chips also a line for each, the shown one marked |
| `erase show hf`, `erase show lf` | shows that chip |
| `erase go <uid>` | the erase of the chip shown, without the last question; the UID as given by `erase look`, for 125 kHz `lf` |
| `erase stop` | cancels |

## Tests on the PC

Suite `erase`: two chips, both allowed, one refused, only one answering; each kind above with the card models of WRITE, M+ and M+7B over 18 sectors, partly known keys, refused cards without a write frame, block 0 never written, taken away, swapped and stopped at
many moments, a refused write, the card in memory unchanged.

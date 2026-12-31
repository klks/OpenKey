# OpenKey app: what it does

## Main menu

Eight tiles in the Keyway look, named after what one wants to do.

| tile | does |
|---|---|
| Read card | the card page: DETECT lists what is there, READ reads it with all known keys, EDIT changes the copy in memory; then save, write or simulate |
| Clone card | the same page with a guide: DETECT, READ, EDIT if wanted, swap cards, WRITE, compare |
| (card page, OK) | a Classic card onto a phone or wristband, in two writes (`PHONE.md`) |
| Saved cards | list, open, rename, delete; an opened card can be written and simulated |
| Simulate | the unit acts as the card: 125 kHz tags, NSC, and with a reader chip with card mode ISO 14443-A up to the selection, Ultralight and NTAG with their pages and Mifare Classic with its sectors, and FeliCa cards with their open blocks; a reader may write to all three (`SIMULATE.md`) |
| Capture keys | act as a card and record a reader's Mifare Classic logins, to find the reader's key on a PC (`KEYS.md`); needs a reader chip with card mode |
| Frequency | measures an unknown reader (`FREQUENCY.md`); for 125 kHz needs the U8 circuit (`UPGRADES.md`) and says so if it is missing |
| Erase card | back to blank (`ERASE.md`) |
| Settings | brightness, screen times, sound, battery type, T5577 lock, key memory, M+ lock, WiFi (`WIFI.md`), hardware test, update, drive, recovery, about |

## Behaviour

- Direct keys on the menu: READ and DETECT open the card page and start at once, WRITE opens Clone card, SIMULATE
  Simulate, EDIT Saved cards, OTHER Settings.
- No card is searched for in the background: work starts only on a key press, one pass each.
- Writing: look at the blank first, warn if it is the original, ask, write, read back and compare. A copy of only the UID is
  always called that.
- Writing and erasing: show which card is affected, ask once.
- BACK cancels a running job within a second.
- On battery: dim after 30 s, off after 2 min, both adjustable. Never while on USB or while
  working on a card.
- Font: Montserrat.
- Every page and every job can be reached and followed by command (`UI.md`).

## Cards

All card code is written fresh (`AGENTS.md`).

1. **Cards:** Mifare Classic; EM4100, HID, FDX-B, SID, GID and T5577 content, written to T5577; NSC, written to NSCK;
   FeliCa on the back with an FM17550, read where no key is needed, a Lite-S written to a Lite-S (`READ.md`, `WRITE.md`).
2. **Blanks:** T5577, Mifare cards with a changeable ID, NSCK.
3. **Special blanks:**

   | blank | used for | what it is | knowledge from |
   |---|---|---|---|
   | M+ | Mifare Classic | directly writable card (Gen2/CUID kind), no secret; not Mifare Plus | public notes |
   | USCUID, UFUID, PFUID, M1-7B | Mifare Classic; M1-7B for 7-byte UIDs | written after a wake-up; a UFUID or PFUID is sealed only on request (`WRITE.md`) | `spec/mifare_blanks.md` |
   | GDM, GDCUID, UCUID | Mifare Classic | a login `80` opens them for writing | `spec/mifare_blanks.md` |
   | M+7B | Mifare Classic, 7-byte UID | an M+ with the second mark in block 255, written the same way | `spec/mifare_blanks.md` |
   | K8678 | EM4100, 125 kHz | ID-F8268, a Hitag S kind of chip with a publicly known default password | public notes, one test; `spec/k8678.md`; WRITE puts the number on it (`WRITE.md`) |
   | NSCK | NSC, a 13.56 MHz format of its own | commands and one trace are public; the scrambling of the data is not | `spec/nsck.md` |
   | QL88, HUID | Mifare Classic | in effect CUID with a key calculated from the UID; QL88 has 18 sectors. The fixed keys are built in | `spec/ql88_huid.md` |
   | EM4305, EM4205 | EM4100, 125 kHz | EM4x05 chip with words of 32 bits; told by asking; WRITE puts the number on it (`WRITE.md`), ERASE the factory setting back (`ERASE.md`) | `spec/em4305.md` |
   | ID8265, ID8210 | EM4100, 125 kHz | Hitag µ kind of chip, often sold as T55xx; password publicly known; chosen by the user on the write page | `spec/id8265_id8210.md` |

   Public notes: `doc/magic_cards_notes.md` of the Proxmark3 project (Iceman). Facts only; its code is
   GPL and is not copied.

   The app has all fixed keys and passwords built in, in one table of their own, with their source:
   public or found only in the vendor's program. READ, WRITE and ERASE also try the remembered keys of earlier cards and the user's lists in `keys/` on the drive
   (`KEYS.md`). A Gen1a copy whose keys are not known is read without them (`READ.md`, "The Gen1a backdoor").
   Unknown Mifare Classic keys are found with a PC: the unit collects, `unit.py keys` calculates and the unit proves each key
   with a login; with one key known by nested, with none on a weak card by darkside (`KEYS.md`).

   A clone sets no password on a blank and changes no lock of its own accord: a T5577 gets a password only with the
   setting "T5577 lock", an M+ is locked only as the setting "M+ lock" says, default nothing (`WRITE.md`). A blank that takes a new
   UID only once (FUID, QL88 tags sold as FUID) is handled as single-use:

   - Before anything is written, the app only selects, logs in and reads. The exceptions are the wake-ups (`40` `43`, `20` `23`), a read of the
     settings after them (`E0 00`) and the question `80 00`, which WRITE and ERASE send (`WRITE.md`). No command that changes a setting goes to
     a blank, the seal below apart.
   - Whether the UID is still free: on a QL88 or HUID the access bits of block 3 must allow writing block 0; a
     FUID of the USCUID kind is known only by the factory UID, `AA 55 C3 96`. A used FUID cannot be told from
     a CUID: the page says "May take a new UID only once", and the question about block 0 stands.
   - Data first, read back and compared. Block 0 last, only the trailer of its sector comes later (`WRITE.md`), after a question of its own that says "only
     once". Its check byte (BCC) is tested before it is sent, and it is sent a single time.

   Switching off a blank's wake-up command for good (UFUID, PFUID: "seal") is a separate choice that
   asks first, never part of a normal clone (`WRITE.md`, "The seal").

   A blank type is one line of the table in `app/src/write/blank.c`: how it is told and how it is written and
   compared (`WRITE.md`). NSCK has a part of its own (`WRITE.md`, "NSC onto NSCK").
4. ISO 14443-B: told, with its PUPI, ATQB and, for a Chinese ID card, the 8-byte number. Not saved, not copied (`READ.md`).
5. CPU cards (also DESFire) and SM7 cards: named, with UID, ATQA and SAK; saved; only the UID is copied onto a Mifare blank.
   A Mifare Classic with a CPU part is read and written as a Classic (`READ.md`, `WRITE.md`).
6. NTAG/Ultralight: read, save, edit the user pages, write onto a tag of the same type, with
   the UID onto a changeable tag of a recognised kind (`READ.md`, `WRITE.md`).

## Card files

Flipper Zero text files in `cards/` on the drive: `.nfc` for 13.56 MHz, `.rfid` for 125 kHz, `.t55` for T5577 content.
Details, and what goes beyond that format: `SAVE.md`.

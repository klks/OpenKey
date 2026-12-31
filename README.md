# OpenKey

Open firmware for the CopyKEY X6 and X100, handheld RFID/NFC copiers. It replaces the original firmware
completely: own bootloader, own app, English user interface, no cloud, no account, no encryption.

> **Experimental. Use at your own risk.**
>
> - This is experimental software, and for some units also a **hardware modification** (soldering).
>   It can make your unit unusable, and it can spoil cards.
> - It was developed **with AI assistance**: an AI wrote most of the code and documents, a person decided and tested on
>   a real unit, and only one. Expect mistakes, and check what matters to you.
> - Installing **erases the original firmware's saved cards and settings**, and there is no supported way back to the
>   original firmware.
> - No warranty of any kind, see `LICENSE`.

![Main menu](docs/images/menu.png) ![A card that was read](docs/images/card.png)

## What it does

| | |
|---|---|
| Read | Mifare Classic (Mini, 1K, 2K, 4K, 1K with 18 sectors) with known keys, Ultralight and NTAG, on the front and the back; there too the UID of CPU and SM7 cards and the numbers of ISO 14443-B cards; on the back EM4100 at 125 to 500 kHz, HID, SID, GID, FDX-B and T5577; FeliCa on the back with an FM17550 as reader chip |
| Edit | the copy in memory |
| Write | onto blanks, also with a step by step guide for cloning: Mifare Classic, Ultralight and NTAG, T5577, K8678 and others |
| Erase | Mifare Classic, T5577, K8678 and EM4305 back to blank |
| Simulate | 125 kHz tags; with an FM17550 as back reader chip also NSC, the UID of ISO 14443-A cards, Ultralight and NTAG with their pages and Mifare Classic with its sectors, and FeliCa cards with their open blocks; a reader may write to all three |
| Measure | the frequency of an unknown reader; 125 kHz needs the U8 circuit |
| Find keys | missing Mifare Classic keys, with a PC |
| Capture keys | acts as a card and records a reader's Mifare Classic logins, so that a PC can work out the reader's key; needs an FM17550 as back reader chip |
| Save | as Flipper Zero files (`.nfc`, `.rfid`, and `.t55` of its own) on the unit's own USB drive |
| Update | copy one file onto the drive and press OK; the unit returns to the old version if the new one does not start |
| Recover | a USB drive in the bootloader, also when the app is broken |
| Script | every page and function can be reached over USB: `tools/openkey/unit.py` |

The FM17550 is not fitted as sold: `docs/UPGRADES.md`, section 4. Without it these functions say so and the rest works.

## Does it run on my unit?

OpenKey needs an **STM32F401RE** (512 KB flash, 96 KB RAM).

- **X6:** expected to fit; only the X100 has actually run it.
- **X100:** comes with 512 KB of flash and fits. What it lacks against the X6 can be added: `docs/UPGRADES.md`, with photos
  of both boards.

Check the processor before anything else: `AGENTS.md`, "Before touching a unit".

## Installing

1. Open the unit and connect a J-Link or another SWD probe (3.3 V) to the pads P2: `docs/BOOTLOADER.md`, "J-Link". This is
   needed only once.
2. Remove the read protection of the processor. **This erases the original firmware for good, and no copy can be made
   first:** a stock X6 or X100 is read protected.
3. Build with `python build.py`; setting up: `AGENTS.md`.
4. Write the bootloader, `build/bootloader/bootloader.bin`, to `0x08000000` and restart. Then copy
   `build/app/openkey.uf2` onto the USB drive that appears: `docs/BOOTLOADER.md`.
5. The unit asks before it erases the old data.
6. Choose the battery type in the settings: lithium cell (X6) or four AA (X100).

## Only your own cards

Use OpenKey for cards and systems that belong to you or that you have permission to test. Copying or using someone else's access
card can be a crime. Some blanks can be written only once, and wrong data can lock a card for good.

## More

- `AGENTS.md`: where things are, setting up, rules for contributions. For people and AI agents alike.
- `docs/`: design; `docs/spec/`: what is known about the hardware and the cards, and how sure it is.

## Licence

MIT, see `LICENSE`. Exceptions: `third-party/` has its own licences, the Montserrat font (also `app/src/ui/font_big.c`) is under
the SIL Open Font License, `app/assets/OFL.txt`, and two folders are GPL-3.0-or-later: `tools/emulator/`, a test tool, and
`tools/solvers/`, key solvers from the [Proxmark3 project](https://github.com/RfidResearchGroup/proxmark3), with their authors in
its `README.md`. Both are programs of their own and not part of the firmware or the PC scripts.

OpenKey is not connected with the maker of the CopyKEY or with Flipper Devices. Names of products belong to their owners.

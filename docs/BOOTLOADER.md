# OpenKey bootloader

Goes with `SPI_LAYOUT.md`. Updates are files on a drive, a failed one goes back to the previous firmware
by itself, and a recovery drive is the last resort.

## Internal flash

| address | size | content |
|---|---|---|
| `0x08000000` | 32 KB (sectors 0-1) | OpenKey bootloader; the link fails if it gets bigger |
| `0x08008000` | 480 KB (sectors 2-7) | OpenKey app |

The bootloader never erases or writes its own sectors, so no failed update can damage it.

**Units without a J-Link** would need a one-time installer app sent as an update of the original firmware; there is none.
It would have one short moment, while sector 0 is erased, in which a power cut needs a programmer.

## J-Link

The debug port is P2, five pads near the battery end, on the side with the parts. USB socket up, from top to bottom:

| pad | signal | to the probe |
|---|---|---|
| 1st, top | NRST | reset |
| 2nd | SWCLK (PA14) | SWCLK |
| 3rd | SWDIO (PA13) | SWDIO |
| 4th | VDD | reference voltage (VTref) |
| 5th, square, beside "P2" | VSS | ground |

![Debug port P2: X6 left, X100 right](images/debug_port.jpg)

- Power the unit from its batteries or USB, not from the probe.

- The original firmware uses the debug pins PA13 and PA14 for other things, so a probe can attach only
  for about 5 s after a restart.
- A stock X6 or X100 is read protected (RDP level 1): its flash cannot be read, and setting level 0 erases all of it. Only then can
  OpenKey be written, and the original firmware is gone.
- OpenKey never touches PA13. PA14 is also the WiFi module's reset line: it is taken only while WiFi or the
  hardware test uses the module (`WIFI.md`, `TEST.md`). No probe can attach then; at any other time it can.

Removing the protection and writing the bootloader, right after a restart of the unit:

| probe | steps |
|---|---|
| ST-Link, STM32CubeProgrammer | `STM32_Programmer_CLI -c port=swd -rdu` erases the flash and removes the protection; restart; then `STM32_Programmer_CLI -c port=swd -w build/bootloader/bootloader.bin 0x08000000 -v -rst` |
| J-Link, J-Link Commander | `JLink -device STM32F401RE -if SWD -speed 4000 -autoconnect 1`; it notices the protection and asks whether to unlock, which erases the flash; restart; then `loadfile build/bootloader/bootloader.bin 0x08000000`, `r`, `g` |

Writing with the J-Link is confirmed on an unprotected unit; the unlocking and the ST-Link steps follow the programs' manuals.

## App image

Plain, not encrypted. A header at offset `0x200`, after the vector table: magic, header version,
board ID, image length, CRC-32 (its own field taken as 0), version, build time, the ID of the
asset pack it needs. A script fills in length and CRC after linking and writes the `.uf2`. Our own
UF2 family ID, so that a file for another board is refused. The `.uf2` also holds the asset pack
under another family ID; the bootloader skips those blocks.

The app runs only if board, length, CRC and vectors are right, checked at every start.

## Start

1. Return to standby if the watchdog woke a switched-off unit.
2. BACK or OTHER held, or the app asked for it: recovery drive.
3. Update waiting in SPI: check it, save the running app to "previous", install, compare.
4. App valid: start it, with the watchdog running. On trial: count the attempt first.
5. On trial and three attempts used, or app damaged: install "previous".
6. Nothing valid: recovery drive.

Update state: two copies in separate sectors, each with a sequence number and CRC. States: none,
waiting, installing, trial, good, returned. The app sets "good" once it runs. A power cut at any
point must end in the old app, the new app or the recovery drive.

An image that is in place already is not flashed again. A state that cannot be written is tried three times; after that:
"installing" not written leaves the old app running and the update waiting; "trial", its count or "returned" not written
starts the app all the same.

If the SPI flash has no OpenKey layout header, the bootloader neither writes to it nor trusts it:
no slots, only the app and the recovery drive. The app creates the layout, after asking on screen.

## Watchdog

The independent watchdog cannot be stopped once it runs; only a reset ends it. It is frozen while
a debugger halts the CPU.

| where | period at 32 kHz | at the fastest LSI (47 kHz) | fed |
|---|---|---|---|
| every app start, on trial or not | about 8 s | about 5.4 s | by the app |
| recovery drive | about 33 s | about 22 s | once per main loop round, and while waiting for the red button's release |

A switched-off unit is woken once by the watchdog and goes back to standby (step 1). A valid app
that hangs is restarted, and BACK or OTHER held then opens the recovery drive.

## App contract

Every OpenKey app must:

1. Feed the watchdog, always.
2. Mark itself good (state "good") once it runs.
3. Write a new image to the "new" area only after that.
4. Then set state "waiting".
5. Check the battery before asking for an install.

## Recovery drive

A small USB drive generated on the fly. It takes a `.uf2`, writes it straight to
`0x08008000`..`0x0807FFFF` and nowhere else, and restarts when a complete valid app is there. The
drive also holds an info text and the present app as a file. Screen: short text in Keyway colours.
A script can use it too: ask the app for recovery, copy the file, wait for the restart.

## Third-party code

TinyUSB (MIT) for USB. The generated-drive idea and UF2 come from Microsoft's UF2 and Adafruit's
TinyUF2 (both MIT).

## Test plan

- On the PC: state machine and slots against a fake flash that loses power at every single write
  and erase; UF2 parser with damaged, foreign, short and out-of-order files.
- Unit, over J-Link and USB: start, drive on Windows, real flash erase, resets at random moments
  during an install. The emulator is only for what these two cannot show.

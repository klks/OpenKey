# Hardware upgrades: from X100 to X6

The X100 and the X6 use the same PCB. An X100 lacks a few parts, which can be fitted later. None of them
is needed for OpenKey; each adds functions.

| upgrade | adds | needed for OpenKey |
|---|---|---|
| 1. processor | nothing: the X100 comes with 512 KB of flash. Only to replace a broken one | no |
| 2. U8 circuit | the "Frequency" function: measuring an unknown reader | no |
| 3. WiFi/BLE module | WiFi and Bluetooth hardware | no |
| 4. reader chip with card mode (U5) | the hardware for answering a 13.56 MHz reader as a card | no |

Reading, writing and simulating 125 kHz tags needs no U8, and both 13.56 MHz readers are already on the X100.
How sure each hardware fact is: `spec/board.md`, section 10.

In all pairs of photos: X6 on the left, unchanged X100 on the right.

![Both boards, side with the parts](images/boards_parts.jpg)

![Both boards, side with the keys](images/boards_keys.jpg)

## Before you start

- Work with the batteries out and USB unplugged.
- Saved cards and settings of the original firmware are erased when OpenKey is set up. Write down what you need.
- The original processor is read protected, so its firmware cannot be copied. Keep the processor: it is the only way back.
- Take a sharp photo of the board before soldering.

## 1. Processor (U2)

The X100 comes with 512 KB of flash, as OpenKey needs. A new processor is only for a broken one, and must be:

| | needed |
|---|---|
| type | **STM32F401RE**, LQFP64, for example STM32F401RET6 |
| flash, RAM | 512 KB, 96 KB |
| device ID at `0xE0042000`, lower 12 bits | `0x433` |
| flash size in KB at `0x1FFF7A22`, 16 bits | 512 |

- Check both values: the STM32F401RD also answers `0x433`, but has only 384 KB; RB and RC answer `0x423` and have less.
- Pin 1 is at the white dot by the "U2" marking.

After the exchange the processor is empty:

1. Connect a J-Link or another SWD probe (3.3 V) to P2 (`BOOTLOADER.md`, "J-Link") and read the two values above. If another firmware is
   already on it, connect under reset (NRST), because it may take the debug pins away.
2. Write the bootloader to `0x08000000`.
3. Without an app the unit starts as a USB drive. Copy `openkey.uf2` onto it.
4. OpenKey asks before it erases the old data in the SPI flash.
5. Set the battery type, see "Battery" below.

The original firmware is not expected to start on an exchanged processor: it is tied to the ID of the old chip.

## 2. U8 circuit

All of these are empty on the X100 and fitted on the X6.

![U8 and the parts around it, LED8 and R66](images/u8_led8.jpg)

| part | value | marking |
|---|---|---|
| U8 | TI LMV393, dual comparator, SO-8 | `MV393I` |
| D9, D10, D11 | 1N4148W, SOD-123 | `T4` |
| R36, R49 | 1 kOhm | `01B` |
| R37, R42, R50, R51 | 4.7 kOhm | `472` |
| R52 | 10 kOhm | `103` or `01C` |
| R40 | 27 kOhm | `273` |
| R43 | 39 kOhm | `393` |
| R53 | 68 kOhm | `683` |
| R39, R44 | 100 kOhm | `104` or `01D` |
| C52, C53, C54 | about 100 nF | none |
| C56 | 200 pF, measured out of the circuit | none |

![The U8 circuit of an X6](images/u8_x6.jpg)

- The resistor values are read from the parts of an upgraded X100 and, where readable, agree with an X6. The
  capacitors, the diodes and U8 are what works on the upgraded X100; on the X6, U8 has no marking.
- `01B`, `01C`, `01D` are the EIA-96 code for 1 % resistors. Upside down, `01B` looks like `810`.
- **U8:** pin 1 is at the dot by the "U8" marking. Seen with R36 and R49 to the right of U8, that is the bottom left
  pin; pin 4 (ground) is at the bottom right. Check with a meter before soldering that the pad for pin 4 is
  connected to the USB socket's shell.
- **Diodes:** the stripe goes to the bar of the symbol on the board. For D11 that is the end away from U8.
- Take the low-voltage type LMV393 (2.7 to 5.5 V). U8's supply voltage has not been measured, and an ordinary LM393
  has not been tried.

Check, with pull-ups on at PC8 and PA10:

| own field | PC8 | PA10 |
|---|---|---|
| off | low | low |
| 125 kHz on | steady high | toggles with the carrier |

If both pins also behave like this on your board, the circuit works.

## 3. WiFi/BLE module

An unchanged X100 has none, and the parts around it are missing too.

![Place of the module](images/wifi.jpg)

| point | value |
|---|---|
| type | Ai-Thinker Ai-WB2-12S (Bouffalo BL602), the kind the X6 uses |
| serial port | PB6 to the module, PB7 from it, 115200 baud, 8N1 |
| reset | PA14, low for 10 ms; the same line as the debug clock |
| place | on the pads the board already has for it |
| parts around it, empty on an X100 | U10 (marked `LGE2` like U1 and U3), C66 (470 uF, 10 V), C69, R58 (`472`), R55 and R56 (probably `331`), R60 (probably `103`) |

- An ESP8266 module does not replace it: the commands differ (`AT+W...`, not `AT+CW...`).
- Do not update the module's own firmware with `AT+OTA`: if that fails, it can only be repaired through its
  own pins.
- A module that does not connect is not necessarily broken: check the network first. A network with WPA3 only was
  refused in a test.

## 4. Reader chip with card mode (U5)

An FM17580 only reads cards: it cannot answer a reader (`spec/card_mode.md`, section 9). A stock X6 can, so it has another chip in U5.
**Tried on one X100:** an FM17550 answering version `88` in U5 reads cards and answers a reader as a card (`spec/card_mode.md`, section 9). U5 serves the back antenna; U7 stays as it is.

Chips with card mode and the same pins, QFN32, 5x5 mm, by their data sheets:

| chip | order code | supply |
|---|---|---|
| Si512 | Si512 | 4 V at most |
| PN512 | PN5120A0HN**1**; without the 1 it has 40 pins and does not fit | 3.6 V at most |

The maker's card program also uses register `0F` to reach extended registers, which only Fudan chips have. So it was written for a Fudan chip,
most likely an **FM17550 of the first kind**:

| Fudan document | card mode | pins 1, 3, 9, 32 wired as on this board |
|---|---|---|
| FM17550, manual 1.0 of 2014-02 and product description 1.1 of 2014-07 | **yes**, ISO 14443-A and FeliCa | yes |
| FM17522, product description 1.1 of 2014-07 | not listed, reader only | yes |
| FM17522E, FM17520, short data sheets | not listed, reader only | yes; FM17520 needs only 3 and 9 |
| FM17550, short data sheet 1.3 in English | not listed | yes |
| FM17550, manual 1.0 of 2020-10 | not listed, reader only; version number `A1` like the FM17580 | 1 and 32; 3 and 9 unused |
| FM17580, manual 0.8 | not listed; tried: does not work | unused |

**FeliCa** (`READ.md`) also needs an FM17550 answering `88` in U5: the FM17580 has no FeliCa framing. OpenKey sends FeliCa only to
such a chip; with an FM17580 nothing changes. Its first values of the modulation read a Lite-S and a Standard card; `felica tune` tries others.

**So an FM17550 is a risk to buy:** the same name stands for a chip with card mode and, by the later manual, for one that looks like the FM17580.
The FM17550E is said to lack the NFC part. OpenKey uses card mode by Fudan's register `0F` (`SIMULATE.md`), so it finds it on an FM17550
but not on an Si512 or PN512; `readers` says `card mode yes` or `no`.

**Never fit a CLRC663** (data sheet 5.4). It has the same QFN32 outline but other pins: 3.3 V of the board would reach pin 9, the output of its internal
analog supply, which a supply voltage may damage, and pin 12, a receiver input. Its registers differ too, and its data sheet lists no card mode.

**A PN532 does not fit either** (order code PN5321A3HN, data sheet 3.6), easily mistaken for the PN512 (PN5120A0HN1). It has card mode, but 40 pins, another
pin order, and a processor of its own that takes commands instead of register accesses.

Pins that are unused on the FM17580 but not on these. An X100 board has them all wired already, checked by measurement:

| U5 pin | FM17580 | Si512, PN512 | on the board |
|---|---|---|---|
| 1 | unused | low: SPI | GND |
| 3 | unused | digital supply | 3.3 V |
| 9 | unused | supply of pins 7 and 8 | 3.3 V |
| 32 | unused | high: SPI | 3.3 V |
| 12 | transmitter supply, up to 5.5 V | transmitter supply | 3.3 V |

Pin 1 is at the dot, lower left with the USB socket up; counted counter-clockwise. The chip has a ground pad underneath: hot air is needed.

## Battery

**None of these upgrades changes the battery.** An upgraded X100 still runs on four AA cells: leave Settings >
Battery on "4x AA (X100)". OpenKey cannot tell the battery type from the fitted parts. With the limits of a
lithium cell the AA cells would be reported empty far too late.

Do not connect a lithium cell in place of the AA cells. The X6 has other parts there: U11, R65 and C60
(probably the charger), a chip on U13 instead of U12, and no D3.

![Battery circuit](images/battery.jpg)

## Not needed

| part | state |
|---|---|
| U14 (SO-8), two free holes of the pin row next to it | empty on the X6 too |
| LED8, R66 | fitted on the X6, can be added; no known program uses a second LED, probably the charging light |
| USB2 | a second, mini USB socket on the X6 |

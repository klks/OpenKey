# X6 and X100 board specification

Written by the reference session. Hardware facts only.

How sure a fact is:

| mark | meaning |
|---|---|
| **D** | datasheet or STM32F401 reference manual, from memory: look the number up before relying on it |
| **U** | measured or observed on a real unit |
| **W** | the reference firmware uses it this way and the function works on a real unit; the net itself was never probed |
| **V** | only seen in the reference firmware |
| **?** | uncertain; the text says why |

All unit results come from **one** unit: an X100 board with four AA batteries (reported). It has
an ST7789 panel. Its MCU was replaced by a blank part, so nothing here says how the MCU of a shop-bought
unit is protected. The parts around U8 that an X100 lacks are also fitted on it, see section 10.

MCU: STM32F401xE, LQFP64, 512 KB flash, 96 KB RAM. Device ID register `0x10016433` (U).

## 1. Pins

PP = push-pull, OD = open drain, PU / PD = internal pull-up / pull-down.

### Port A

| pin | function | direction, type | idle | active | sure |
|---|---|---|---|---|---|
| PA0 | red power button; also the MCU's WKUP pin | in, PD | low | high = pressed | W |
| PA1 | backlight | out PP, or AF2 TIM5_CH2 | low | high = lit | W |
| PA2 | chip select, card reader 2 (SPI2) | out PP | high | low | W |
| PA3 | reset / power-down, card reader 2 | out PP | high | low = powered down | W |
| PA4 | unknown, see below | out PP | high | ? | ? |
| PA5 | SPI1 SCK | AF5 PP | | | W |
| PA6 | SPI1 MISO | AF5, no pull | | | W |
| PA7 | SPI1 MOSI | AF5 PP | | | W |
| PA8 | 13.56 MHz receive signal, edge capture (one non-ISO card type) | AF1 TIM1_CH1, PU | | | V |
| PA9 | USB cable present | in, PD | low | high = VBUS there | W |
| PA10 | 125 kHz receive signal, edge capture | AF1 TIM1_CH3, PU | | | W |
| PA11, PA12 | USB D-, D+ | AF10 | | | W |
| PA13 | SWDIO, see 1.2 | debug | | | |
| PA14 | SWCLK **and** reset of the WiFi/BLE module, see 1.2 | debug, or out OD + PU | high | low = module in reset | W |
| PA15 | 125 kHz antenna tuning switch | out PP | low | see port C | W |

**PA4:** the reference firmware raises it at start and on every key press, and lowers it when the screen goes dark. The
panel shows text with PA4 held low (U), so the panel does not need it. The unit also starts on
battery although PA4 stays low for the first seconds (U, inferred from a normal start), so it is
probably not a power latch. Drive it high while running, as the reference firmware does, until someone probes it.

### Port B

| pin | function | direction, type | idle | active | sure |
|---|---|---|---|---|---|
| PB0 | panel D/C | out PP | any | low = command, high = data | W |
| PB1 | chip select, SPI flash | out PP | high | low | W |
| PB2 | reset / power-down, card reader 1 (BOOT1 pin) | out PP | high | low = powered down | W |
| PB3 | 125 kHz transmit gate / modulation | out PP | low | | W |
| PB4 | 125 kHz path, driven to a fixed level through TIM3_CH1 | AF2, PU | | | V |
| PB5 | 125 kHz demodulated data | in, no pull | | | W |
| PB6, PB7 | USART1 TX, RX to the WiFi/BLE module, 115200 8N1 | AF7, PU | high | | W |
| PB8 | 125 kHz carrier | out PP, or AF2 TIM4_CH3 | low | PWM, 50 % | W |
| PB9 | panel supply | out PP | low | high = on | W |
| PB10 | chip select, card reader 1 (SPI2) | out PP | high | low | W |
| PB11 | not used by the reference firmware | | | | V |
| PB12 | status LED | out PP | low | high = on | V |
| PB13, PB14, PB15 | SPI2 SCK, MISO, MOSI | AF5 | | | W |

### Ports C, D, H

| pin | function | direction, type | idle | active | sure |
|---|---|---|---|---|---|
| PC0 | buzzer | out PP | low | square wave | W |
| PC1 | 125 kHz antenna level | analog, ADC1_IN11 | | | W |
| PC2 | battery | analog, ADC1_IN12 | | | W |
| PC3, PC13, PC14, PC15 | keypad lines, see 5 | out OD + PU | released | low | W |
| PC4 | chip select, panel | out PP | high | low | W |
| PC5 | panel reset | out PP | high | low = reset | W |
| PC6 | unknown; the reference firmware sets it low and never uses it | out PP | low | | V |
| PC7 | not used by the reference firmware | | | | V |
| PC8 | from U8: high while a 125 kHz field is there, see section 10; no known program reads it | in, needs the pull-up | | | U |
| PC9 | 13.56 MHz modulation output, for imitating one non-ISO card type | AF2 TIM3_CH4, PU | | | V |
| PC10, PC11, PC12, PD2 | 125 kHz antenna tuning switches, together with PA15 | out PP | low | | W |
| PH0, PH1 | 8 MHz crystal | | | | W |

PA10 also comes from U8. That both pins run to this SO-8 part is an observation on a board; how
it was traced is not recorded. The photos and the levels in section 10 agree with it.
The antenna tuning table belongs to the 125 kHz specification. All five switch pins low and PB8 low
is the state with no field.

### 1.1 What must be set early

| what | why, and what happens otherwise | sure |
|---|---|---|
| Check for a watchdog wake-up (section 2) before anything lights up | a switched-off unit turns itself on again after the watchdog period, section 2 | D |
| PB1 **and** PC4 high before the first SPI1 clock | both devices listen on one bus; flash traffic would reach the panel and the other way round | D |
| PB10 **and** PA2 high before the first SPI2 clock | same, for the two readers | D |
| PB9 high before the panel reset | without its supply the panel stays dark; no error is visible to the MCU | V |
| PA1 low until the first picture is in the panel | otherwise the lit panel shows its random memory | D |
| PC0 low | a constant high puts DC on the buzzer | ? |
| PC13, PC14, PC15 as plain GPIO | the 32 kHz oscillator must stay off, they are keypad lines. These pins may only sink 3 mA and switch slowly | D |

The reference firmware waits some tens of ms after setting the pins before it talks to anything (V). The required time
is not known.

### 1.2 PA13 and PA14

After reset both are debug pins: PA13 with PU, PA14 with PD (D).

| | PA13 (SWDIO) | PA14 (SWCLK) |
|---|---|---|
| on the board | net unknown; the reference firmware's first stage drives it low, its app never touches it (V) | reset of the WiFi/BLE module, active low (W) |
| lost if never touched | nothing known | control over the module. Whether it then runs or stays in reset depends on an external pull that nobody measured against the MCU's internal PD (?) |
| with a debugger attached | nothing known | SWCLK edges reset the module |

- Both are on the debug port P2, five pads near the battery end: NRST, SWCLK, SWDIO, VDD, VSS from top to bottom with the USB socket up (U: the
  J-Link was connected this way). Photo: `../BOOTLOADER.md`.
- Module reset: 10 ms low, then high; the module is ready when it sends text by itself, the reference firmware allows 3 s (V).
- The panel does not need PA14: it starts and shows text while PA14 is left alone (U).
- A stock X6 or X100 has read protection level 1 (U, reported). Level 1 blocks the flash for a debugger; going back to level 0 erases it (D).
- The reference firmware has no read protection, no option byte change and no debug lock. It only takes the two pins
  away, so a debugger attaches before that moment, or with a connect under reset (NRST is free, D).
- Setting both pins back to AF0 after they were used as GPIO is possible (D).

## 2. Power

**No power latch was found.** "Off" is STM32 Standby. The red button on PA0 wakes the MCU through WKUP.

Switching off (W, register facts D):

| condition | detail |
|---|---|
| Panel off | backlight off, sleep command, PB9 low |
| Readers off | field off, PB2 and PA3 low |
| 125 kHz off | PB8 low, PB3 low |
| SPI flash | command `B9` (deep power-down) |
| PA0 released, plus about 200 ms for bounce | WKUP reacts to a rising edge, and a button still held wakes the MCU at once |
| Standby | PWR clock on; `PWR_CSR` EWUP = bit 8; `PWR_CR` CWUF = bit 2, CSBF = bit 3, PDDS = bit 1; SLEEPDEEP; WFI |

- In Standby all pins float except NRST and WKUP (D). Whether PB2, PA3 and PB9 have external pulls
  that keep those parts off is unknown (?). Off-current was never measured.
- Wake-up is a full reset, RAM is lost (D). Only PA0 and NRST are known to wake it. Whether plugging
  in USB does was not tested (?).
- Debugging ends in Standby unless DBG_STANDBY is set (D).

**Watchdog and Standby.** Once started, the IWDG keeps counting in Standby and its reset wakes the
MCU. After that reset it is stopped (D). With the reference firmware's 32.8 s period the unit would therefore restart about
33 s after every switch-off (D, calculated; no recorded test of the uncorrected case).

| at start | then |
|---|---|
| `RCC_CSR` IWDGRSTF (bit 29) **and** `PWR_CSR` SBF (bit 1) set | the unit was off: clear the reset flags (RMVF, bit 24), set EWUP, clear CWUF and CSBF, go back to Standby. It stays off, since the watchdog is no longer running |
| anything else | clear SBF. Left set, it would make a later watchdog reset look like "was off" |

Result on the unit with this check in place: off on battery for 60 s, stays off, one press starts it (U).

IWDG longest period: prescaler 256, reload `0xFFF`, 32.8 s at 32 kHz (measured: 32.8 s, U). The LSI
can be anywhere from 17 to 47 kHz (D), so count on 22 s. After writing prescaler and reload, wait
until PVU and RVU in `IWDG_SR` are 0, or the first period may be the short default (D).

PA9 high means USB power is there (W).

## 3. Panel

240 x 320, 16-bit colour, on SPI1: CS PC4, D/C PB0, reset PC5, supply PB9.

| item | value | sure |
|---|---|---|
| SPI | mode 0, MSB first, 8 bit | W |
| write clock | 42 MHz (84 / 2) proven on the ST7789 | U |
| read clock | 2.625 MHz (84 / 32) proven on the ST7789; faster not tried | U |
| ILI9341 clock | its datasheet allows about 10 MHz for writes; the reference firmware uses 42 MHz there too. Never tried on a unit | ? |

### Which controller

| ID from command `04` | controller |
|---|---|
| `42 A9 00` | ST7789 (U: the unit answers this) |
| anything else | the reference firmware assumes ILI9341 (V; no such unit was seen) |

Read: command `04` with D/C low. **CS must go high**, then D/C high, CS low, one dummy byte, three ID
bytes. With CS held low all the way the ST7789 answers `C2 A9 00` instead of `42 A9 00` (U). Lower the clock at least 1 ms before, as the reference firmware does (V).

### Reset and start

| step | time | sure |
|---|---|---|
| PB9 high, PC5 high | 1 to 10 ms | W |
| PC5 low | 10 ms | W |
| PC5 high, then wait | 120 ms | W |
| read the ID | | W |
| `11` (sleep out), wait 120 ms, the registers below, `29` (display on) | | U on the ST7789, D on the ILI9341 |

### Registers

A reset loads every register with its default, or with what the panel maker stored in the controller (D). Only
those that the defaults leave wrong for this board are sent:

| cmd | default (D) | ST7789 | ILI9341 | meaning (D) |
|---|---|---|---|---|
| 3A | 18 bits per pixel | 55 | 55 | 16 bits per pixel |
| 36 | 00 | 00 | 08 | memory order: no mirroring; ST7789 RGB, ILI9341 BGR |
| B6 | 0A 82 | not sent | 0A A2 | ILI9341 display function: SS = 1, columns driven from S720 to S1; without it the picture is mirrored (V) |

Voltages, frame rate, porch and gamma stay as the reset loads them. On the ST7789 the picture is as good as with a full
register list, compared by eye on a grey scale (U). The ILI9341 was never tried;
its VCOM default (`C5` 31 3C) differs from the reference firmware's (20 28), so look at contrast and flicker first (?).

Sources: ST7789V datasheet 1.3 and ILI9341 datasheet 1.11, register descriptions, "Default".

### Drawing

| item | value | sure |
|---|---|---|
| columns | `2A`, first and last column, 16 bit each, high byte first, both inclusive | W |
| rows | `2B`, the same | W |
| pixels | `2C`, then RGB565, high byte first | W |
| origin | no offset; 0,0 to 239,319 is the whole panel, a 1-pixel border shows on all four edges | U |
| colours | correct with the values above on the ST7789 | U |
| inversion | neither `20` nor `21` is sent | W |
| full screen | 153,600 bytes: 29 ms at 42 MHz at best; 43 ms measured with byte polling | U |
| read back | `2E` at the read clock: one dummy byte, then one garbage pixel, then 3 bytes per pixel (R, G, B, upper 6 bits used). The garbage pixel comes with every `2E` | U, ST7789 |
| sleep | backlight off, `10` | W |

### Backlight

PA1 as TIM5_CH2 (AF2), PWM mode 1, active high, 100 kHz: timer clock 84 MHz, reload 839, compare 0
to 840 (W). The reference firmware has 10 equal steps and uses the lowest for the dimmed screen (V). A constant high also
works, at full brightness (U).

## 4. SPI flash

| item | value | sure |
|---|---|---|
| size | 8 MB, 256-byte pages, 4 KB sectors | U |
| chip | **not always the same.** The unit answered ID `EF 40 17` (Winbond W25Q64); programmer dumps of an X100 and of an X6 are labelled EN25QH64, whose ID is `1C 70 17` (D) | U / ? |
| bus | SPI1, shared with the panel; CS PB1 | W |
| mode | mode 0, MSB first | W |
| clock | 42 MHz with the plain read `03`: files and samples of large reads equalled the reference | U |

Accept both IDs, or go by the third byte (`17` = 8 MB). Which chip other units carry is unknown.

| command | use | notes | sure |
|---|---|---|---|
| `AB` | wake up | send first at every start: the chip stays in deep power-down across an MCU reset. Then wait at least 3 µs (Winbond, D; look up the other chip) | W |
| `9F` | ID | 3 bytes | U |
| `03` | read | 24-bit address, high byte first; any length | U |
| `06` | write enable | before every program and erase, on its own CS pulse | W |
| `02` | program | at most 256 bytes; wraps around inside the page | U |
| `20` | erase 4 KB | | U |
| `05` | status | bit 0 = busy | W |
| `B9` | deep power-down | before switching off | W |

- Program and erase times: take the maximum from the datasheet of the slower chip. Typical maxima
  are 3 ms a page and 400 ms a sector (D, W25Q64). The reference firmware's limit is several seconds (V). Not measured.
- A missing chip reads `FF`, which looks like "busy" for ever: limit every wait (D).
- WP and HOLD wiring is unknown, so quad mode is not known to work (?). The reference firmware never writes the status
  register, so protection bits are as delivered (V).
- Bus sharing: only one of PB1 and PC4 low at a time. A flash read cannot be interrupted by a panel
  transfer. After slow panel reads, set the clock back.

## 5. Keypad

13 keys on four lines (PC3, PC13, PC14, PC15), plus the red button on PA0. Every pair of lines carries two
keys, one per direction. That works only with a diode at each key; the diodes are inferred (?).

To read: all lines OD with PU. Pull one line low, release the others, wait, read the others.

| pulled low | PC3 reads low | PC13 reads low | PC14 reads low | PC15 reads low |
|---|---|---|---|---|
| none | | **RIGHT** | | |
| PC13 | **DETECT** | | **C** | **READ** |
| PC14 | **SIMULATE** | **UP** | | **WRITE** |
| PC15 | **OTHER** | **OK** | **DOWN** | |
| PC3 | | **LEFT** | **BACK** | **EDIT** |

Sure: W. C, DETECT and OTHER were first assigned wrongly and corrected on a unit (U).

- RIGHT connects PC13 straight to ground. Check it first, with all lines released: while it is held,
  PC13 is low in every other step too.
- Settling: 100 µs after every change, also after releasing all lines (W). With no wait, a line that
  is still rising reads as a pressed key: this happened on a unit (U).
- Bounce: the reference firmware reads again after 10 ms and wants the same result, for keys and for PA0 (W).
- Before trusting a key at power-on, see its line read **high** with nothing pulled low, then low
  with its partner pulled low, several times over. A stuck line otherwise looks like a key (U).
- The reference firmware only reports one key at a time. Two keys at once were not tested (?).

## 6. Clocks

| item | value | sure |
|---|---|---|
| crystal | 8 MHz on PH0/PH1 | W |
| 32 kHz crystal | none; its pins are keypad lines | W |
| card readers | their own 27.12 MHz crystals | D |

| setting | value | sure |
|---|---|---|
| PLL | M 8, N 336, P 4, Q 7, source HSE: 84 MHz system, 48 MHz USB | U |
| `RCC_PLLCFGR` | `0x07415408` | U |
| AHB / APB1 / APB2 | /1, /2, /1: 84, 42, 84 MHz; all timers run at 84 MHz | U |
| flash | 2 wait states, prefetch, both caches: `FLASH_ACR` `0x702` | U |
| `PWR_CR` VOS | the reference firmware writes `11`; scale 2 (`10`) is the highest the F401 defines | V, D |

Limit the wait for the crystal. USB cannot work without it (D).

## 7. Buzzer

PC0, no timer output on that pin (D), so the square wave is made in software or by a timer interrupt.
The reference firmware uses 2300 Hz and 2700 Hz, both clearly audible (W). Leave the pin low afterwards. Loudness over
frequency was not measured.

## 8. Battery

| item | value | sure |
|---|---|---|
| input | PC2, ADC1 channel 12, 12 bit | W |
| divider | 2 : 1 | ?, inferred from the reference firmware's formula; not checked with a meter |
| sampling | longest sample time (480 cycles), ADC clock 21 MHz; throw the first value away, average five taken 1 ms apart | W |
| The reference firmware's formula | mV = value x 1610 / 1000 | V |
| better | measure VREFINT (channel 17, about 1.21 V) as well and use the real supply: mV = value x VDDA x 2 / 4095 | D |
| cell | X6: one lithium cell; X100: four AA in series | X6 ?, inferred from the levels; X100: reported |

Measured with USB plugged in (U): VREFINT value 1482, so VDDA 3343 mV; PC2 at 2320 mV; the reference firmware shows
4578 mV, the better formula gives 4640. This unit has four AA batteries, so that can be the pack (1.16 V a
cell) or the USB supply: **what the pin shows with USB plugged in is not known.** Judge the level only
while PA9 is low, as both of the maker's programs do (V).

Levels for the lithium cell (V); the X100 levels are in section 10:

| level | above, mV |
|---|---|
| 5 | 3820 |
| 4 | 3640 |
| 3 | 3510 |
| 2 | 3420 |
| 1 | 3370 |
| 0, switch off | 3370 or less |

About 30 mV of hysteresis between levels avoids flicker (V). No pin for charge state was found (V).

## 9. Not known, cheap to find out

| question | how |
|---|---|
| PA4, PA13, PC6 | follow the nets with a meter, or change the level and watch current and panel |
| Does the WiFi module always run when PA14 is left to the debugger | it answered on one unit without PA14 being touched (U); try with a probe connected |
| Do panel, readers and module stay off in Standby | battery current while off |
| Which flash chip is fitted | read the ID or the marking |
| Divider ratio | meter on the cell against PC2, USB unplugged |
| Does USB wake a unit that is off | plug it in |
| ILI9341 start-up and clock | needs a unit with that panel |
| PC2 with USB plugged in | read PC2 with and without USB, same batteries, then with the batteries out |
| PC8 and PA10 without U8 | read both with pull-up on a board where U8 was never fitted |
| PC8 with a foreign reader | hold the unit to a 125 kHz and to a 13.56 MHz reader, own fields off |
| U5 and U7 of a stock X6 | version register `37` of both; the markings are ground off |

## 10. X100

Reported: **the X100 and the X6 are the same PCB, the X6 has a few more components fitted.** The
batteries differ too: four AA in the X100. Fitted parts and battery type are independent of each other;
neither says anything about the other.

"V" in this section means: seen in the maker's X100 program, compared with the maker's X6 program.

### Pins

No contradiction to "same PCB" was found (V). Both programs give all pins the same direction, type and idle
level, and use the same timers, SPI, USART and ADC settings. Both set up the ST7789 the same way,
the keypad is wired the same, the power button and Standby work the same way.

Differences in use, not in wiring:

| pin | X100 program | X6 program | sure |
|---|---|---|---|
| PA10 | set up as TIM1_CH3, but the capture is never started | measures the frequency of a 125 kHz field | V |
| PC1 | analog, never read | antenna level | V |
| PC8 | input, never read | the same | V |
| PB4 | low or modulating, never held high | also held high while it listens to a foreign field | V |
| panel ID | not read, ST7789 assumed | read, ST7789 or ILI9341 | V |

### Parts

Photos of both boards: `../UPGRADES.md`.

| part | X100 | X6 | source | sure |
|---|---|---|---|---|
| U8 (SO-8) with R36, R37, R39, R40, R42 to R44, R49 to R53, C52 to C54, C56, D9 to D11 | empty | fitted | photos of one board each | U |
| LED8, R66 | empty; fitted on the unit described here | fitted | photos of both boards side by side; the unit: reported | U |
| U14 (SO-8) | empty | empty | the same | U |
| U11 (5 pins), R65, C60 | empty | fitted; probably the charger of the lithium cell with its current resistor (?) | the same | U / ? |
| U12, U13 (SO-8, footprints overlap) | chip on U12 | chip on U13 | the same | U |
| D3 | fitted | empty | the same | U |
| U10, C66, C69, R55, R56, R58, R60 | empty | fitted; around the WiFi module, U10 marked like U1 and U3 | the same | U |
| USB2, a mini USB socket | empty | fitted; the six pads below it are empty on both | the same | U |
| U5, U7, the reader chips | fitted | fitted; markings ground off, parts around them look alike | the same | U |
| U5 pins 1, 3, 9, 32, unused by an FM17580 | 1 to GND; 3, 9 and 32 to 3.3 V, as a PN512 needs them for SPI | not measured | meter | U |
| U5 pin 12, transmitter supply | 3.3 V | not measured | meter | U |
| MCU | 512 KB flash, so an F401xE with 96 KB RAM | more than 256 KB: the program does not fit otherwise | X100: reported, RAM by D; X6: V | U; X6 ? |
| card reader 2 | the program drives both readers | both | V; two FM17580 answered on the unit | V, U |
| WiFi/BLE module | the program drives one, with other commands than the X6 | fitted | V; the unit has one of the X6 type that answers | ?, see below |
| SPI flash | EN25QH64 | EN25QH64 | labels of chip dumps | ? |
| charger | no pin for it in the program | no pin for it either | V | ? |

- **MCU:** the X100 comes with 512 KB of flash (reported). The maker's X100 program fits 256 KB and 64 KB RAM (V), which says
  nothing about the chip. Device ID `0x423` is the F401xB/xC, `0x433` the xD/xE; the flash size in KB is the half-word at
  `0x1FFF7A22` (D). So the MCU does not tell the two models apart.
- **WiFi module:** the X100 program uses the Espressif commands (`AT+CWMODE`, `AT+CWJAP`, `AT+CIPSEND`), the
  X6 program another set (`AT+W...`). So the maker planned another module for the X100, if any. The X100 menu
  has no WiFi page (V). The module of the
  unit described here was added later, so expect none on an unchanged X100. Its second reader was there from the start.
- **Same board:** both carry `P63_11_210323` (U). So whatever lets a stock X6 act as an ISO 14443-A card (`abilities.md`, section 3) works with the traces of this
  board; the difference is in the chip or in the program.
- **U14:** empty on both. Its pins 4 and 5 run over wide traces to holes 6 and 5 of the 6-hole row, the two holes that are
  empty on both (photo). Wide traces suggest supply or battery current; a lithium charger with 4 = supply
  and 5 = battery (TP4056 type) would fit. That is a guess, no program and no marking supports it.
- **LED8 with R66:** both ends run to vias between R39 and D10 and go on in another layer (photo). Neither
  program has an output for a second LED; the only one is PB12. Purpose unknown (?), perhaps the charging light of U11.

### The U8 circuit

What the photos show: the notch is on the left, pin 1 at the bottom left. Pin 1 goes through R49 and pin 7
through R36 to two vias near the MCU edge that carries PB12 to PA13. Pin 4 is ground, measured (U).

U8 on the unit is a TI LMV393, a **dual comparator** with open-collector outputs (marking `MV393I`; U). On an X6 the
part has no marking (photo). All part values: `../UPGRADES.md`.

- Pins 1 and 7 are the two outputs (D), each through 1 kOhm. They are PC8 and PA10; which is which is not known.
- The outputs only pull low (D), and no pull-up to the supply was found in the photos (?): PA10 and PC8 need the MCU's
  pull-up.
- With the unit's own field on, PA10 follows the carrier period by period (`lf_125k.md`, section 6). So this
  channel is not a slow "field present" signal.
- U8 has no other outputs: PB5 and PA8 do not come from it.
- Purpose: most likely the frequency measurement of a foreign reader (reported; it fits that the maker's X100 program
  lacks this function).

Measured on the unit, MCU pull-ups on at both pins (U):

| own field | PC8 | PA10 |
|---|---|---|
| off | low | low |
| 125 kHz on | **high all the time** (350 of 350 samples) | toggles, high in 53 % of the samples |
| 13.56 MHz on, reader 1, back | low (3367 samples) | low |
| 13.56 MHz on, reader 2, front | low (888 samples) | low |

So PC8 says "a 125 kHz field is there" and PA10 carries its frequency. Neither reacts to 13.56 MHz from the unit's own
readers. PA10 also follows a foreign 125 kHz reader (U, `lf_125k.md`, section 7); PC8 has not been looked at then.

| 125 kHz function | input | needs U8 |
|---|---|---|
| read a tag, all formats | PB5 | no: the X100 program does it (V) |
| write a blank and check it | PB5 | no (V) |
| imitate a tag | none, output on PB4 | no (V) |
| measure the frequency of a foreign field | PA10, PC1 for the strength | yes for PA10; PC1 unknown |
| show a foreign reader's field strength and its gaps | PC1, PB5 | unknown; the X100 program does not have it |

The maker's X100 program has neither of the last two functions: no menu entry, no capture on PA10, no use of
PC1 (V). That fits an X100 without U8. Whether PC1 comes from the U8 circuit is not known.

### Noticing a missing part at run time

| part | test | missing if | sure |
|---|---|---|---|
| U8 | own field off; PC8 and PA10 as inputs with pull-up, 1 ms, read several times over 20 ms | both high all the time | low with U8 fitted: U; high without: ? |
| U8, second test | own carrier on at 125 kHz, count edges on PA10 for 10 ms | none; about 1250 with U8 | works on the unit, U; without: ? |
| card reader 1, 2 | reset the chip, wait 2 ms, read version register `37` | `00` or `FF`; the FM17580 gives `A1` | U for `A1` |
| WiFi/BLE module | PB7 with pull-up, reset by PA14, listen at 115200 for 3 s, then send `AT` | nothing received | V |
| SPI flash | ID command `9F` | `00 00 00` or `FF FF FF` | D |
| panel | ID command, section 3 | all bytes equal; section 3 lists the known answers | ? |
| charger | no test known | | |

- **U8:** any low level or any edge on either pin means fitted. Only "both high" means missing. The first test
  sends nothing and drives nothing. With a reader's field nearby the pins may toggle, which also means fitted.
  Afterwards set the pins as before. A pin that is low for another reason would hide a missing U8.
- A missing part should only switch off its own function. None of these tests tells the battery type.

### Battery of the X100

Input, divider, sampling and formula are those of section 8 (V). Full scale is 2 x VDDA, about 6.6 V. Four
fresh alkaline cells come close to that.

| level | above, mV | with hysteresis, mV |
|---|---|---|
| 5 | 5200 | above 5300 |
| 4 | 4800 | 4901 to 5199 |
| 3 | 4400 | 4501 to 4799 |
| 2 | 4000 | 4101 to 4399 |
| 1 | 3700 | 3701 to 3999 |
| 0, switch off | 3700 or less | below 3700 |

All V. The second column is for the check while running, every 8 s; a value between two ranges keeps the old
level. The levels suit four NiMH cells (0.93 to 1.3 V each); with alkaline cells the top level is left early
(D, estimate). With USB plugged in the program still measures, but shows the USB sign and does not switch
off (V).

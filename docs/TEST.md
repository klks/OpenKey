# Hardware test

Settings > Hardware test, page `test`. Shows whether the parts of the unit work, also after a repair or an upgrade
(`UPGRADES.md`). It never writes to a card, and leaves files and settings alone.

## Page `test`

"Test all" on top, then one row for each test with its last result. OK runs it. "Test all" runs those of the first table in order, then
offers those of the second one by one. Results are kept until the unit is switched off. "Test all" ends with one sound, a single test with its own; "Not found" is silent.

Results: **OK**, **Failed** with a reason, **Not found** for parts that may be missing (no error), **-** not run yet. "OK" for
the tests with a person is their answer.

### By itself

| test | does | OK when |
|---|---|---|
| Processor | device ID, flash size, CRC of the app in flash | `0x433`, 512 KB, CRC right |
| SPI flash | ID, reads the layout, writes, reads and erases the last sector of the reserved area | ID known, all bytes equal; without a drive layout nothing is written and there is no result |
| Reader back, Reader front | version register, then the FIFO written and read back | version known (`A1`, or `88` of an FM17550) and FIFO equal |
| LF carrier | U8 found: 63 periods of the own carrier counted at PA10, at 125 and 175 kHz | 672 and 480 timer ticks a period, 2 more or less |
| U8 circuit | PC8 and PA10 with the 125 kHz field off, on and off again, pull-ups on | the table in `UPGRADES.md` |
| WiFi module | `AT` at 115200 on PB6 and PB7, 3 s at most | `OK` comes back; other bytes only: "Failed, no OK" |
| Battery | voltage, the chosen battery type, the supply from the internal reference | 3.0 to 3.6 V supply; on battery not "Low" |
| USB | power and connection | only shows them |

- Without U8 the processor cannot see its carrier: "LF carrier" then says "Not found" and points to the tag test. A missing U8
  and a badly soldered one look the same.
- A reader that answers neither: "Not found" for the front one, "Failed" for the back one.
- The WiFi module's reset is PA14, also the debug clock. If the module does not answer, PA14 is held high for the rest of this
  test and given back afterwards; a debug probe loses its connection for that time.

### With a person

| test | page | does |
|---|---|---|
| Keys | `test_keys` | all 13 keys as on the unit; each lights up when pressed. Done when all were seen. The red button is named as not included. BACK counts as a key; held 2 s it leaves |
| Screen | `test_screen` | red, green, blue, white, black, a grey scale, then brightness from 10 to 100 %. OK next, then "Was everything right?" |
| Buzzer | `test_sound` | plays the four sounds, also with the sound turned off, then asks |
| Card, back | `test_card` | "Hold a Mifare card to the back and press READ": detects and selects it 20 times and shows how often it answered |
| Card, front | `test_card` | the same with the front reader |
| Tag, 125 kHz | `test_card` | the same with an EM4100 tag on the back: 5 passes |

- One pass when the test is started, then one for each press of READ.
- 20 of 20 is OK, fewer "Failed: 17 of 20". For the tag 5 of 5.

## Report

`test report` and the last row, "Save report", write `logs/test.txt` on the drive: version, processor, serial number, each test with its
result and its measured values, one line each. Nothing about cards, not even their UID.

## Commands

| command | does |
|---|---|
| `test` | one line for each test: name, result, values |
| `test all` | runs those that need no person |
| `test <name>` | `cpu`, `flash`, `back`, `front`, `carrier`, `u8`, `wifi`, `battery`, `usb`, `keys`, `screen`, `sound`, `card back`, `card front`, `tag` |
| `test report` | writes the file |

`readers` and `lf` are commands of their own, see `READ.md`.

## Tests on the PC

- Every test with a good part, a missing one and a wrong answer; every wait ends in time.
- The flash test touches only its own sector. Power cut in it: nothing else changes.
- Afterwards every pin, field and chip is as before, also when cancelled with BACK.
- Sound off: only `test_sound` is heard.

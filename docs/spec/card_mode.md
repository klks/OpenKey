# Card mode: answering a 13.56 MHz reader

Written by the reference session. How the maker's X6 program answers a reader as an ISO 14443-A card and collects its login attempts
("KeySniff"), and what was tried on the unit with two FM17580. Reader functions are in `reader_hf.md`, pins in `board.md`.

| mark | meaning |
|---|---|
| **M** | seen in the maker's X6 program. The four parts used here are the same in two versions of it, except for addresses |
| **V** | seen in the reference firmware |
| **U** | measured on the unit with two FM17580 |
| **R** | reported for the stock X6, not measured by us |
| **D17580**, **D17550** | Fudan's manual of the FM17580 (0.8), or the long manual of the FM17550 (1.0, February 2014) |
| **P** | public: ISO 14443-3, Proxmark3 |
| **S** | conclusion or arithmetic of this file |
| **?** | uncertain |

Register numbers and values are hexadecimal.

## 1. In short

- The program answers **in software**: it receives each command into the FIFO, compares the first bytes and sends the stored answer. The
  chip's own card command (AutoColl) is never used (M).
- Everything hangs on **bit 2 of register `07`** ("foreign field present"). While it is 0 the program neither looks at the FIFO nor sends
  anything (M). On the unit this bit never became 1 (U).
- The register values are the same in the maker's program and in the reference firmware. The differences are time limits, section 6.
- **The complete function has no recorded run on the unit, neither the maker's nor the reference firmware's.** Tested were the field bit and the receiver.

## 2. Chips, antennas, pins

| what | state during card mode | mark |
|---|---|---|
| reader chip that answers | always **chip 1**: CS PB10, reset PB2, **back antenna** | M, V; side: U |
| chip that reads the real card before | the one used last; if no card answers there, the other one | M, V |
| the chip used for that reading | switched off afterwards: field off, reset line low. If it was chip 1, it is started again for card mode | M, V |
| chip 2 (CS PA2, reset PA3) | not touched. In reset if it was used last, else awake without field | M, V, S |
| field of chip 1 | off: the reset leaves `14` = `80`, the program does not write `14` in card mode | M, V; reset value: U |
| field of chip 2 | off | S |
| PB8, PB3, PB4, PA8, PC8, PC9 | not touched by this function; the state left by the last 125 kHz function stays | M, V |
| their state after switching on | PB8, PB3, PB4 and PC9 low (PB4 and PC9 by TIM3 "force inactive"), PA8 input with pull-up, PC8 input without pull | M, V |
| PB12 (LED) | blinks, section 5 | M, V |
| SPI2 | mode 0, 8 bit, highest bit first, 21 MHz by the clock setting. Both manuals allow 10 Mbit/s only | M, V, S; D17580, D17550 |

PC9 is needed for imitating NSC only.

## 3. From the reset to "waiting for a reader"

### The stored answers

The real card is read first: reset the chip, normal reader setting, field on, 5 ms, another 20 ms, REQA `26`, anticollision, select.
Then the chip is switched off. Stored are 16 bytes, all in the order in which they go on air (M, V):

| bytes | content | example |
|---|---|---|
| 0–3 | UID | `DE AD BE EF` |
| 4 | BCC = XOR of the four UID bytes | `22` |
| 5–9 | unused | |
| 10 | UID length | `04` |
| 11–12 | ATQA as received | `04 00` |
| 13 | SAK | `08` |
| 14–15 | CRC_A of the SAK, calculated by software | `B6 DD` |

- More CRC values (S): SAK `18` → `37 CD`, `20` → `FC 70`, `28` → `B4 FC`, `00` → `FE 51`.
- **Only 4-byte UIDs are useful.** With a 7-byte card the program would send the first 4 UID bytes and the ATQA of a 7-byte card (M, S).

### Registers, in this order

| step | register ← value | meaning on an FM17550 (D17550) | on an FM17580 (D17580) |
|---|---|---|---|
| 1 | PB2 low 1 ms, high, wait 2 ms | hardware reset | the same |
| 2 | `01` ← `0F` | soft reset; no wait after it | the same |
| 3 | `12` ← `00` | send: 106 kbit/s, no CRC | the same |
| 4 | `13` ← `00` | receive: 106 kbit/s, no CRC | the same |
| 5 | `0F` ← `59`, `0F` ← `C2` | extended register `19` ← `02`; the address is not in the manual | not in the manual either |
| 6 | `0F` ← `99`, read `0F`; repeat until bit 1 is 1, at most 65,535 times | the same address, "ready"? (?) | never ready (U); the limit ends it, about 0.2 s (S) |
| 7 | `18` ← `85` | receiver thresholds: level 8, collision 5 | the same |
| 8 | `19` ← `61` | demodulator | the same |
| 9 | `1C` ← `92` | Miller decoder for card mode: sensitivity 4, time constant 2; not halted; answer delay 2 | only the delay (bits 1–0), the rest reserved |
| 10 | `23` ← `2F` | strength of the load modulation while the own field is off: idle 2, modulated F | the same text |
| 11 | `25` ← `87` | bit 7: **the receiver takes its clock from the foreign field**; bits 6–0: phase of the answer, 7 clocks. Reset value | reserved, reset value the same |
| 12 | `26` ← `59` | gain 5 (38 dB), field detector level 9 (about 0.24 Vpp at RX) | gain 5; bits 3–0 reserved |
| 13 | `0B` ← `20` | FIFO warning level | the same |
| 14 | `02` ← `AA`, `03` ← `80` | interrupts; overwritten in step 17 | the same |
| 15 | `11`: clear bit 2 | mode detector on, matters for AutoColl only | bit "for product test" |
| 16 | `0C`: clear bit 4 | **"Initiator" = 0: the chip is the card side** | bit 4 "for product test", reset value 1 |
| 17 | `02` ← `80`, `03` ← `80`, `04` ← `7F`, `05` ← `7F` | interrupts off, flags cleared | the same |
| 18 | `01` ← `00`, `0A` ← `80` | idle, empty the FIFO | the same |
| 19 | `01` ← `08` | Receive; also clears bit 5, so the receiver is on | the same |

All values: M and V, equal. No waiting time between steps 2 and 19 except step 6. Registers not in the table keep their reset value.
Steps 1–19 run **once**, not for every reader contact.

Reset values read on the unit (U): `11` = `3F`, `14` = `80`, `15` = `00`, `16` = `10`, `18` = `84`, `19` = `5D`, `1C` = `62`, `23` = `88`,
`24` = `26`, `25` = `87`, `26` = `48`, `27` = `88`, `28` = `20`, `0C` = `10`, `01` = `20`.

**These values fit the register map of the FM17550 and PN512 in card mode one by one** (steps 9, 10, 11, 12, 16). On a chip without card
mode most of them have no meaning. So the program was written for a chip that has it (S).

## 4. Answering and collecting

### Being selected

1. Wait until bit 2 of `07` is 1. Then `12` ← `00`, `13` ← `00`.
2. While the bit stays 1: when the lower 4 bits of `01` are no longer 8, a frame has arrived. If `0A` is not 0, read 2 bytes from the FIFO.
3. Answer:

| received | answer | then |
|---|---|---|
| `26` or `52` | ATQA, 2 bytes | |
| `93 20` | UID and BCC, 5 bytes | `13` ← `80` (receive with CRC) |
| `93 70` | SAK and CRC, 3 bytes | counts as selected |
| anything else | none | |

4. After each frame: `0A` ← `80`, `01` ← `08`.

- Sending: `0A` ← `80`, bytes into the FIFO, `01` ← `04` (Transmit), wait until the lower 4 bits of `01` are no longer 4 (at most 3000 reads).
- Not checked: the UID, BCC and CRC inside `93 70`, the number of bytes received, the error register `06` (M, V).
- If the field goes off in between, everything starts again at 1, with `13` back at `00`. If a reader starts again after `93 20` **without**
  switching its field off, `13` is still `80` (S).
- **Time:** the standard wants the answer 1172 or 1236 carrier periods (86.4 or 91.2 µs) after the reader's frame (P). The program does not
  measure this. The chip delays the answer itself: 7 bits plus the 2 of `1C` = 9 bits = 85 µs, plus the phase from `25` (D17550, S).
  So the program only has to be ready within about 80 µs. How exact the X6 is was never measured (?).

### After the selection

| received | reaction |
|---|---|
| `60` or `61` (login with key A or B), with CRC | send a 4-byte random number, `13` ← `00`, empty the FIFO, `01` ← `08`, wait |
| then exactly 8 bytes | store the login; send nothing |
| then another number of bytes | drop it |
| anything else, also `50` (halt), `30`, `E0` | no answer |

- In every case the next step is waiting for REQA again (section 4, 1). A login never succeeds, because the card would need the key for its
  last answer. The reader gives up and usually starts again.
- **Random number:** the count of the Cortex SysTick timer (counts down from 8,399,999 at 84 MHz), lowest byte first. So the last byte on air is
  always `00` and the third at most `80` (M, V, S). A reader that checks for a genuine Mifare random number would notice (S).
- **Parity:** the chip checks normal parity, but the 8 bytes carry encrypted parity. A parity error in `06` is normal here and must be ignored (S).
- While waiting for the 8 bytes the program looks every 0.5 ms (M, V).
- The function ends after 2 logins ("normal") or 8 ("deep"), or with the BACK key. The chip is not switched off at that point (M, V).

### What is stored, and the key

| bytes | content |
|---|---|
| 4 | UID, once |
| 1 | number of logins, up to 8 |
| 12 per login | random number (4), encrypted reader number (4), encrypted reader answer (4), all in the order on air |

- **Block number and key A/B are not stored**, although the unit receives both (M, V). With a reader that opens several sectors the logins cannot
  be sorted. OpenKey should store the 2 command bytes too (S).
- The unit does not calculate. The maker's program sends the logins with the chip number of the MCU to the maker's server; up to 8 keys come back (M).
- On a PC (P): two logins with the **same key** are enough for `mfkey32v2 UID NT1 NR1 AR1 NT2 NR2 AR2`. Test values:
  `12345678 1AD8DF2B 1D316024 620EF048 30D6CB07 C52077E2 837AC61A` give key `A0A1A2A3A4A5`. Checked with a separate calculation (S):
  this key fits both logins, `FFFFFFFFFFFF` fits neither.

## 5. What a person sees

| LED PB12 | meaning | mark |
|---|---|---|
| 1 s on, 1 s off | waiting, bit 2 of `07` is 0 | M, V |
| changes every 0.1 s and flashes with each frame | bit 2 is 1: the chip sees a foreign field | M, V |

**The fast one was seen on the stock X6 next to the Proxmark (R): the field detector of that X6 works** (S). The
FM17580 of the unit cannot get that far (U).

## 6. Maker's X6 program and the reference firmware compared

Compared were the machine code of the maker's program and the source text of the reference firmware, step by step.

| point | maker's X6 | the reference firmware | can it matter? (S) |
|---|---|---|---|
| all registers, values, order, reset times (section 3) | | equal | no |
| chip, stored answers, commands, answers, random number | | equal | no |
| wait for a foreign field | bit 2 of `07` | the same bit | no |
| time limit until selected | none, as long as the field is on | 2 s, then again from the start | hardly: once in 2 s `13` could go back to `00` in the middle of a selection |
| time limit from the selection to the login | none, as long as the field is on | 2 s | only with a slow reader; it must select again |
| time limit for the 8 bytes | none, as long as the field is on | about 2 s | no |
| length read from `0A` | all 8 bits | 7 bits, at most 32 bytes are read | no |
| number of logins | not limited | at most 8 | no |
| waiting for one SPI byte | no limit | gives up after 8192 tries, returns `FF` | only with a defect |
| two-byte command buffer after the selection | cleared once | cleared in every round | no |
| compiler, so the speed between frame and answer | the maker's | another | not measured (?). Both need far less than 80 µs by calculation |
| "13.56 MHz" on the frequency page | bit 2 of `07`, 300 ms | FIFO instead of bit 2, 300 ms | another function, but the reason why the reference firmware shows a reader on the unit |

No difference was found that would make the maker's version work and the reference firmware's fail on the same chip (S).

## 7. What was tried on the unit

Unit: X100 with parts added, two FM17580 (`37` = `A1` on both), the reference firmware as the program.

### The field bit

| setting | reader | duration | result (U) |
|---|---|---|---|
| section 3 complete, and 9 variants (receiver on, own field on, reader setting), both chips | Proxmark `hf 14a reader -@` | 1200 readings, 1 ms apart, each | `07` = `21` always |
| section 3, then `26` with gain 5 and 7, levels 0–F | Proxmark, field on | 250 ms each | `07` = `21` at all 32 |
| section 3, chip 2; field from chip 1 of the same unit | chip 1, `14` = `83` read back before and after | 600 ms, 3 times | `07` = `21` |
| section 3 and two variants, chip 2 | Proxmark, plain field | 600 ms, 9 runs | `07` = `21`, no change |
| section 3, then `26` levels 8–F with and without bit 7 | Proxmark, plain field | 64 readings each | `07` = `21`, `05` bits 1–0 = 0 |
| the same on the replaced chip | chip 1, Proxmark `hf tune` | 600 ms, 6 runs; 16 settings | the same |

With a plain field nothing on the unit proves that the field reached the antenna. The proof is the next test: there the receiver
reacted to the reader while `07` stayed `21` in the same runs.

### The receiver

Setting: section 3 complete, chip 1 (back), then in addition `14` ← `80`, `01` bit 5 cleared, `0A` ← `80`, `04` ← `7F`, `05` ← `03`, `06` ← `00`,
`01` ← `08`. The added values equal the reset or earlier values, so the receiver setting is the maker's. The field bit was read but not waited for.

| test | with Proxmark `hf 14a reader -@` | without |
|---|---|---|
| 4000 rounds of reading 7 registers, FIFO read before emptying | something in 6 of 16 runs; **at most 1 byte, `00` or `01`; never `26` or `52`** | nothing in 16 runs |
| wait for a byte, 300 ms, chip 1 | 12 of 12, later 8 of 8 and 8 of 8 | 0 of 12 |
| the same, chip 2 (front) | 0 of 13; not proven that the reader was at the front antenna | |

Register `06` showed a protocol error in some of the runs and nothing in others. The distance to the reader is not recorded.

### Not part of any test

1. **The complete function.** the reference firmware's version can also be started by a PC command. It ran in the simulator only, which has no reader. No run on the unit is
   recorded, and none of the maker's program on this unit. The reference firmware's test **did** use the maker's exact values, but only for receiving.
2. **Sending an answer** with the field off. So load modulation of the FM17580 is untested.
3. Reading back `0C`, `11`, `1C`, `23` after section 3. **If bit 4 of `0C` stays 1, the chip never left reader mode**, and then it decodes the
   wrong coding: a reader sends Miller code, a card Manchester. That would explain single bytes `00`/`01` (S, ?). Read back are only `26` = `59` and `25`
   (`87`, writable).
4. `13` = `80`, frames longer than REQA, other values for `18`, `19`, `1C`.
5. The commands `0D` (AutoColl) and `01` (its data). The FM17580 manual does not list them.
6. The front antenna with a reader that is surely there.

## 8. Which chip

- **Version:** the maker's program never reads `37`, in two versions, and never asks for a chip type in another way (M). The reference firmware only reads it by a PC
  command (V). So with `A1` nothing special happens: section 3 runs, step 6 times out, the LED blinks slowly, nothing is ever sent (S).

| | FM17580 | FM17550 |
|---|---|---|
| card mode in the list of features | no, "reader mode" throughout (D17580) | ISO 14443-A and FeliCa (D17550) |
| field detector | not in features, power values or interrupt table; bit 2 of `07` is described, though (D17580) | own chapter with a table of levels (D17550) |
| AutoColl `0D`, data command `01` | missing (D17580) | yes (D17550) |
| leftovers of card mode in the text | register `23` "for load modulation", `24` "card operation mode", a 25-byte buffer (D17580) | |
| version byte `37` | `A1` (D17580, U) | not in the manual; public lists do not agree (?) |

- The **short** data sheet of the FM17550 names reader mode only, the long one card mode. So a missing line in a short data sheet proves nothing.
- **A newer FM17550 may be another chip.** Its manual 1.0 of October 2020 names reader modes only, gives `37` = `A1` and leaves pins 3 and 9 unused,
  like the FM17580. Only the 2014 manual is meant by D17550 here.
- Extended register `19` (step 5 of section 3): reserved in D17550 too, which describes only `1B` and `1D` behind `0F`.
- AutoColl of the FM17550 cannot play any UID: it sends `08` as the first UID byte (D17550). For the UID of a real card the software way of
  section 4 is needed.
- The chip of the stock X6 is not known: markings ground off (photos). An older note from the reference session says "both units are marked FM17580"; the
  photos contradict it for the X6, do not use it.
- **Conclusion (S):** if the X6 answered the Proxmark, its chip sets bit 2 of `07`, receives reader commands and can do load modulation. Two FM17580 never
  did the first two. So the X6 probably has another chip, or another revision. **Not proven:** a chip with ground-off marking
  can be anything that fits the register map.

### The pins that differ

| pin | FM17550 (D17550) | X100 board, measured on the unit (U) |
|---|---|---|
| 1 | I2C: bus selection input | ground |
| 3 | DVDD: digital supply, 2.2 to 3.6 V, must equal AVDD | 3.3 V |
| 9 | PVDD2: supply of the test pins 7 and 8 only | 3.3 V |
| 32 | EA: bus selection input; I2C address otherwise | 3.3 V |
| 12 | TVDD: transmitter supply, the same on both chips | 3.3 V |
| 7, 8, 20 | TIN test input, TOUT test output, AUX2 test output | not measured |

- SPI is selected by pin 1 low and pin 32 high (D17550, interface table). The board does exactly that.
- None of these pins is for card mode. Pins 1, 3 and 32 are needed for any work of an FM17550, reading cards included (D17550).
- **So the X100 print is already wired for an FM17550 or PN512 on SPI** (U, S). The same holds for the X6 if its print is the same (S).

## 9. Suggested order for a try on the unit (S)

Everything is harmless for cards and chip: the own field stays off, no card is involved.

| step | what | tells |
|---|---|---|
| 1 | section 3 on chip 1, then read back `0C`, `11`, `1C`, `23`, `25`, `26` | does the chip accept the card side at all |
| 2 | wait for frames **without** asking bit 2 of `07`; reader: a Proxmark sending single REQA. Record `06`, `07`, `0A`, `0C` bits 2–0 (valid bits), all bytes | does `26` arrive, with 7 valid bits |
| 3 | the same with gain 0–7 in `26`, some values of `18` and `1C`, distance 0 to 5 cm | wrong setting or not possible |
| 4 | if REQA arrives: answer with ATQA, look at the Proxmark trace | load modulation |
| 5 | without step 4: send any bytes once per ms next to a Proxmark that records with its field on | load modulation alone |
| 6 | command `01` with 25 bytes, then `0D`; read `01` back | hidden AutoColl |

If step 3 never brings a `26`, card mode with this chip is over, except for step 6. Bit 4 of `0C` still 1 in step 1 makes that very likely, but
reserved bits need not read back what they do. The stock X6 cannot be compared this way: it runs only the maker's program.

### Result (U)

Tried on the unit with a measuring version of OpenKey, chip 1, a Proxmark with `hf 14a reader -@` on the back antenna:

| step | result |
|---|---|
| 1 | all values are kept, `0C` = `00` too. Step 6 of section 3 never becomes ready; extended register `19` reads `00` |
| 2, 3 | **one reception per command of the reader, 519 us apart, but only 1 or 2 bits** (`01`, `00`), never `26` or `52`. The same with bit 4 of `0C` at 0 or 1, gain 1 to 7, `18` = `44` to `F7`, and all tried values of `1C`, `19`, `25`, `11`. `07` stays `21` |
| 3, `13` = `10` or `20` | longer and partly repeating patterns, `92 04 00` and `10 08 00`: the reader's pauses, sampled faster. Decoding them by program might be possible (?) |
| 5 | Transmit takes one byte and never ends while the own field is off, on the card side and on the reader side |
| 5, by hand | driver strength `23` = `00` and `FF`, resting levels by `14` = `80`, `90`, `B0`: the voltage at the Proxmark (`hf tune`) stays the same (seen on the unit, not recorded) |
| 6 | the 25 bytes are kept, `01` stays at `0D` for as long as one waits, no reaction to the reader |

**So the FM17580 can neither understand a reader nor answer it** (S). An X100 needs another chip in the place of U5, one with card mode.

### Result with an FM17550 in U5 (U)

Chip 1 (back, U5) was replaced with an FM17550: `37` = `88`, FIFO test passes, it reads cards as the FM17580 did (a Proxmark
imitating a Mifare 1K, three of three). Measuring version of OpenKey as above, the X100 lying on a Proxmark.

| step | result |
|---|---|
| 1 | step 6 of section 3 is ready at the first read (`0F` = `03`); `0C` = `00` |
| field bit | bit 2 of `07` follows `26` bits 3–0 (RFLevel) alone: `0` to `6` always set, `7` to `F` never, with and without the Proxmark's field |
| 2 | every `52` (WUPA) of `hf 14a reader -@` arrives whole: 1 byte, 7 bits, `06` = `00`, 518 us apart; `07` = `A5` |
| 4 | answered in software with UID `DE AD BE EF`, ATQA `04 00`, SAK `08`: the Proxmark reads this card 33 times in 3 s. Answers 26 us after WUPA, 35 us after anticollision, 41 us after select |
| 5 | Transmit ends with the own field off, every time, with and without a foreign field |
| 6 | AutoColl with 25 bytes (ATQA 2, UID bytes 1 to 3, SAK 1, FeliCa answer 18, NFCID3 1; D17550 13.3.2): the Proxmark reads UID `08 12 34 56`, ATQA `00 04`, SAK `08`, 32 times in 3 s |
| encrypted, sending | `1D` bit 4 set and the bits of the last byte in `0D`: parity bits packed by the program, 9 bits a byte, go out as they are. The Proxmark logs in to a simulated Mifare Classic, 40 of 40, and reads a 1K (64 blocks) and a 4K (256) whole |
| encrypted, receiving | `1D` = `00`, `13` = `00`: every encrypted command comes whole, 4 or 8 bytes, bits 2–0 of `0C` 0, only the parity error (bit 1) in `06` |

**So this FM17550 has card mode** (S): it receives a reader, answers it by load modulation, and has a working AutoColl. Its field bit
cannot be used as section 1 says: a program must not wait for it.

## 10. Not known

| what | how to find out |
|---|---|
| chip of the stock X6 | with the maker's program: only indirectly, its frequency page shows 13.56 MHz next to a reader (R) |
| does the X6 keep the 86.4 µs | answered by a Proxmark trace, stock X6 in KeySniff (R): the answers to `52`, `93 20` and `93 70` begin 1236, 1172 and 1236 carrier periods after the reader's frame, exactly the two values of the standard. So the chip sets the time, not the program (S). An answer 128 periods later is one bit late: the chip keeps the bit grid, the program was not ready in time (S) |
| was it surely the X6 that answered | **yes** (R): two logins, both random numbers ended in `00`, both failed with the right key. Both logins fit the card's real key by calculation |
| extended register `19` | not in the manuals at hand |

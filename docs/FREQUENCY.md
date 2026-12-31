# Frequency: measuring an unknown reader

Page `frequency`. Says which field a reader sends, and for 125 kHz readers its exact frequency. The unit only listens: own carrier off,
both transmitters off. Hardware facts: `spec/lf_125k.md` sections 1 and 7, `spec/reader_hf.md` section 7, `spec/board.md` section 10.

## Use

| key | does |
|---|---|
| OK, DETECT | start; the same key stops |
| BACK | while measuring: stop and stay on the page. Else back to the menu |

- Before: "Hold the back of the unit to the reader. OK starts." Opening the page alone measures nothing.
- Then the value follows live until stopped, or after 2 minutes without any field.
- The unit neither dims nor switches off while measuring. Everything is off and set back afterwards, both reader chips asleep.

## What it shows

| row | content |
|---|---|
| large | "125.0 kHz", one decimal, rounded; "13.56 MHz" when only that is noticed; "No field" in the ordinary font |
| below | what usually works there: 124 to 126 "Usual for 125 kHz tags", 133 to 135.5 "Animal tags", else "Unusual frequency". Never a card type: the frequency does not tell |
| level | bar, 125 kHz side only, 0 to 100 % |
| 13.56 MHz | "Reader is calling cards" or "Not noticed". Its frequency is not measured |

- Both ranges are watched all the time, so a reader with both shows both.
- The number is in the large font (`font_big`, `DESIGN.md`); only it is redrawn when it changes.
- Field gone for 1 s: the last value turns grey, with "last" in a line above it. It stays until the next start.
- A new frequency, more than 1 kHz away, or a newly noticed 13.56 MHz reader: the sound `good`, once.
- Without U8: "125 kHz needs the U8 circuit." in place of the number; 13.56 MHz works all the same.

## Measuring at 125 kHz

- Six antenna settings (`spec/lf_125k.md`, section 7). For each: 20 ms to settle, level at PC1, then 64 rising edges at PA10 with TIM1 and DMA,
  25 ms at most.
- A setting tuned to a harmonic can give 2 or more edges per period, in a fixed pattern; they are counted as one period.
- For k = 1 to 5 edges per period: the first 63 - 63 % k periods in groups of k. The first k whose group sums are all within 2 ticks + 0.5 % of
  their mean counts, if that is 45 to 600 kHz. For k > 1 the positions within a group must also differ (means more than twice that apart), so
  jitter of single edges never counts as a harmonic. Frequency = groups x timer clock / (sum of those periods). None: no number. A pause of the
  reader only means that the 64 edges start again.
- The setting with the highest level among those that counted is kept, and measured again about 5 times a second. Lost for 0.5 s: all six again.
- Shown is the mean of the last 5 measurements, or the last one alone after a jump of more than 1 %.
- U8 is there when PC8 or PA10 is low or changes at any time. Both high all the time during the first round over all settings: missing.

## Noticing 13.56 MHz

- Reader 1 is held in reset for 6 ms and tried as READ does (version, FIFO; 20 ms). No answer: "No reader chip", and it is
  switched off.
- Reader 1, on the back: transmitter off, receiver on. At least one byte in the FIFO within 150 ms counts. The receiver stopping with an empty
  FIFO does not; it is started again.
- A steady field without commands is not noticed. The front is not used: whether it notices anything is not known.

## Commands

| command | does |
|---|---|
| `freq start`, `freq stop` | as the keys; `start` opens the page. Refused while something else runs |
| `freq` | state (`idle`, `measuring`, `stopped`), then `lf 125003 Hz`, `level 1118`, `setting 1`, `age 120 ms`, `hf noticed`, `age 40 ms`, `u8 yes`, or `none` |

## Tests on the PC

- Edges at 49.99, 50.1, 125, 134.2, 175 and 500 kHz with jitter, across the timer's wrap-around; noise, a pulsed field, a jump, a field that goes away: value,
  age and texts as above. Out of range or uneven: never a number.
- Patterns of 2 or 3 edges per period captured on a unit at 50 to 166.7 kHz, alone or beside a clean setting: the right frequency, never a harmonic.
  Uneven groups: no number. Single edges moved by 3 ticks at 500 and 545 kHz: never half the frequency.
- The own carrier and both transmitters are never switched on, checked in the hardware model at every step.
- Stop, another page, an arriving update and the time limit, each at every step: pins, timer, DMA and chips as before.
- Without U8, without reader 1, with a reader 1 whose FIFO fails, without both.
- Page and commands in the `ui` suite, with pictures.

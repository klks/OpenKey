# Imitating a low-frequency tag: EM4100 and FDX-B

Written by the reference session. The unit behaves like a tag in the field of a foreign reader. Frames are in `lf_125k.md` and `lf_formats.md`.

| mark | meaning |
|---|---|
| **P** | public |
| **U** | measured on a unit |
| **W** | the reference firmware uses it and it works on the unit |
| **V** | only seen in the reference firmware or the maker's program, never confirmed with a reader |
| **S** | arithmetic, recalculated for this file |
| **?** | guess or uncertain |

## 1. How it works

The own carrier is **off**. The antenna lies in the field of the reader, and PB4 changes how much it loads that field, in the rhythm of the tag. This is
proven: a Proxmark3 read an FDX-B tag imitated this way, right number, CRC valid (U).

| imitated | proven |
|---|---|
| FDX-B, 134.2 kHz | **read by a Proxmark3 (U)** |
| EM4100, 125 kHz | never tried with a reader (V). Same pins and same way as FDX-B |
| EM4100, 175 to 500 kHz | never tried (V) |
| HID, SID, GID | by nobody. See section 6 |

## 2. Pins

| pin | state | sure |
|---|---|---|
| PB8 | low, carrier timer stopped | W |
| PB3 | **low** | W |
| PB4 | output of TIM3 channel 1 (AF2), low before the start | W |
| switches | tuned to the carrier of the reader, table below | W for 125 and 134.2 kHz, else V |

| carrier | PA15 | PC10 | PC11 | PC12 | PD2 | half bit, ticks of 1/42 µs | half bit |
|---|---|---|---|---|---|---|---|
| 125 kHz | 1 | 1 | 1 | 1 | 1 | 10752 | 256.0 µs |
| 134.2 kHz (FDX-B) | 1 | 1 | 0 | 1 | 1 | 5008 | 119.24 µs |
| 175 kHz | 1 | 0 | 0 | 0 | 1 | 7680 | 182.9 µs |
| 250 kHz | 0 | 1 | 0 | 0 | 0 | 5376 | 128.0 µs |
| 300 kHz | 0 | 0 | 1 | 1 | **0** | 4480 | 106.7 µs |
| 375 kHz | 0 | 0 | 1 | 0 | 0 | 3584 | 85.3 µs |
| 500 kHz | 0 | 0 | 0 | 1 | 0 | 2688 | 64.0 µs |

Half bit of EM4100 = 32 carrier periods, of FDX-B = 16 (S). At 134.185 kHz one period is exactly 313 ticks.

Order: stop the own carrier, set switches and PB3, set PB4 low, then start the timer. At the end: PB4 low, timer off, all switches low.

## 3. Timing

- TIM3 free running at 42 MHz. PB4 changes at every compare; the next time is **added to the compare value**, not to the counter. So the interrupt may come
  late without moving the edge, as long as it comes before the next one (W).
- Shortest distance between edges: 64 µs for EM4100 at 500 kHz, 119 µs for FDX-B, 256 µs for EM4100 at 125 kHz. DMA is not needed.
- The frame is repeated without a pause, for as long as the user wants. No start, no silence: a tag begins somewhere (W).
- The rhythm comes from the clock of the unit, not from the reader's carrier. A real tag counts the reader's periods. An error of 0.1 % shifts the end of an
  EM4100 frame by 0.064 bits (S); readers follow the edges, so this did not matter for the Proxmark3 (U). A reader with 134.2 instead of 134.185 kHz: 0.01 %.
- If a reader is choosy, set the times from its measured frequency: `lf_125k.md` section 7 gives it to 0.01 %. Half bit in ticks = 42 000 000 × 32 / f (S).
  Not tried.

## 4. EM4100

- Manchester. PB4 gets the levels that PB5 shows when such a tag is read: 1 = high then low, 0 = low then high (V).
- Equal halves that meet are joined: distances of 1 or 2 half bits. At most 128 distances.
- The end of the frame must join its start: the frame ends with 0 (low, high) and starts with 1 (high, low), so the last half and the first half are one high
  of 2 half bits.
- The number of distances in the endless loop is always even (S), so the polarity stays the same in every pass.

Test value, ID `12 34 56 78 90`, 100 distances in half bits, sum 128, beginning with the joined **high** (S; the same as the level list in `lf_125k.md` section 4):

```
2111111111 1111111211 1121121122 2211211211 2211222222 1121121111 2111111112 1111211211 2211111111 1111111122
```

Check of a copy: 100 numbers, sum 128.

- **Send the inverted levels:** the joined first distance with PB4 **low**. At 125 kHz a Proxmark3 (`lf em 410x reader`) read the test value that way and found
  nothing with PB4 high (U). The other carriers were not tried.

## 5. FDX-B

- Differential biphase: an edge at every bit border, one more in the middle of a 0. A 1 = one distance of 10016 ticks (238.5 µs), a 0 = two of 5008.
- 128 to 256 distances per frame. The test value in `lf_formats.md` has 206.
- The number of distances may be odd. Then every second pass is inverted. For this coding that changes nothing (S).
- Build the frame from number and application bits with a fresh CRC. Do not replay a recorded one.
- Polarity does not matter.

## 6. What could follow

| tag | what is needed | sure |
|---|---|---|
| any T5577 content, Manchester (SID, GID) | the same as EM4100 with N/2 periods per half bit; for SID the terminator `H L H H H L H H` before the data | S, not tried |
| HID | waves of 8 and 10 periods: PB4 changes every 32 or 40 µs, 50 periods per bit. A 0 has 6.25 waves: carry the rest over to the next bit | U, read by a Proxmark3 |

At 32 µs per change an interrupt must never be late by more than that. Use DMA for the compare values, or keep other interrupts lower (S).

## 7. What the maker does

- Imitates EM4100 only. At 125 kHz only if an EM4100 card is stored; at the other carriers any stored card, which sends nonsense for HID, SID and GID (V).
- It cannot imitate FDX-B; that part is the reference firmware's own.
- Runs until a key is pressed.

## 8. How to test

| step | expected |
|---|---|
| FDX-B test value, unit on a Proxmark3, `lf fdxb reader` | country 999, number 123456789012, CRC ok |
| EM4100 test value, `lf em 410x reader` | ID `1234567890` |
| nothing found: inverted levels, then distance 0 to 3 cm, then the antenna the other way round | one of them reads |
| a real door reader | open |

There is one low-frequency antenna, on the **back** of the unit.

## 9. Not known, cheap to find out

| question | how |
|---|---|
| does EM4100 work at 175 to 500 kHz | a reader for that carrier |
| how far away it works | the same, with distance |
| does PB3 matter | both ways |
| does it help to follow the reader's frequency | Proxmark3 at 125 and 134 kHz |

# Main menu, settings, screen times

What `APP.md` describes as main menu and settings, in detail. Look: `DESIGN.md`. Rules: `UI.md`.

## Page `home`

Eight tiles, 2 x 4, in reading order. Layout, colours and icons as in `DESIGN.md`. No version, no
drive text; those are on `about` and in the settings.

| tile | page | icon | direct key |
|---|---|---|---|
| Read card | `card` | `read_card` | READ reads, DETECT detects |
| Clone card | `clone`: `card` with a guide (`CARD.md`) | `clone_card` | WRITE |
| Saved cards | `saved` | `saved_cards` | EDIT |
| Simulate | `simulate` | `simulate` | SIMULATE |
| Capture keys | `capture` | `capture_keys` | |
| Frequency | `frequency` | `find_frequency` | |
| Erase card | `erase` | `erase_card` | |
| Settings | `settings` | `settings` | OTHER |

- UP, DOWN, LEFT, RIGHT move the focus and wrap around within the column or row. OK opens. Moving
  redraws only the two tiles concerned.
- The focus is where it was when one comes back.
- Without a layout, `setup` opens first; BACK there leads to the menu, and Settings then has
  "Set up drive" in place of "Format drive".
- "Copy to phone/wristband" has no tile: the card page, OK (`PHONE.md`).

## Page `settings`

A list with a scroll mark if it is longer than the screen. It is a part of its own: the card lists
use it too, with several hundred rows, without keeping a widget per row.

| row | values, default in bold | |
|---|---|---|
| Brightness | 10 to **100** % in steps of 10 | acts at once |
| Dim after | 15 s, **30 s**, 1 min, 2 min, never | |
| Switch off after | 1 min, **2 min**, 5 min, 10 min, never | |
| Sound | **all**, no key clicks, off | see "Sound" |
| Battery | **LiPo (X6)**, 4x AA (X100) | sets the limits below |
| T5577 lock | **off**, 19920427, own | written T5577 tags get it (`WRITE.md`); "own" only once one is entered |
| Own password | **not set**, set | opens `password`, 8 hex digits, which says what it is for; accepting one also sets "T5577 lock" to "own" |
| Key memory | **on**, off | keys of cards that were read, see `KEYS.md` |
| Forget key memory | opens `forget_keys`, which asks first | |
| M+ lock | **nothing**, own keys, all | what a copy onto an M+ blank makes read only, see `WRITE.md`. The original firmware's default was "own keys" |
| WiFi | opens `wifi` | see `WIFI.md` |
| Hardware test | opens `test` | see `TEST.md` |
| Update | opens `update` | |
| Format drive | opens `format` | |
| Recovery drive | opens `recovery`, which asks first | |
| About | opens `about` | |

`19920427` is the password the original firmware locks its tags with. The own password is used only with "T5577 lock" on
"own": WRITE locks tags with it, and WRITE and ERASE try it to open a locked tag (`WRITE.md`).

A row's value takes the width it needs; the name ends before it and is cut if it is too long, in every list.

On `password`: LEFT and RIGHT move, UP and DOWN change the
digit, C clears it, OK accepts, BACK leaves without a change.

On `wifi_join`, the WiFi password: UP, DOWN, LEFT, RIGHT move on a character grid, OK types, C deletes the last character,
OTHER changes the set (`abc`, `ABC`, symbols), EDIT hides or shows the text, WRITE joins, BACK leaves. 63 characters at
most.

`password`, `forget_keys`, `wifi`, `test`, `update`, `format`, `recovery` and `about` go back to the page they were opened from.

A page that asks before erasing, formatting or restarting takes OK only a moment later (`UI.md`).

LEFT and RIGHT change a value and stop at the ends; OK goes to the next value and wraps around. BACK
leaves. UP and DOWN wrap around.

## Screen times

- Counted from the last key or command that changes something. Reading commands (`info`, `texts`, `shot`
  and the like) do not count.
- Dim: brightness 10 %, or the set one if that is lower. The key that wakes the screen does nothing
  else. A `key` command behaves like the real key.
- Neither dims nor switches off while on USB, during a job, or while a file arrives. A file that waits for
  OK does not keep the unit on once USB is unplugged; it has to be copied again then.
- The times start again when USB is unplugged or a job ends. Plugging in wakes the screen.

## Battery

The X6 has a lithium cell, the X100 four AA batteries. The setting "Battery" chooses the limits:

| | LiPo (X6) | 4x AA (X100) |
|---|---|---|
| header shows "Low" with the voltage | below 3.5 V | below 4.1 V |
| "Battery empty" for 3 s, then off | below 3.3 V | below 3.7 V |
| update on battery needs | 3.6 V | 4.4 V |

- Only on battery power, as the mean over 10 s. No reading, or below 2.5 V: the measurement is wrong, do
  nothing.
- A single lithium cell never exceeds 4.2 V. While nobody has chosen the battery (no stored settings, or settings
  stored since without it), a mean above 4.5 V sets "4x AA" once and stores it.
- A chosen "LiPo", also by `set battery lipo`, stays: above 4.5 V the row in the settings says "check" next to the
  value. Settings stored by a firmware without this mark count as chosen.
- "Battery empty" waits until a running job has ended.
- With "4x AA" set and a voltage below 3.7 V at the moment of choosing, the unit does not switch off at
  once: the 10 s start again with every change of this setting.

## Storing settings

- Area "settings" of `SPI_LAYOUT.md`, a log over its four sectors. Records of fixed size with magic,
  version, sequence number and CRC. The newest valid one counts; none means defaults.
- A record is appended; only when a sector is full is the next one erased. A power cut at any point leaves
  the old or the new values, never defaults.
- Written 1 s after the last change and before switching off or restarting, only if a value differs.
- A record written by a newer or older version is read as far as its fields are known. A value out of range
  counts as its default.
- Without a layout nothing is written; changes hold until the unit is switched off.

## Commands

| command | does |
|---|---|
| `set` | every setting with its value |
| `set <name> <value>` | `brightness 10..100`, `dim <s>` and `off <s>` with the values of the menu, 0 = never, `sound all`, `sound results` or `sound off`, `battery lipo` or `battery aa`, `password off`, `password 19920427` or `password own` (only once one is entered), `keymem on` or `keymem off`, `mlock none`, `mlock own` or `mlock all`, `own <8 hex digits>` (stores it and chooses "own"); other values are refused |
| `sound` | the name of the last sound asked for, how many since the start, and whether it was played or muted |
| `sound <name>` | plays one, as the setting allows |

`info` gets a line `screen on` or `screen dim`. Every page above is in the page table, `recovery` included.

## Sound

The buzzer is in `spec/board.md`, section 7. It has one loudness, so sounds differ in pitch and length only.

| name | when | sound |
|---|---|---|
| `key` | a key that does something | 2700 Hz, 15 ms |
| `good` | card found, read, saved or written | 2300 Hz, then 2700 Hz, 80 ms each |
| `bad` | no card found, card taken away, failed | 2300 Hz, 300 ms |
| `ask` | a question before writing, erasing, deleting or formatting | 2700 Hz, three times 60 ms, 60 ms apart |

- "No key clicks" leaves out `key` only. "Off" leaves out all of them, without exception. Choosing a value
  other than "off" plays `good` once.
- Every sound also has its text on the screen; nothing is told by sound alone.
- Never while a field is on or a card is being worked on: a result sounds when the job has switched its fields off.
- A new sound replaces the running one, but `key` never cuts off another.
- No waiting: a timer interrupt below TIM3 and USB in priority makes the square wave. The main loop goes on.
- PC0 is low whenever nothing sounds, also when switching off, restarting or after a crash.
- The key that wakes the screen is silent.

## Icons

`tools/openkey/icons.py` draws the SVG files of `app/assets/icons/` at 32 x 32 px, smoothed, as alpha
masks into `app/src/ui/icons.c`, which is in git. It needs Pillow; the build does not. A test checks that the
C file belongs to the SVG files. The build puts the masks into the asset pack (`UI.md`, "Images"); without the
pack the tiles have their labels only.

## Backlight

PWM as in `spec/board.md`. The bootloader keeps its plain on and off.

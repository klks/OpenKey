# stm32emu

An STM32F1 / STM32F4 emulator in Python, built on the [Unicorn Engine](https://www.unicorn-engine.org/).

Run a firmware image you have no source for and watch what it does to the
hardware, or run firmware you *are* writing and assert on the result from
pytest. Peripheral registers are named from ST's SVD files, so
traces read like the reference manual rather than like a hex dump.

```
[clk=000000006 pc=0x08000174] DEBUG APB2ENR clocks: enabled AFIOEN, IOPAEN, IOPCEN, USART1EN
[clk=000000016 pc=0x08000194] DEBUG PC13(LED) config: output-50MHz push-pull
[clk=000000022 pc=0x080001a8] DEBUG PA9(USART1_TX) config: output-50MHz af-push-pull
[clk=000000030 pc=0x080001c4] DEBUG USART1 enabled (BRR=0x1d4c)
[clk=000000361 pc=0x0800004c] INFO  [USART1] stm32emu demo: hello from firmware
[clk=000000375 pc=0x080001e8] DEBUG SysTick enabled: reload=4096 tickint=True -> ~4097 cycles/tick
```

Derived from [nviennot/stm32-emulator](https://github.com/nviennot/stm32-emulator)
(Rust) and rewritten in Python. See
[Differences from the Rust reference](#differences-from-the-rust-reference).

## Quick start

Requires [uv](https://docs.astral.sh/uv/).

```bash
uv sync --extra dev
uv run python tools/fetch_svd.py            # only for parts not in svd/

uv run stm32emu run tests/boards/bluepill/board.yaml -v
uv run stm32emu run tests/boards/f4discovery/board.yaml -v
```

`svd/` holds the STM32F103, F401 and F407 files. Selecting another part fails
with a message naming the `tools/fetch_svd.py` command that downloads it.

The OpenKey board is [devices/openkey/board.yaml](devices/openkey/board.yaml);
OpenKey runs on the CopyKEY X6 and X100.

## What it does

* **STM32F1 (Cortex-M3) and STM32F4 (Cortex-M4F)**, selected by part number.
  These are genuinely different chips -- F1 configures pins through `CRL`/`CRH`
  and has a separate `AFIO` block, F4 uses `MODER`/`AFRL`/`AFRH` and `SYSCFG`;
  F1 DMA has channels, F4 has streams -- so each has its own implementation
  behind a shared interface.
* **Interrupts.** Unicorn has no interrupt controller, so the NVIC is
  implemented here: priorities with `AIRCR.PRIGROUP` grouping, preemption and
  nesting, `PRIMASK`/`BASEPRI`/`FAULTMASK` masking, dual stacks (MSP/PSP),
  both the basic and the floating-point exception frames (with `FPCA`), a
  synchronous `svc`, and peripheral interrupts as *levels* -- a handler that
  returns with its flag still set is entered again, as on silicon.
* **DMA that is paced like the hardware.** Each item is a register access
  of the channel's `PSIZE` width. A channel waits for its peripheral's DMA
  request bit (USART `DMAT`/`DMAR`, SPI `TXDMAEN`/`RXDMAEN`, ADC `DMA`), a
  receive moves bytes only as they arrive, and half-transfer, transfer-error
  and circular mode work -- so HAL's `Receive_DMA`, `ReceiveToIdle_DMA` and
  `TransmitReceive_DMA` behave.
* **Peripherals with behaviour**, not just register storage: GPIO, RCC, NVIC,
  SysTick, SCB, EXTI, AFIO/SYSCFG, USART, SPI, I2C, DMA, FSMC, timers, FLASH,
  PWR, CRC (a real CRC-32), HASH (real MD5/SHA-1/SHA-224/SHA-256), CRYP (real
  AES-128/192/256, ECB, CBC and CTR), ADC, RTC, IWDG, WWDG, DBGMCU, RNG, bxCAN,
  SDIO, USB OTG FS in device mode, and the DWT cycle counter. Anything without
  a model still gets named registers and read/write storage.
* **A passive bus spy.** Attach one to any SPI, I2C or bit-banged bus and read
  back what crossed it as *transactions* -- `i2c 0x50 write [1] 08` -- from a
  test or at exit. It never answers the bus, so it works even where nothing is
  attached. See [Watching a bus](#watching-a-bus).
* **External devices** wired to those peripherals: SPI NOR flash, USART probe,
  I2C EEPROM, ILI9341/ST7789 TFT (FSMC or SPI), ADS7846 touchscreen, LCD panel,
  diode-matrix keypads, MFRC522 RFID readers with an emulated ISO14443-A card,
  a 125 kHz tag on a GPIO pin,
  piezo buzzers (played through the sound card), and bit-banged software SPI
  over raw GPIO pins.
* **A live display.** Framebuffers render to a pygame window and/or a PNG, and
  clicking the window drives the emulated touch controller.
* **An interactive panel.** `--gui` opens a window showing the display, named
  GPIO levels, registers, live disassembly, breakpoints, a scrollable log and
  an aggregated exception list, with run/pause/step, power, and clickable
  device controls, and a **serial console** you can type into. See
  [The GUI](#the-gui).
* **A GDB server.** `--gdb 3333`, then attach `arm-none-eabi-gdb`, Ghidra or
  IDA for breakpoints, watchpoints, single-stepping and memory inspection.
* **Snapshots.** Boot once, save the whole machine, and start every later
  experiment from there instead of repaying a hundred million instructions.
  See [Snapshots](#snapshots).
* **Coverage.** Record the basic blocks that ran and import them into
  Lighthouse or Ghidra, so "which code does this button reach?" has an answer.
  See [Coverage](#coverage).
* **Semihosting.** `printf` and `exit()` work through `BKPT 0xAB` with no UART
  configured, which is what a firmware built against newlib already expects.
  See [Semihosting](#semihosting).
* **Debugging aids for firmware you are writing**: symbol-aware output from an
  ELF, fault reports that name the *call site* rather than only the crash
  address, `--trap-bad-dispatch` to catch a jump through a bad function pointer
  where it happens, `--watch` to see who touches an address, and
  `--mmio-profile` to find what a stalled board is polling. See
  [Debugging your own firmware](#debugging-your-own-firmware).
* **~35-40 million instructions/second** on a laptop, comparable to the Rust
  implementation despite being Python. See [Performance](#performance).

## Usage

```bash
stm32emu run <board.yaml> [options]
stm32emu info <board.yaml> [--peripherals]   # describe a board without running it
stm32emu devices                             # list known MCUs
```

Useful `run` options:

| Option | Effect |
|---|---|
| `-v` / `-vv` / `-vvv` / `-vvvv` | debug / peripheral traces / register traces / instruction traces |
| `-n, --max-instructions N` | stop after N instructions |
| `-s, --stop-addr ADDR` | stop when PC reaches an address |
| `-b, --busy-loop-stop` | stop once the main thread is spinning |
| `-t, --timeout SECONDS` | wall-clock limit |
| `--gdb PORT` | start a GDB server and wait for a connection |
| `--gdb-no-wait` | start running immediately; attach whenever |
| `--interrupt-period N` | instructions between interrupt checks (default 2000) |
| `--strict-memory` | fault on unmapped access instead of mapping a zero page |
| `--trap-bad-dispatch` | fault at a branch into unmapped/non-executable memory, and name the call site |
| `--follow-reset` | carry out `NVIC_SystemReset()` and keep running from the reset vector (RAM kept, RCC_CSR says SFTRSTF), instead of stopping |
| `--fault-handlers` | deliver undefined instructions, and with `--strict-memory` bus errors, to the firmware's UsageFault/BusFault/MemManage/HardFault handlers (CFSR, HFSR, BFAR set) instead of stopping with a report |
| `--watch ADDR[:LEN]` | report reads and writes of an address (repeatable) |
| `--mmio-profile [N]` | count MMIO accesses and print the N busiest registers at exit, each with the code doing the accessing (default 20) |
| `--snapshot FILE` | write the whole machine when the run stops |
| `--restore FILE` | start from a snapshot instead of the reset vector |
| `--coverage FILE` | record executed basic blocks (`.drcov`, else one address per line) |
| `--no-semihosting` | halt on `BKPT 0xAB` instead of answering it |
| `--symbols FILE` | ELF or `nm` listing to name addresses with |
| `--dump-stack N` | dump N stack words at exit |
| `--window` / `--no-window` | open / disable framebuffer windows (off unless asked) |
| `--png` | write the framebuffers' PNGs at exit (off unless asked) |
| `--speed-report` | print which speed-ups are on and what is slowing the run |
| `--no-skip-waits` | run every iteration of waiting loops |
| `--no-speedups` | turn every speed-up off (same as `STM32EMU_FAST=0`) |
| `--gui` | open the interactive panel |
| `--gui-scale N` | shrink the display in the panel (for large panels) |
| `--pause` | start the GUI halted at the reset vector |
| `--log-dir DIR` | where the run log and exception log go (default `logs`) |
| `--log-file` | write the run log and exception log (off unless asked) |
| `--no-log-file` | console only, even if `--log-file` is given |
| `--color WHEN` | `auto`, `always` or `never` for console colour |
| `--version` | print the version and exit |

## Board configuration

A board file is usually just a part number and a firmware image; the memory
map, SVD file, core type and peripheral variants come from the MCU database:

```yaml
mcu: stm32f103c8

regions:
  - name: FLASH
    load: firmware.bin

peripherals:
  pins:
    - pin: PC13
      name: LED             # names show up in traces
    - pin: PB0
      name: BUTTON
      level: true           # pin an input high

devices:
  usart_probe:
    - peripheral: USART1    # print whatever the firmware transmits
```

Everything is overridable. A fuller example:

```yaml
mcu: stm32f407vg

cpu:
  symbols: build/app.elf    # name addresses in faults and stack dumps

regions:
  - name: FLASH
    start: 0x08020000       # firmware linked above a bootloader
    size: 0x80000
    load: firmware.bin

framebuffers:
  - name: Touchscreen
    width: 480
    height: 320
    mode: rgb565
    window: true            # live pygame window (several share one, side by side)
    image: screen.png       # and a PNG at exit

peripherals:
  power:                    # battery board that switches itself off
    standby_is_off: true    # WFI with SCR.SLEEPDEEP is a power-off
    hold_pin: PA4           # ...or the MCU latches its own regulator

  software_spi:             # firmware bit-bangs SPI on raw GPIO
    - name: SW_SPI_LCD
      cs: PA15
      clk: PC7
      miso: PC6
      mosi: PG3

devices:
  spi_flash:
    - peripheral: SPI3
      cs_pin: PG15          # needed even alone on the bus -- see below
      jedec_id: 0xef4016
      # device_id: 0x15     # what 0x90/0xAB answer; default JEDEC low byte - 1
      size: 0x400000
      file: ext-flash.bin
  i2c_eeprom:
    - peripheral: I2C1
      address: 0x50
      size: 2048            # a 24C16: 1 address byte, so the block bits ride
      addr_bytes: 1         #   in the device address (0x50..0x57)
      page_size: 16         # page writes wrap within 16 bytes, as on the part
  touchscreen:
    - peripheral: SPI2
      framebuffer: Touchscreen
      irq_pin: PC4
      swap_x_y: true
  display:
    # FSMC.BANK1 answers for the whole of bank 1. Name a chip select --
    # FSMC.NE1, NE2, NE3 or NE4 -- when the board has more than one parallel
    # device, or to record which pin the panel is really on.
    - peripheral: FSMC.BANK1
      framebuffer: Touchscreen
      cmd_addr_bit: 0x2000
      replies:
        - cmd: 0xd3         # firmware reads the panel ID and checks it
          data: [0x00, 0x00, 0x93, 0x41]

patches:
  - start: 0x08051e98
    ret: true               # 'bx lr' -- skip a calibration delay
    comment: nop out delay_us
  - start: 0x08051ee8
    nop: 2
```

Supported MCUs: `stm32emu devices`. Adding one is a few lines in
`src/stm32emu/data/devices.yaml`.

### Sharing hardware between firmwares

Boards that are the same hardware running different images inherit a shared
definition with `extends:`, a path relative to the file:

```yaml
extends: ../shared/board.yaml

regions:
  - name: FLASH
    load: firmware.bin
```

Mappings merge recursively; lists are replaced outright. Relative paths resolve
against the including file's directory first, then each inherited file's.

### Devices on a shared bus

When several devices hang off one SPI peripheral, give each a `cs_pin` and the
emulator routes by whichever chip select is asserted. **An SPI flash or an
MFRC522 needs its `cs_pin` even when it is alone on the bus**: chip select is
what ends one command and starts the next, and without it the device decodes
only the first. The emulator warns at start-up when one is missing.

```yaml
devices:
  spi_flash:
    - {peripheral: SPI1, cs_pin: PB1, jedec_id: 0x1C7017, size: 8M, file: nor.bin}
  display:
    - {peripheral: SPI1, cs_pin: PC4, dc_pin: PB0, framebuffer: LCD}
```

### Keypads

Diode-matrix keypads — keys wired *between* scan lines, so direction matters —
are declared by their wiring and driven from the harness with
`target.press_key(...)`:

```yaml
devices:
  keypad:
    - lines: [PC13, PC14, PC15, PC3]
      keys:
        - {key: 22, drive: PC13, sense: PC14}
        - {key: 19, ground: PC13}       # wired straight to ground
```

## Testing firmware from Python

The same machinery drives a pytest-friendly harness:

```python
from stm32emu.harness import Target

def test_boot_sequence():
    with Target.from_mcu(
        "stm32f103c8",
        firmware="build/app.bin",
        devices={"usart_probe": [{"peripheral": "USART1"}]},
    ) as target:
        target.run(max_instructions=2_000_000, stop_at_busy_loop=True)

        assert b"boot ok" in target.usart_output("USART1")
        assert target.pin("PC13") is True
        assert target.peripheral("RCC").read(target.system, 0x18) & (1 << 14)

def test_button_press_is_handled():
    with Target.from_config("board.yaml") as target:
        target.set_pin("PB0", False)          # press
        target.run(max_instructions=500_000)
        assert target.read_u32(0x2000_0100) == 1
```

`Target` exposes:

| | |
|---|---|
| construction | `Target.from_config(path)`, `Target.from_mcu(part, ...)`, `load`, `write_vector_table`, `reset`, `finish` |
| state | `reg`/`set_reg`, `read`/`write`/`read_u32`/`write_u32`, `stats` |
| board | `pin`/`set_pin`, `peripheral`, `framebuffer`, `usart_output`, `pcd`, `keypad` |
| buttons | `buttons`, `press`, `release`, `tap` -- see [Pressing buttons from Python](#pressing-buttons-from-python) |
| keypad (lower level) | `press_key`, `release_keys` -- by key id, when you want one specific matrix key |
| breakpoints | `break_at`, `run_to`, `clear_break`, `clear_breaks`, `breakpoints`, `stopped_at_breakpoint` |
| watchpoints | `watch_at`, `clear_watch`, `watchpoints`, `stopped_at_watchpoint` |
| snapshots | `snapshot(path)`, `restore(path)` |
| coverage | `record_coverage`, `coverage` (`.reset()`, `.report()`, `.save()`) |
| MMIO profiling | `profiling`, `mmio_profile`, `mmio_profile_report` |
| firmware output | `usart_output`, `itm_output`, `semihosting` |
| symbols | `symbol`, `where` |
| power | `emulator.powered_off`, `emulator.power_on()` |

`run()`'s options persist between calls: `max_instructions` is an absolute
count, and `stop_at` stays set until you pass `stop_at=None`. A run started on
the stop address the previous one ended at leaves it first, so calling `run()`
again goes round the loop once more rather than doing nothing. `run_to()`
without `max_instructions` has no budget at all.

The breakpoint and button APIs are the ones to reach for when driving a board
from a script rather than by hand; both are covered under
[Debugging your own firmware](#debugging-your-own-firmware).

## The GUI

```bash
uv run stm32emu run tests/boards/bluepill/board.yaml --gui --pause
```

One window, refreshed from the emulation pump and blocking when halted, so
Unicorn stays single-threaded:

* the **display**, rendered from the framebuffer
* **registers**, including mode, handler depth, `CONTROL` and `PRIMASK`
* **live disassembly** around the PC, clickable to set breakpoints
* **GPIO** -- every pin you named in the board file, with its live level
* the **keypad**, as clickable buttons
* the **HF field**, with a card-type dropdown per reader, and the **LF field**,
  with the format and carrier band of the 125 kHz tag
* a **log tail**, and instruction/exception counters
* **breakpoints**, listed and individually removable
* **watchpoints**, the same way, showing which one just fired
* a **tools panel**: snapshot save/load, coverage recording, MMIO profiling
* an **exceptions column** on the right, in two halves: every exception
  number the NVIC has entered (with active/pending state), and below it every
  distinct warning and error the emulator raised

The panel needs pygame, which is already a dependency. If it is installed on
a network share the DLL search can misbehave on Windows; the emulator repairs
that itself, so no setup is needed.

Controls: `Space` pauses and resumes, `S` steps one instruction, `N` steps a
thousand, `T` toggles trace, `Esc` quits; the toolbar has the same, plus Reset
and Power.

**Serial console**: the panel attaches a passive listener to every USART, so
there is a console without the board file asking for one. It shows what the
port carried and, once you click it, sends what you type to the firmware --
`Enter` sends a carriage return, `Backspace` sends 0x08, `Esc` releases the
keyboard. While the console has focus the single-key shortcuts are suppressed,
so typing `s` at a firmware prompt reaches the firmware instead of
single-stepping the machine. The panel title names the port by its pins where
the board file supplies them (`USART1 (USART1_TX, USART1_RX)`).

Boards have several USARTs, and the panel opens on the one the board file
shows an interest in -- a `usart_probe`, an attached device, or a declared
`bus_spy` -- rather than the first by address, which on an F1 is USART2. The
**Port** button in the console's title bar cycles through the rest.

It displays the port's **transmit** stream, which is what a terminal on the
other end of the cable sees, so what you type appears exactly when the
firmware echoes it. That is not a limitation to work around: it is how you
tell a firmware that is reading your input from one that is not. Use
`target.spy("USART1")` or a `bus_spy` when you want both directions framed
separately.

Typing at a port is the part that was not previously possible at all: input
could only be a canned `input:` string in the board file, which is no use
against anything with a prompt. `tests/boards/bluepill/shell.yaml` is a firmware
with a prompt to try it against:

```bash
uv run stm32emu run tests/boards/bluepill/shell.yaml --gui
```

Click the console, type `help`. It understands `echo`, `add`, `led on|off`
(which moves PC13, so you can watch a command reach the hardware), `uptime`
and `quit`. Headless it will sit waiting for input, which is correct rather
than hung -- give it a canned `input:` or drive it from Python with
`target.peripheral("USART1").push_rx(byte)`.

**Breakpoints**: click any disassembly line to toggle one, or press `B` to
toggle at the current PC. They are listed in their own panel with a remove
button each and a `clear` for all of them; an armed line is marked `*` in red,
and the one the run halted on says so. The per-instruction hook is installed
when the first breakpoint is set and **removed again when the last one goes**,
so a debugging session does not leave the board an order of magnitude slower
for the rest of the run.

**Watchpoints** are listed beside the breakpoints, each with a remove button,
and the one that halted the run says `<- fired`. There is no click-to-add
equivalent — a watchpoint needs an address and the panel has nowhere to type
one — so they arrive from GDB's `watch`, from `Target.watch_at`, or from a
script. The panel is for seeing them, clearing them, and knowing which fired.

**Tools** holds the three things that used to be command-line only:

* **Save** / **Load** write and restore `panel.snap` beside the board file.
  One fixed name rather than a dialog: this is the "put me back where I was
  ten seconds ago" button, not archival. Use `--snapshot` or
  `Target.snapshot()` when you care where it goes.
* **Coverage** starts recording basic blocks; pressing it again clears the
  counters, which is the differential workflow — clear, do one thing, look.
  It installs the block hook, so expect a few MIPS while it is on.
* **MMIO profile** toggles access counting and shows the busiest peripheral,
  which is the quickest way to see what a board that has gone quiet is
  polling. It bypasses the address-decode cache, so it costs throughput.

**Trace** controls the registers and disassembly panels, and is off by default
because they are the expensive ones to draw. They come back automatically
whenever the board is halted or off, so pausing and stepping work as usual --
you only lose them while free-running, which is when you want the speed.

The log scrolls: mouse wheel over the panel, drag the scrollbar, or `PgUp` /
`PgDn`, with `End` to jump back to the newest. While you are scrolled back the
view stays on the lines you are reading rather than sliding as new ones arrive,
and the scrollbar turns blue to show it is no longer following the tail --
press `End` or drag to the bottom to resume. It keeps the last 400 lines; older
ones are only in the log file.

The exceptions column covers both senses of the word, because they are easy to
confuse. The top half is the CPU's: `4  SysTick active` means the handler has
run four times and is running now. Its total is the `N exceptions` figure in
the toolbar, so a counter climbing with an empty list below it just means the
firmware is servicing interrupts normally.

The bottom half is the emulator's own warnings and errors, aggregated on the
*unformatted* message -- so a warning parameterised by an address shows once as
`x2151` rather than scrolling the log away. `clear` resets those counts, which
is the quick way to ask "does this keypress produce anything new?".

Keypads are drawn in their physical arrangement when the board supplies a
`layout:` -- a list of rows of key ids, with `null` for a gap -- so the panel
matches the device in your hand. Clicks are latched for `min_hold` virtual
cycles: firmware scans a matrix only every few hundred thousand instructions,
and without the latch a quick click lands between two scans and is lost. Stepping uses Unicorn's own
instruction count rather than a code hook, so it costs nothing while running.

## Logs

`run --log-file` writes two files into `logs/`, keyed by date, time and pid so
concurrent runs never collide:

```
logs/stm32emu-20260101-120000-1234.log               everything, at -v's level
logs/stm32emu-20260101-120000-1234.exceptions.log    warnings, errors, tracebacks
```

The second is the one to open after a long boot: it holds only the bad news,
with full tracebacks, which the console deliberately shortens. `--log-dir DIR`
moves them. With `STM32EMU_QUIET=0` they are written without asking.

## Powering off

Firmware on a battery-powered board switches the board off itself, and the
emulator follows it. A `wfi` executed with `SCR.SLEEPDEEP` set is Cortex-M
Standby, and stops the run:

```
device powered off: entered Standby (SLEEPDEEP + WFI)
```

In the panel the display goes black, the status reads `OFF`, and `Power` starts
it again -- a cold start, as on hardware, where Standby wakes through the reset
vector. On a running board the same button just holds the board's own power key
and lets the firmware decide.

Boards whose MCU latches its own regulator can say so, and releasing that pin
then powers the board down:

```yaml
peripherals:
  power:
    hold_pin: PA4       # driven high to keep the supply on
    hold_level: true
    standby_is_off: true
```

The pin only counts once the firmware has driven it to `hold_level` at least
once; before that it is an unconfigured input, not a board switching itself off
mid-boot.

## Snapshots

The interesting part of a firmware can be a long way past reset. A UI that
takes 140 million instructions to appear is most of a minute, and without
snapshots every experiment repays that before it can begin.

```bash
# Boot once, stop somewhere useful, and save the machine.
stm32emu run board.yaml --no-window \
    -n 140000000 --snapshot booted.snap

# Every experiment after that starts there.
stm32emu run board.yaml --restore booted.snap --gui
```

From Python:

```python
target.run_to("main_menu", max_instructions=200_000_000)
target.snapshot("booted.snap")

# ...in the next session, on a freshly built board:
target.restore("booted.snap")
```

A snapshot carries the register file (including the banked stacks and the FP
registers), every mapped non-MMIO region, and the state of every peripheral
and device. It is restored **into a live board built from the same YAML**,
not into a machine reconstructed from the file -- which is what lets object
references, GPIO callbacks and open image files survive. Restoring onto a
different board is refused rather than silently producing a machine that is
half one thing and half another.

Peripheral and device state includes the things that are easy to forget:
a card presented to an RFID reader at run time, the I2C bus's state machine,
the display's current drawing window, and whatever bytes were in flight in a
receive buffer.

Two more things worth knowing:

* A snapshot is a compressed pickle, but it is read back through an unpickler
  that refuses to instantiate any class at all, so opening one cannot execute
  code. It only ever contains plain data.
* SPI flash images are only included if firmware actually wrote to them.
  An untouched chip is reloaded from its file when the board is built, so a
  board that merely *reads* an 8 MB flash carries none of it in the snapshot
  — a snapshot stays at a few hundred KiB with an 8 MB flash behind it.

## Coverage

"Which code runs when I press OK" is the question a reverse-engineering
session keeps asking, and it is answerable by recording basic blocks:

```bash
stm32emu run board.yaml --restore booted.snap \
    --coverage pressed-ok.drcov -n 5000000
```

A `.drcov` file imports directly into Lighthouse (IDA, Binary Ninja) or
Ghidra's Cartographer. Any other extension writes one `0x...` address per
line, which is what you want for `grep`, `comm` and diffing two runs.

The sharper version needs no second run. From GDB, clear the counters at the
moment of interest and whatever is recorded afterwards is what that one action
executed:

```
(gdb) monitor coverage reset
(gdb) continue
^C
(gdb) monitor coverage
```

The same from Python:

```python
target.record_coverage()
target.coverage.reset()
target.tap("OK")
print(target.coverage.report())
target.coverage.save("pressed-ok.drcov")
```

Collecting needs Unicorn's block hook, so expect a few MIPS while it is on.
Nothing is installed unless you ask for it.

## Watching a bus

A `bus_spy` records what crosses an SPI, I2C or software-SPI bus. It is
*passive* -- it sits alongside whatever device is attached and never responds
-- so adding one cannot change what the firmware sees, and it still records
traffic to a device the board file has not declared.

```yaml
devices:
  bus_spy:
    - peripheral: I2C2        # the bus name; hardware SPI/I2C need no pins
      name: eeprom-bus
      capacity: 256           # transactions kept, default 256
      file: i2c.log           # optional, one line per completed transaction
```

Attach by **bus name**, not by pin: hardware SPI and I2C are modelled as
controllers, so the MCU's pin mux does not come into it. Bit-banged buses are
named in `peripherals.software_spi` and attach the same way. `cs_pin` is only
needed on a *device*, to tell two of them apart on one bus.

From a test, transactions are data rather than log text:

```python
spy = target.spy("I2C2")
assert spy.last.address == 0x50
assert bytes(spy.last.mosi) == b"\x08\xab"
for line in spy.report():
    print(line)          # eeprom-bus: 2 frames, 4 bytes
                         #   [56000] i2c 0x50 write [1] 08
```

SPI frames are split on chip select, I2C exchanges on START/STOP, and UART on
a change of direction -- so a request and its reply are two transactions, which
is what makes a protocol readable. Bytes are captured where every path
converges, so a DMA burst is recorded exactly like a byte-at-a-time exchange.

On a USART this complements `usart_probe` rather than replacing it: the probe
is a *device* and records only what the firmware transmitted, while a spy is
passive, records both directions, and timestamps them.

## USB

OTG FS is modelled in **device mode**, together with enough of a host to
enumerate it. That is the shape you want for testing firmware you are writing:
bring up the peripheral, attach, and assert from Python that the descriptors a
real host would fetch are the ones you meant to publish.

```python
from stm32emu.harness import Target
from stm32emu.peripherals.usb import DESC_DEVICE, UsbHost

target = Target.from_config("board.yaml")
target.reset()
otg = target.peripheral("OTG_FS_GLOBAL")

def advance(n):
    target.run(max_instructions=target.stats.instructions + n)

advance(200_000)                       # let your usb_init() run
host = UsbHost(otg, advance)
info = host.enumerate(address=5)       # reset, descriptors, SET_ADDRESS, SET_CONFIGURATION

assert info["configured"]
assert info["device"][:2] == bytes([18, DESC_DEVICE])
```

`UsbHost` performs the USB 2.0 section 9.1.2 sequence: a bus reset, the first
eight bytes of the device descriptor, `SET_ADDRESS`, the full descriptor, the
configuration descriptor twice (header then whole collection), and
`SET_CONFIGURATION`. `control_in` and `control_out` are there for class or
vendor requests of your own.

What is covered: the core reset handshake, the receive-FIFO status protocol
(`GRXSTSP` then reads out of the FIFO window), per-endpoint transmit FIFOs,
endpoint enable/NAK control, `DCFG`/`DCTL` including soft-connect, and
interrupt generation through `GINTSTS`/`DAINT`. What is not: host mode, the
high-speed core (`OTG_HS` is still register storage), isochronous transfers,
suspend and resume, and any class driver -- there is no CDC or HID here, only
the plumbing you would build one on.

`tests/boards/f4discovery/usbdev.yaml` is a worked example: a small device firmware
built by `tools/make_usb_firmware.py` that enumerates as a vendor-specific
device with two bulk endpoints.

## Semihosting

Firmware built with an `arm-none-eabi` toolchain and linked with
`--specs=rdimon.specs -lrdimon` sends `printf` through `BKPT 0xAB`. That used
to halt the run, so the first `printf` in a test image looked like a crash.
Now it is answered:

```
[clk=000001234 pc=0x08000404] INFO  [semihosting] self test passed
```

`exit()` ends the run and its status becomes the process exit status, which is
what lets a self-testing firmware report pass or fail to a script:

```bash
stm32emu run board.yaml --no-window -n 10000000 ; echo "firmware said $?"
```

On a 32-bit target the plain `SYS_EXIT` call has nowhere to put an exit code,
so a non-zero status needs `SYS_EXIT_EXTENDED`. Newlib picks that only when
the host says it understands it, which it asks by opening the special file
`:semihosting-features` — so the emulator answers that probe, advertising both
extended exit and separate stdout/stderr. Nothing is required of your
firmware; it just works.

That probe also gates `stderr`. Newlib reads it *before* opening its output
streams and only opens `:tt` a second time for stderr if the host advertises
`SH_EXT_STDOUT_STDERR`, so without it everything would arrive on one stream.

From the harness:

```python
with Target.from_mcu("stm32f103c8", firmware="build/app.bin") as target:
    target.semihosting.feed("y\n")            # answers the firmware's getchar
    target.run(max_instructions=1_000_000)

    assert b"self test passed" in target.semihosting.output
    assert b"warning" not in target.semihosting.stderr
    assert target.semihosting.exit_code == 0
```

There is a worked example in the repo. `tools/make_semihosting_demo.py` builds
a real hosted-newlib firmware with the toolchain in `compiler/`, and
`tests/boards/bluepill/semihosting.yaml` runs it — no UART configured anywhere:

```bash
uv run python tools/make_semihosting_demo.py
uv run stm32emu run tests/boards/bluepill/semihosting.yaml --no-window
```

```
[semihosting] semihosting: hello from newlib
[semihosting] semihosting: printf 42 works 0xbeef
[semihosting] semihosting: heap ok
[semihosting] semihosting: stderr works
firmware exited via semihosting with code 0
```

One thing that firmware does which yours must too: call
`initialise_monitor_handles()` early. rdimon's own crt0 does it, but a
hand-written startup does not, and without it newlib writes everything to
handle 0 — output still appears, but stdout and stderr are indistinguishable.

The console operations are implemented, plus `SYS_CLOCK`, `SYS_TIME` and the
rest of what hosted newlib starts up through. Opening real host files is
deliberately refused -- emulated firmware reaching into your filesystem is a
sharp edge nobody asked for, and "the host could not open that" is a
legitimate answer that firmware already handles. `SYS_TIME` reports virtual
time rather than the host clock, so a run does not behave differently
depending on when you started it.

Only `BKPT 0xAB` is intercepted; any other immediate still halts, because
that is firmware asking for a debugger. `--no-semihosting` turns the whole
thing off.

## Finding what a stalled board is polling

Firmware that stops doing anything visible is nearly always spinning on a
status bit that some peripheral model never sets. `--mmio-profile` says which:

```bash
stm32emu run board.yaml --no-window -n 20000000 --mmio-profile 4
```

```
--- MMIO profile: 5,312,328 accesses in 20,000,000 instructions ---
  one access every 3.8 instructions
  by peripheral:
    TIM11             5,310,902  100.0%
    GPIOA                   361    0.0%
    GPIOB                   340    0.0%
    GPIOC                   282    0.0%
  busiest registers (top 4):
    addr=0x40014810 peri=TIM11 reg=SR     r= 5,309,591 w=       186 100.0%
    addr=0x40014800 peri=TIM11 reg=CR1    r=       374 w=       374   0.0%
    addr=0x4001482c peri=TIM11 reg=ARR    r=         0 w=       187   0.0%
    addr=0x40014824 peri=TIM11 reg=CNT    r=         0 w=       186   0.0%
```

That is a *healthy* board, and it is worth knowing what one looks like: a
`delay_ms` that busy-waits on the timer update flag makes one register
genuinely dominate. What marks it as working is the rest —
`ARR` and `CNT` being rewritten 186 times means 186 delays were *started and
finished*, and the GPIO ports underneath are its keypad being scanned.

A stuck board is the version of this with nothing else in it: one register
hammered, the delay never restarted, and no other peripheral touched at all.
Comparing against a board that does boot is the fastest way to tell them
apart. It can also be driven from GDB, which is usually better because you can
turn it on only once the board has gone quiet:

```
(gdb) monitor profile on
(gdb) continue
^C
(gdb) monitor profile
```

Profiling bypasses the address-decode cache -- that is what makes the counts
complete -- so it costs throughput while it is on. It is off by default.

## RFID

MFRC522-class readers are modelled at the wire level -- the address-byte SPI
protocol, register file, FIFO, and enough of the command engine (Transceive,
CalcCRC, SoftReset) for a stock driver to run a real poll. Behind the antenna
sits an ISO14443-A card that answers REQA/WUPA, the anticollision cascade
(4- and 7-byte UIDs), SELECT, and Mifare Classic block reads and writes, so
firmware genuinely detects a tag:

```yaml
devices:
  mfrc522:
    - peripheral: SPI2
      name: PCD1
      cs_pin: PB10
      reset_pin: PB2        # NRSTPD, active low
      uid: "04a1b2c3"       # 4 or 7 bytes; omit for an empty field
      atqa: 0x0004
      sak: 0x08
      keys_a: {1: "a0a1a2a3a4a5"}   # by sector, also keys_b; others use
                                     #   key_default, ffffffffffff
```

From Python: `target.pcd("PCD1").present_card(bytes.fromhex("deadbeef"))` and
`.remove_card()`. The Crypto1 cipher is not implemented, only its outcome:
`MFAuthent` succeeds with the sector's key and fails with any other, and a block
is read or written only in the sector it opened.

## Sound

Firmware bit-bangs a piezo buzzer rather than programming a frequency
anywhere, so the tone is recovered by timing the pin against the virtual clock
and converting through the core clock. A burst of edges is one beep, played
once the burst ends:

```yaml
devices:
  buzzer:
    - pin: PC0
      sound: true      # false logs the beeps without playing them
```

With no audio device available the beeps are logged and nothing else happens.

Firmware that programs a timer's PWM channel instead of toggling the pin
produces no edges to measure, so the frequency is read out of the timer
registers instead. Declare which channel drives it:

```yaml
devices:
  buzzer:
    - timer: TIM3
      channel: 1
      sound: true
```

A buzzer takes one or the other, never both -- they are genuinely different
mechanisms, and the board file has to say which one this hardware uses.

## Debugging your own firmware

A stripped image gives you addresses. Building your own
firmware gives you an ELF, and feeding it back in changes what every report
looks like:

```yaml
cpu:
  symbols: build/firmware.elf     # or --symbols on the command line
```

An `nm` listing or plain `name = 0xADDR` lines work too, so an IDA export can
name a stripped image. Nothing is read at run time -- the table is only consulted
when something is printed, so it costs nothing.

### Faults name the call site, not just the crash

The address you land on is rarely the interesting one. Every fault now reports
the branch that got there, the register it used, and the full register file:

```
bad dispatch: branched into non-executable memory at 0x6845809a
  called from 0x08000404 (app_main+0x4): blx r3, r3=0x6845809a
   r0=0x00000001   r1=0x00000000   r2=0x00000000   r3=0x6845809a
  ...
  xpsr=0x00000000 ipsr=0 control=0x0 primask=0  depth=0
```

The call site comes from LR, which survives with no hooks installed, so this
costs nothing in the normal case. `bl` is 32-bit and `blx rN` is 16-bit, so both
widths are tried and whichever decodes to a call is the one reported. With a
block hook already installed (`-b`), the previous block is printed too, which
covers a plain `bx` where LR was never set.

### Catch a bad dispatch where it happens

By default a branch into unmapped memory maps a zero page and continues, so
firmware that jumps through a null vtable entry dies somewhere unrelated
millions of instructions later. `--trap-bad-dispatch` stops at the call:

```bash
stm32emu run board.yaml --trap-bad-dispatch
```

Note a garbage pointer usually lands in MMIO space rather than a hole, which
Unicorn reports as a *protection* fault rather than an unmapped one. Both are
the same bug and both produce the report above.

### Watch an address

For "who writes this, and with what":

```bash
stm32emu run board.yaml --watch 0x20000E4C:4 --watch 0x20001000
```

```
watch: write 0x20000e4c size 4 = 0x0000005a from pc=0x08000404 (populate_g_state+0x4)
watch: read  0x20000e4c size 4 -> 0x0000005a from pc=0x08000406 (populate_g_state+0x6)
```

Hooks are installed over the named range only, so an unwatched board pays
nothing.

### Stack dumps

`--dump-stack N` marks every slot holding a code address and names it, which is
what makes a stack dump readable:

```
stack dump from sp=0x2000f7b8:
  0x2000f7b8: 0x0800423d <- code Reset_Handler+0x8
```

### Breakpoints from Python

The same breakpoints the panel and GDB use are on the harness, which is what an
automated caller drives:

```python
from stm32emu.harness import Target

target = Target.from_config("board.yaml")

target.break_at("uart_write")             # by name, when symbols are loaded
target.break_at(0x08000f0e)               # or by address

if target.run_to("read_card", max_instructions=200_000_000):
    print(target.where(target.reg("pc")), target.reg("r0"))
```

`run_to` returns True if it arrived and False if the budget ran out -- a miss
is usually something to inspect, not an exception. It removes its own
breakpoint afterwards, so a sequence of calls does not leave the board carrying
every breakpoint it has ever used. A name that does not exist *does* raise,
listing near misses: a typo would otherwise silently become "no breakpoint" and
the run would sail past the thing you wanted.

### Pressing buttons from Python

Boards describe their buttons, and both kinds -- matrix keys and directly-wired
ones like a power key -- are pressed by the label the panel shows:

```python
target.buttons          # {'up': 'key', 'OK': 'key', ..., 'PWR_BTN': 'pin'}

target.tap("OK")                        # press, run, release, run
target.tap("PWR_BTN", hold=200_000_000) # a long press, to power off
target.press("up"); target.run(...); target.release()
```

`tap` exists because a press has to survive a firmware scan: the matrix is
polled only every few hundred thousand instructions, so a press that is not
held across one is never seen. Naming a button that does not exist raises and
lists the ones that do.

## Debugging with GDB

```bash
uv run stm32emu run board.yaml --gdb 3333
arm-none-eabi-gdb build/app.elf -ex 'target remote :3333'
```

Breakpoints, watchpoints, single-step, register and memory access all work,
and the stub serves a target description so GDB gets register names without an
ELF.

**The board is held at the reset vector until you say `continue`**, so you can
plant breakpoints before a single instruction runs. That is what `--gdb` means;
`--gdb-no-wait` is the opposite and lets a board boot at full speed, to be
attached to later.

```
(gdb) break uart_write
(gdb) watch g_state           # also rwatch and awatch
```

There are also emulator-specific `monitor` commands:

```
(gdb) monitor peripherals     # every peripheral, its span and its implementation
(gdb) monitor stats           # instructions, exceptions, virtual cycles
(gdb) monitor regs
(gdb) monitor reset
(gdb) monitor profile on      # count MMIO accesses; `profile` reports, `profile reset` clears
(gdb) monitor coverage        # basic blocks executed; `coverage reset` clears
(gdb) monitor snapshot f.snap # save the machine, and `monitor restore f.snap`
```

On a part with an FPU (the F4s) the target description includes the VFP
registers, so `p $s0`, `info registers d3` and `p/x $fpscr` work, and GDB can
write them. Attaching costs nothing by itself. Each breakpoint gets a hook scoped to its
own address (measured at 1.84x, against 43x for a per-instruction
hook); single-stepping installs the per-instruction hook, which comes out
again on `continue` or detach. After a detach -- or a dropped connection --
the stub keeps listening, so another debugger can attach to the same run.
Watchpoints are Unicorn memory hooks over the watched range only, so they
cost nothing outside it. Memory reads (`x`, a peripheral view) are
side-effect free: they do not pop a USART's receive queue or clear a status
flag the way a firmware read would.

`monitor reset`, the panel's Reset and `Target.reset()` return the core,
the NVIC and every peripheral to their power-on state (external devices --
flash contents, a card in the field -- are untouched, as on hardware).

## Performance

Loops that only wait (countdowns, status polls, watchdog kicks) are detected at
run time and the virtual clock jumps to the next event, with the same registers,
memory and interrupt positions as running them. [SPEED.md](SPEED.md) has the
switches, the boot snapshot cache, the parallel runner and the measured times.
The table below is throughput for instructions that are actually executed.

| Situation | Throughput |
|---|---|
| Normal run, little MMIO traffic | ~35-40 MIPS |
| Firmware busy-waiting on a peripheral register | ~5-6 MIPS |
| With the GUI open (30 fps cap, trace off) | ~90% of the above |
| `--busy-loop-stop` or `--coverage` (adds a block hook) | ~3-20 MIPS |
| GDB attached, `--watch`, or `-vvvv` (per-instruction hook) | ~4-5 MIPS |
| `--mmio-profile` (bypasses the decode cache) | board-dependent |

Everything added for debugging is opt-in and installs nothing when it is off:
snapshots, coverage, watchpoints, profiling and semihosting all cost zero
until used. That is not an assumption -- it was checked by interleaved A/B
runs against the previous build, which came out level on both a compute-bound
board (bluepill, 42.7 vs 42.5 MIPS) and an MMIO-bound one (4.88 vs 4.77).
Note those absolute numbers are lower than the table above: they were taken on
a busier machine, which is exactly why the table gives ranges.

Firmware that polls a status register in a tight loop is the case to know
about. A three-instruction delay loop reading a timer flag is one MMIO access
every 3.3 instructions, and each access is a callback into Python. The address decode is cached
(`PeripheralBus._fast`), which nearly doubles such a board's throughput, but the
callback itself is a floor. A board doing no MMIO in its hot loop runs 8x
faster than one that does.

The reason it is fast is that nothing hooks the instruction stream by default.
A Python callback costs on the order of a microsecond, and a `b .` loop is a
one-instruction basic block, so *any* per-block hook is as expensive as a
per-instruction one. Instead the run loop chunks execution with
`emu_start(..., count=N)` -- Unicorn enforces the count in C -- and runs the
interrupt and timer pump between chunks. `--interrupt-period` sets N, trading
interrupt latency against speed.

Consequences worth knowing:

* Interrupts are delivered at chunk boundaries, so interrupt latency is up to
  `--interrupt-period` instructions. Lower it if timing matters.
* The virtual clock counts *instructions*, not core cycles. Timers and SysTick
  are consistent with each other and proportional to real behaviour, but not
  wall-clock accurate.
* Instruction counts are exact except when a chunk is cut short by a hook.
* SysTick's `CVR` and DWT's `CYCCNT` only move when the loop pumps, so their
  resolution is one chunk. A board file that forces `peripherals:
  systick_period: N` must keep `N` **longer than `--interrupt-period`**, or
  `CVR` advances a whole sweep between two reads, returns the same value every
  time, and a `prev - cur` delay loop can never finish. That is warned about.

## Differences from the Rust reference

The architecture is deliberately similar: SVD-driven register naming, MMIO
hooks per peripheral, a hand-rolled NVIC, pluggable external devices. What
differs:

* **No per-instruction hook.** The Rust version hooks every instruction and
  accepts under 50% overhead; that is not affordable in Python (see above).
* **Real interrupt priorities.** The reference explicitly does not support
  nesting ("Right now, we don't support nested interrupts"). This one models
  priorities, preemption, nesting, `BASEPRI`/`FAULTMASK`, and both exception
  frame formats.
* **Both families.** The reference targets the F407. F1 is not a subset: GPIO,
  RCC, DMA and the pin-mux peripheral all differ, so each has its own model.
* **Corrected bit-banding.** The reference's bit-band write does
  `v &= 1 << bit`, which isolates the target bit and clears every other bit in
  the register rather than clearing just that one. Its read path also only
  handles the peripheral alias; the SRAM alias at `0x2200_0000` is handled here
  too.
* **Unmapped memory is recoverable.** Rather than rewinding the PC past the
  faulting instruction, a zero page is mapped on demand and the access is
  retried, which keeps execution going through null-pointer bugs (use
  `--strict-memory` to fault instead).
* **More peripherals**: EXTI, timers, SYSCFG/AFIO, FLASH, PWR, CRC, HASH, ADC,
  RTC, watchdogs, RNG, bxCAN, SDIO, DWT and ITM.
* **A GDB server**, which the reference lists as a wished-for feature, with
  watchpoints as well as breakpoints.
* **Snapshots and coverage**, so a long boot is paid once and "what ran?" is
  answerable.
* **Semihosting**, so firmware `printf` and `exit()` work with no UART.
* **The MCU database**, so a board file is a part number rather than a hand-
  written memory map.
* **An interactive panel** with breakpoints, and a scriptable equivalent --
  breakpoints by symbol name, `run_to`, and buttons pressed by label -- so the
  same board can be driven by hand or from a test.
* **Power modelling**: firmware that switches the board off (Standby, or
  releasing a power-hold pin) is detected rather than silently running on.

## How it fits together

```
devices/          board wiring (see devices/README.md)
tests/boards/     demo boards and their firmware images
```

```
cli.py            command line, logging setup
harness.py        Target: the programmatic/pytest API
config.py         board YAML schema + MCU database (data/devices.yaml)
svd.py            CMSIS-SVD parser, hash-keyed pickle cache
machine.py        walks the SVD, offers each peripheral to a chain of factories
system.py         Unicorn instance, memory map, MMIO binding
emulator.py       run loop, chunked execution, hooks, faults
gdbserver.py      RSP server
snapshot.py       save/restore a whole machine
coverage.py       basic-block recording, drcov output
semihosting.py    BKPT 0xAB: firmware printf and exit()
framebuffer.py    RGB888 buffers, PNG output, pygame window, touch input
peripherals/      bus.py (address decode, bit-banding) + one module per block
devices/          external devices hanging off those peripherals
gui.py            the interactive panel
symbols.py        ELF / nm symbol tables for naming addresses
waitskip.py       jumps over loops that only wait (see SPEED.md)
speed.py          the speed-up switches
bootcache.py      boot once, later runs start from a snapshot
cards.py          the card types the panel offers
logging_setup.py  console format, and the run/exception log files
pygame_compat.py  works around pygame DLL loading from a network share
tools/            fetch_svd.py, runjobs.py and the make_*.py firmware builders
```

Adding a peripheral means writing a `Peripheral` subclass with `read`/`write`
plus a factory function, and appending the factory to `FACTORIES` in
`machine.py`. Anything the factories decline falls back to
`GenericPeripheral`, which is register storage with correct names.

## Tools

```bash
uv run python tools/fetch_svd.py                        # (re)download vendor SVDs
uv run python tools/make_demo_firmware.py               # rebuild tests/boards/*/demo.bin
uv run python tools/make_semihosting_demo.py            # build the newlib demo
uv run python tools/make_selftest_firmware.py           # build the F4 self-test image
uv run python tools/make_f1_selftest_firmware.py        # build the F1 self-test image
uv run python tools/make_usb_firmware.py                # build the USB device image
uv run python tools/make_shell_firmware.py              # build the UART shell image
uv run python tools/runjobs.py -- "a.py" "b.py --x"    # jobs in parallel, private flash each
```

The `make_*.py` builders other than `make_demo_firmware.py` need an
`arm-none-eabi` toolchain in `compiler/`; the built images are committed, so
tests do not.

## Tests

```bash
uv run pytest
uv run pytest --cov
uv run ruff check src tests tools
```

Covering SVD parsing for both families, the config/MCU database, bit-band
decoding, GPIO on F1 and F4, NVIC priority/preemption/masking/register
restoration, SysTick, RCC ready bits, USART/SPI/I2C/DMA/timers/EXTI, the
external devices, chip-select routing on a shared SPI bus, open-drain and
pull-up pin behaviour, the diode-matrix keypad, the MFRC522 wire protocol and
ISO14443-A anticollision, the GUI (headless), the GDB protocol over a real
socket, and end-to-end runs of the demo firmware on both families. Also
power-off (Standby detection and the power-hold pin), the symbol table and
fault reporting, breakpoints and the button API, the MMIO fast path, and the
panel's log scrolling, trace toggle and frame-rate cap.

`tests/test_hang_peripherals.py` is worth knowing about: every test in it
runs the *actual polling loop a driver writes* -- the DWT delay, the ITM
character wait, the bxCAN init handshake -- so a regression shows up as a test
that hangs until the timeout rather than one that returns a wrong number.
`tests/test_tooling.py` covers snapshots, coverage, semihosting, watchpoints
and the profiler.

The GUI tests run headless through SDL's dummy video driver, so they need no
display. `pytest` runs with `-p no:faulthandler`: Unicorn's Windows allocator
raises one *handled* access violation per `uc_mem_map()`, and the faulthandler
plugin prints those as fatal crash dumps, burying real failures.

## Where to look first

If you are picking this up cold:

* **`CLAUDE.md`** is the architecture guide -- construction order, the F1/F4
  split, why the run loop is shaped the way it is, and the mistakes that have
  already cost time. Read it before changing the emulator.
* **`PLAYBOOKS.md`** is the task-oriented companion: step-by-step recipes for
  the jobs that actually come up -- a board that boots but does nothing, a
  peripheral to add, a device to attach, a crash to trace back to its call
  site. Start there if you have a symptom rather than a question.
* **`devices/README.md`** covers board files and the OpenKey board.
* **`harness.py`** is the entry point for driving a board from Python or
  pytest; `tests/conftest.py` shows the patterns.
* Board files carry long header comments explaining *why* they are set up the
  way they are. They are usually the fastest answer to "why is this board
  configured like that".

`pytest` runs with `-p no:faulthandler`: Unicorn's Windows memory allocator
raises one *handled* first-chance access violation per `uc_mem_map()`, and
pytest's faulthandler plugin prints those as fatal crash dumps, which buries
real failures.

## License

Copyright (c) 2026 OpenKey contributors. GPL-3.0-or-later, see [COPYING](COPYING).

Derived from [nviennot/stm32-emulator](https://github.com/nviennot/stm32-emulator), copyright its authors, GPL-3.0-or-later.

Under other licences:

* `svd/`: ST's files under ST's own licence, see [svd/README.md](svd/README.md).
* The test images `tests/boards/*/*.bin` and `*.elf`, except `demo.bin`, contain parts of the C library newlib and its libgloss:
  [COPYING.NEWLIB](tests/boards/COPYING.NEWLIB), [COPYING.LIBGLOSS](tests/boards/COPYING.LIBGLOSS).

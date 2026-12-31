# Playbooks

Task-oriented recipes for `stm32emu`. `README.md` says *what exists and how to
use it*; `CLAUDE.md` says *how it works and what will bite you*. This file is
for when you have a **symptom or a job** rather than a question — start here,
then follow the pointers into the other two.

Written to be usable by an agent picking this up cold, so each playbook says
what to run, what the output means, and what to conclude. Commands assume the
environment note in `CLAUDE.md`.

---

## Contents

1. [The board boots but nothing happens](#1-the-board-boots-but-nothing-happens)
2. [Firmware crashes and I don't know where it came from](#2-firmware-crashes-and-i-dont-know-where-it-came-from)
3. [Something corrupts a variable](#3-something-corrupts-a-variable)
4. [I need to iterate on something 100M instructions into a boot](#4-i-need-to-iterate-on-something-100m-instructions-into-a-boot)
5. [Drive a real board through its UI](#5-drive-a-real-board-through-its-ui)
6. [Which code runs when I press this button?](#6-which-code-runs-when-i-press-this-button)
7. [Add a peripheral](#7-add-a-peripheral)
8. [Add an external device](#8-add-an-external-device)
9. [Add a new board](#9-add-a-new-board)
10. [Add an MCU](#10-add-an-mcu)
11. [Test my own firmware](#11-test-my-own-firmware)
12. [Before you commit](#12-before-you-commit)

---

## 1. The board boots but nothing happens

The most common failure by a wide margin, and it almost always has the same
cause: firmware is polling a status bit that a `GenericPeripheral` will never
set, so it spins forever. `GenericPeripheral` is register storage seeded with
SVD reset values — correct for configuration registers, useless for hardware
status.

**Step 1 — ask what it is doing.**

```bash
uv run stm32emu run <board.yaml> --no-window --no-log-file \
    -n 20000000 --mmio-profile
```

**Step 2 — read the shape, not just the numbers.**

* *One register with an enormous count and almost nothing else* → a stuck poll.
  Go to step 3.
* *A delay timer plus one or two peripherals the board actually drives* → the
  board is healthy and busy; your problem is elsewhere. Try `--coverage` (see
  playbook 6) to see where it is spending its time.
* *Almost no MMIO at all* → it is not polling hardware. Look for a stuck
  software loop with `-b` (`--busy-loop-stop`), which stops and reports the PC.

**Step 3 — identify the register *and the code*.** The profile names the
register from the SVD (`peri=TIM11 reg=SR`) and, under each row, the program
counters doing the accessing:

```
  addr=0xe000e018 peri=STK reg=VAL          r= 4,563,520 w=      0  98.5%
      from 0x080012fc                                            100.0%
```

Look the register up in the reference manual and find the bit firmware is
waiting on; disassemble the call site to see what it does with it. Then check
what the emulator answers with:

```bash
uv run stm32emu info <board.yaml> --peripherals | grep <NAME>
```

A blank marker means storage only; `*` means it has a model.

**Step 4 — model it.** Follow playbook 7. The rule of thumb is the one every
existing model follows: *answer the way idle, working hardware would*. Ready
bits read set, busy bits read clear, self-clearing bits read back done.

**If it is comparing badly against a board that works**, that is the fastest
diagnostic there is — profile both and diff the peripheral lists.

**Already-modelled cases** are tabulated in `CLAUDE.md` under "The ones
already found this way". Read it before modelling a new one; the judgement
calls there (why RNG gates on `RNGEN`, why SDIO reports a timeout) apply again.

---

## 2. Firmware crashes and I don't know where it came from

A bad function pointer lands somewhere unrelated and dies millions of
instructions later. Three tools, in order of how much they cost:

```bash
# 1. Nothing extra installed. Every fault already reports the call site from
#    LR, the register it branched through, and the full register file.
uv run stm32emu run <board.yaml> --symbols build/app.elf

# 2. Stop at the bad call instead of mapping a zero page and running on.
uv run stm32emu run <board.yaml> --trap-bad-dispatch --symbols build/app.elf

# 3. Add the block hook, so a plain `bx` (which leaves no LR) also reports
#    the previous block.
uv run stm32emu run <board.yaml> --trap-bad-dispatch -b
```

A garbage pointer usually lands in MMIO space rather than a hole, which
Unicorn reports as a *protection* fault rather than an unmapped one. Both are
the same bug and both produce the same report — do not read anything into
which one you got.

`--dump-stack N` at exit names every stack slot holding a code address, which
is how you reconstruct a call chain.

---

## 3. Something corrupts a variable

Two tools with different costs and different answers.

**`--watch` logs and continues.** Use it when you want the whole history:

```bash
uv run stm32emu run <board.yaml> --watch 0x20000E4C:4 --symbols build/app.elf
```

**Watchpoints halt.** Use them when you want to look around at the moment it
happens — from GDB:

```
(gdb) watch g_state          # or rwatch / awatch
(gdb) continue
```

or from Python:

```python
target.watch_at("g_state")
target.run(max_instructions=5_000_000)
print(target.where(target.reg("pc")), target.stopped_at_watchpoint)
```

Both are hooks over the named range only, so an unwatched board pays nothing.
Note the halt leaves PC *on* the storing instruction with the store already
committed; the emulator retires it for you on resume (see `CLAUDE.md`), so
`continue` makes progress, but do not be surprised by the PC you see.

---

## 4. I need to iterate on something 100M instructions into a boot

Snapshot the boot once.

```bash
# Get there once. --busy-loop-stop or -s <addr> are good stopping points.
uv run stm32emu run <board.yaml> --no-window \
    -n 140000000 --snapshot booted.snap

# Then start every experiment from there.
uv run stm32emu run <board.yaml> --restore booted.snap --gui
```

From Python, which is usually better because you can stop somewhere precise:

```python
target = Target.from_config("board.yaml")
target.run_to("main_menu", max_instructions=200_000_000)
target.snapshot("booted.snap")
```

**Restore into the same board.** The snapshot records the board's identity and
refuses a mismatch. If you have deliberately changed the firmware or a patch
and want the old RAM anyway, `target.restore(path, strict=False)`.

**If a snapshot restores but the board misbehaves**, the likely cause is a
peripheral holding state inside a helper object rather than in plain
attributes — the generic capture skips it, and the symptom is always "the
restore mostly worked". Run the guard first:

```bash
uv run pytest tests/test_tooling.py -k Completeness
```

It names any class that drops state. The fix is either
`SNAPSHOT_CHILDREN = ("attr",)` to recurse into the helper, or the full
`snapshot_state`/`restore_state` hatch if the helper may not exist in the
restored board. `CLAUDE.md` explains which to pick; `SpiDisplay` and
`Mfrc522` are the two worked examples.

**That guard only covers state it knows exists**, so it is not the whole
answer. Framebuffer pixels belong to neither a peripheral nor a device — a
display device pokes them as bus traffic arrives — so they were absent from
the capture entirely and the guard passed throughout while restored boards
came back with a blank screen. If something looks wrong after a restore and
the guard is clean, ask what state lives outside the peripheral and device
lists.

**Measuring coverage on the first run after a restore over-reports it.**
Unicorn's translation cache is cold, so it hands back many small blocks where
a warm cache reports few large ones. The same keypress can give thousands of
unique blocks on the first tap after a restore and a few dozen on every tap
after that. Nothing is wrong with the board — do one warm-up press, reset the
recorder, and measure the second one. Never compare a first-tap count with a
later one, in either direction.

---

## 5. Drive a real board through its UI

A large UI can paint late: nothing on screen for many millions of
instructions, so budget for that before concluding a board is dead.

```python
target = Target.from_config("board.yaml")
target.reset()
target.run(max_instructions=105_000_000, interrupt_period=2000)
target.framebuffer("LCD").save_png("booted.png")
target.snapshot("booted.snap")        # do this once, then start from here

target.tap("OK", hold=3_000_000, settle=8_000_000)
target.framebuffer("LCD").save_png("after-ok.png")
```

`target.buttons` lists what the board has. `tap`'s defaults are generous
because the firmware scans the matrix only every few hundred thousand
instructions; a press that is not held across a scan is never seen.

**Two signals tell you whether a press landed**, and they are worth checking
separately. A screen hash that changes proves the UI repainted. Coverage
proves the firmware *ran* the key handler even when the screen does not
change — a key that only selects something can run hundreds of basic blocks
and repaint nothing:

```python
target.record_coverage()
target.coverage.reset()
target.tap("OK")
print(len(target.coverage.blocks), "blocks ran")
```

---

## 6. Which code runs when I press this button?

```python
target.restore("booted.snap")
target.record_coverage()
target.coverage.reset()          # forget the boot
target.tap("OK")
print(target.coverage.report())
target.coverage.save("pressed-ok.drcov")
```

Or from GDB, mid-session:

```
(gdb) monitor coverage reset
(gdb) continue
^C
(gdb) monitor coverage
```

Or two whole runs, diffed:

```bash
uv run stm32emu run <board.yaml> --restore booted.snap --coverage idle.txt   -n 5000000
uv run stm32emu run <board.yaml> --restore booted.snap --coverage press.txt  -n 5000000
comm -13 idle.txt press.txt        # blocks reached only when the key was pressed
```

`.drcov` imports into Lighthouse (IDA, Binary Ninja) or Ghidra's Cartographer.
Any other extension writes one address per line, which is what `comm` wants.

Coverage needs the block hook, so expect a few MIPS. It is off by default.

---

## 7. Add a peripheral

Everything the SVD names but nobody claims falls back to `GenericPeripheral`.
To give one behaviour:

1. **Subclass `Peripheral`** in `src/stm32emu/peripherals/` — a new module if
   it is substantial, `misc.py` if it is a handful of registers. Implement
   `read(self, sys, offset, size=4)` and `write(self, sys, offset, value, size=4)`.
2. **Write a factory** `build_x(ctx) -> Peripheral | None` returning `None`
   for anything it does not handle. `ctx` carries `name`, `base`, `size`,
   `svd`, `config`, `family`, `devices`, `gpio`, `machine`.
3. **Append it to `FACTORIES`** in `machine.py`. First non-`None` wins.
4. **Take IRQ numbers from the SVD** via `first_irq(ctx.svd)`. Never hardcode
   an interrupt table — the SVD already knows, for both families.
5. **Test it with the actual polling loop a driver writes**, not just with
   register pokes. `tests/test_hang_peripherals.py` is the pattern: a
   regression then shows up as a hang rather than as a wrong number.

Things to get right:

* **F1 and F4 are different chips.** If the register layout differs, branch on
  `ctx.family` and write two implementations behind one interface. See the
  table in `CLAUDE.md`.
* **Answer like idle hardware.** Ready set, busy clear, self-clearing bits
  read back done. This is the whole reason the peripheral exists.
* **Needs to advance with time?** Set `needs_tick = True` and implement
  `tick(self, sys, cycles)`. The clock counts instructions, not core cycles.
* **Access width meaningful?** Set `wants_raw_access = True`, or the bus will
  merge narrow writes into the containing word.
* **Keep state in plain attributes**, or snapshots will not capture it.

---

## 8. Add an external device

Devices hang off a peripheral (`SPI2`, `USART1`, `FSMC.BANK1`, a timer
channel, or raw GPIO pins).

1. **Subclass `SerialDevice`** (byte streams — SPI is full duplex, so `xfer`
   returns the byte clocked back) or `MemDevice` (address/data buses).
2. **Add a config model** in `config.py` and a field on `ExtDevicesConfig`.
3. **Instantiate it** in `build_devices()` in `devices/__init__.py`.
4. **Bind it** from the owning peripheral's factory via
   `ctx.devices.find_serial(name)` / `find_all(name)`.

**Construction order is the thing that catches people.** Devices must exist
before `finish_system()`, because peripherals bind their device at
construction time. `harness.py` and `cli.py` both encode the correct order —
copy from them rather than reinventing it.

**More than one device on a bus?** Give each a `cs_pin` and `Spi.target`
resolves by whichever chip select is asserted. `find_serial` returns only the
first match, so a device with no `cs_pin` is the sole fallback.

---

## 9. Add a new board

A board file is self-contained apart from what it `extends:`, and images sit
beside it (see `tests/boards/`). Minimum:

```yaml
mcu: stm32f103c8
regions:
  - name: FLASH
    load: firmware.bin
```

Then work up: name the pins you care about so traces are readable, declare
devices, add patches for calibration delays you want to skip. Wiring shared
between several firmware images goes in one file that the others `extends:`
(mappings merge recursively, lists are replaced outright), as
`devices/openkey/board.yaml` is used; see `devices/README.md`.

Write a header comment explaining why the board is configured as it is.

Check it before running it:

```bash
uv run stm32emu info board.yaml --peripherals
```

---

## 10. Add an MCU

A few lines in `src/stm32emu/data/devices.yaml`. **That file is the authority
on core features, not the SVD** — the ST SVDs report `fpuPresent=false` even
for Cortex-M4F parts, so trusting them would silently disable the FP exception
frame. Confirm with `uv run stm32emu devices`.

---

## 11. Test my own firmware

```python
from stm32emu.harness import Target

def test_boot():
    with Target.from_mcu("stm32f103c8", firmware="build/app.bin",
                         devices={"usart_probe": [{"peripheral": "USART1"}]}) as t:
        t.run(max_instructions=2_000_000, stop_at_busy_loop=True)
        assert b"boot ok" in t.usart_output("USART1")
        assert t.pin("PC13") is True
```

Three channels for firmware output, in order of how little setup they need:

| | Needs | Read with |
|---|---|---|
| semihosting | `--specs=rdimon.specs` at link time | `t.semihosting.output` |
| ITM / SWO | firmware to enable ITM | `t.itm_output(0)` |
| UART | a `usart_probe` device declared | `t.usart_output("USART1")` |

Semihosting is the least work: no UART configuration, and `exit(n)` ends the
run with a status you can assert on (and which the CLI returns as its own
process exit status).

`tools/make_semihosting_demo.py` is a working example end to end — a C
firmware built with the toolchain in `compiler/` against hosted newlib, and
`tests/boards/bluepill/semihosting.yaml` to run it. Copy its startup and linker
script rather than writing your own; both contain details that fail silently
if you get them wrong (`initialise_monitor_handles()`, and the
`.init_array` sections `__libc_init_array` walks).

**When you add a peripheral, write firmware that exercises it.** There are two
images, because F1 and F4 share almost no implementation:
`tools/make_selftest_firmware.py` (F4 — CRC, HASH, CRYP, RNG, DWT, bxCAN, TIM,
SPI, I2C, DMA streams, SPI-over-DMA, USART, SysTick and TIM2 interrupts) and
`tools/make_f1_selftest_firmware.py` (F1 — the ADC
calibration sequence, GPIO's `CRL`/`CRH`, AFIO-muxed EXTI through the NVIC,
the RTC counter, DMA channels, the flash controller's own CR bit numbering).
Each drives its peripherals through the real register interface, checks
against constants from the manuals, and exits with the failure count;
`tests/test_firmware.py` runs both. Adding a section is a page of C and one
line in `main`.

Pick the image by *which implementation* you are testing, not by which board
you have. `build_x(ctx)` factories that branch on `ctx.family` need both.

That is how CRYP got written: the firmware came *first*, encoding what a
driver does, and the implementation followed until the FIPS-197 and NIST
vectors came out right. Derive expected values from the algorithm, never from
the emulator — a constant read out of the thing under test only proves it
agrees with itself, and a guessed CRC-32 constant was wrong the first time.

**Exercising a subsystem with the real thing is worth more than covering it.**
Raising `gdbserver.py` from 55% to 87% found nothing; one session with real
`arm-none-eabi-gdb` found four bugs. Building one real newlib firmware found
two more in semihosting, which hand-written `bkpt 0xab` snippets had passed.
If you have just implemented a protocol, go and find a real client for it.

**Interrupts are delivered at chunk boundaries**, up to `--interrupt-period`
instructions late. A snippet that pends an interrupt and checks a few `nop`s
later will not see it. Tests use `run_until_halt(..., interrupt_period=64)`
and the `delay()` helper from `conftest.py`.

---

## 12. Before you commit

```bash
uv run pytest
uv run ruff check src tests tools              # must be clean
```

**Run ruff after editing tests, not just after editing `src/`.** `F811`
catches a redefined name, which is what a duplicated `class TestFoo:` is —
Python binds the second one and pytest silently never runs the first.

**If you touched the GDB stub, drive it with real GDB.** The suite's own RSP
client only sends packets the stub already knows about, from a target with no
interrupts, over a connection that behaves — and that combination hid four
separate bugs. The harness is worth rebuilding when you need it:

```bash
uv run stm32emu run tests/boards/bluepill/board.yaml --gdb 3333 --no-window &
# wait for the "GDB server listening" line — do NOT probe the port with a
# TCP connect, it consumes the connection the stub is waiting for
arm-none-eabi-gdb -batch -x session.gdb
```

Put a logging TCP proxy in between if anything looks wrong; the wire log tells
you in seconds what hours of reading the code will not.

**When you write a regression test, check it fails without the fix.** Revert
the change, run the test, confirm it goes red, restore.

Then run the demo boards end to end; these should report **0 warnings**:

```bash
uv run stm32emu run tests/boards/bluepill/board.yaml    --no-window -n 5000000
uv run stm32emu run tests/boards/f4discovery/board.yaml --no-window -n 5000000
```

**Update `README.md` in the same change** if you added or altered a CLI flag,
a board-YAML key, a GUI control, a peripheral, an external device, or a
performance characteristic. The reasoning behind the change belongs in
`CLAUDE.md`, and a new recipe belongs here.

**Quote only numbers you measured.** A single timing means nothing; if you are
claiming a performance change, measure it interleaved A/B, medians of five or
more, and say so.

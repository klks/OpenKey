# Speed

Speed-ups are on by default. Each has its own switch; `STM32EMU_FAST=0` turns
all of them off (the original behaviour).

| Switch (`=0` turns off) | CLI | What it does |
|---|---|---|
| `STM32EMU_SKIP_WAITS` | `--no-skip-waits` | jumps the virtual clock over loops that only wait (also `RunOptions.skip_waits`) |
| `STM32EMU_FAST_MMIO` | | one Python frame per MMIO access, cached write decode |
| `STM32EMU_QUIET` | `--window` `--png` `--log-file` | `stm32emu run` opens windows, writes PNGs and log files only when asked |
| `STM32EMU_FAST` | `--no-speedups` | all of the above |

A read past the end of RAM through the bit-band alias is now logged once, not
with a traceback per access. That is not switched: the value read (0) is the same.

## What is off unless asked

| Feature | Turn it on |
|---|---|
| instruction / register / peripheral trace | `-vvvv`, `-vvv`, `-vv` |
| debug logging | `-v` |
| log files | `--log-file` |
| live window, PNG | `--window`, `--png` |
| coverage, watchpoints, MMIO profile, GDB, panel | `--coverage`, `--watch`, `--mmio-profile`, `--gdb`, `--gui` |

`--speed-report`, or `emulator.speed_report()`, lists what is on and what is
slowing the run.

## Wait skipping

A loop is skipped only when one pass shows that every effect repeats
predictably: countdowns (register or stack), polls of a status register that
only time can change, and IWDG kicks. It stops short of the next pump, so
interrupts, timers, stop addresses and instruction budgets land where they did.
It is off while there are code, block or memory hooks, coverage,
`--busy-loop-stop`, watchpoints, GDB, the panel, tracing or profiling.

Not skipped (run normally): DWT `CYCCNT`, USART status and GPIO polls, SPI
data/status byte loops, loops with `IT` blocks or writeback addressing.

## Boot snapshot (opt-in)

```python
from stm32emu.bootcache import boot
used_snapshot = boot(target, "main_loop")
```

The key covers flash, RAM, SPI image, board file and the files it names, the
emulator source, versions and the stop address. A restored run says
`*** boot skipped: started from snapshot ...` on stderr. A target with hooks or
coverage (stack painting included, if it hooks) is booted for real.
`STM32EMU_BOOT_CACHE` sets the folder (default: the temp directory).

## Parallel jobs

```bash
python tools/runjobs.py [-j N] [--flash-seed IMAGE] -- "a.py" "b.py --write"
```

Each job gets a private copy of the scratch or written-back SPI flash. Default
`-j` is a third of the cores, at most 8.

## Limits

The watchdogs (IWDG, WWDG) never reset the machine, with or without speed-ups:
a firmware that stops kicking is not caught.

## Measured

A large firmware image, Python 3.12, one 12-core PC. Three interleaved runs
each, median (range), seconds.

| Boot (1,042 M instructions) | seconds |
|---|---|
| before | 59.2 (59.0–68.8) |
| all speed-ups | 13.1 (12.9–13.7) |
| `STM32EMU_SKIP_WAITS=0` | 47.1 (45.2–49.2) |
| `STM32EMU_FAST_MMIO=0` | 14.0 (14.0–15.8) |
| `STM32EMU_FAST=0` | 64.6 (62.2–66.8) |

| A longer scripted run (1,256 M instructions) | seconds |
|---|---|
| before | 102.3 (85.3–106.1) |
| all speed-ups | 20.4 (19.7–24.7) |

A script that lowers `interrupt_period` (1 for USB frame delivery, for
example) makes the loop pump that often, which limits what skipping can
save. What is left otherwise is pump cost per skipped chunk (about 500,000
pumps in a boot) and the byte-at-a-time SPI loops.

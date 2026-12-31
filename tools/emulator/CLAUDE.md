# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

`stm32emu` — an STM32F1/STM32F4 emulator in Python on the Unicorn Engine. Two
uses share one codebase: looking inside a firmware image (register-level
tracing driven by CMSIS-SVD files) and testing your own firmware (the `Target`
harness in `harness.py`). See `README.md` for user-facing docs.

## Environment

`compiler/` is where `tools/armbuild.py` looks for a GNU Arm Embedded Toolchain
(10.3-2021.10 was used); it is not included and is only needed to rebuild the
test firmware or to attach `arm-none-eabi-gdb`, which prints a harmless
`Couldn't determine a path for the index cache directory` warning on startup.

`svd/` ships the F103, F401 and F407 files; `tools/fetch_svd.py` downloads
others. On a network drive uv falls back from hardlinking to full copies, so
installs are slow.

## Keep the docs current

`README.md` answers *what is available and how do I use it*; this file answers
*how it works and what will bite you*; `PLAYBOOKS.md` answers *I have this
symptom, what do I do*. If you add or alter a CLI flag, a board-YAML key, a GUI
control, a peripheral, an external device or a performance characteristic,
update `README.md` in the same change. Quote only numbers you measured.

## Commands

```bash
uv sync --extra dev                          # install
uv run pytest                                # full suite
uv run pytest tests/test_core.py -q          # one file
uv run pytest -k "preempt" -q                # one test by name
uv run pytest --cov                          # coverage
uv run ruff check src tests tools            # lint; must come back clean

uv run stm32emu run tests/boards/bluepill/board.yaml -v
uv run stm32emu info <board.yaml> --peripherals   # inspect without running
uv run stm32emu devices                          # list known MCUs

uv run python tools/fetch_svd.py             # download SVDs into svd/
uv run python tools/make_demo_firmware.py    # rebuild tests/boards/*/demo.bin
```

Verbosity: `-v` debug, `-vv` peripheral traces, `-vvv` SVD-named register
read/write traces, `-vvvv` Capstone instruction traces.

Ruff is configured and **must come back clean**; there is no formatter. The
rule set is deliberately small (`F`, `E4`/`E7`/`E9`, `W`, `I`, `B`, `UP`)
because a large one fights the house style here -- aligned register tables,
long explanatory comments, and quoted `"System"` annotations paired with
`if TYPE_CHECKING:` imports. `UP037` and `B905` are ignored for that reason.

## Layout

`devices/` holds board wiring; `devices/openkey/board.yaml` (the OpenKey
board) is pulled into a firmware's board file with `extends:`. The two demo dev boards live in
`tests/boards/bluepill/` and `tests/boards/f4discovery/` with their firmware
images beside the board files.

`extends:` merges mappings recursively and replaces lists outright. Relative
paths are searched in the including file's directory, then each inherited
file's, then the CWD.

## Architecture

Construction order matters and is easy to get wrong. The pipeline is:

```
load_config()          config.py    board YAML + data/devices.yaml -> Config
parse_svd()            svd.py       CMSIS-SVD -> Device (hash-keyed pickle cache)
build_system()         system.py    Uc instance + memory regions + patches
build_devices()        devices/     external devices (needs framebuffers + GpioBus)
finish_system()        system.py    machine.build() then mmio_map()
Emulator(...)          emulator.py  install_hooks(), reset(), run()
restore_snapshot()     snapshot.py  optional, after reset() -- see Snapshots
```

**External devices must exist before `finish_system()`**, because peripherals
bind their device at construction time (`build_usart` calls
`ctx.devices.find_serial(name)`). `harness.py` and `cli.py` both encode this
order — copy from them rather than reinventing it.

### Peripheral construction (`machine.py`)

`Machine.build()` walks every SVD peripheral and offers it to the ordered
`FACTORIES` list. First non-`None` wins; anything declined falls back to
`GenericPeripheral` (register storage with correct SVD names). To add a
peripheral: subclass `Peripheral` with `read`/`write`, write a
`build_x(ctx) -> Peripheral | None` factory, append it to `FACTORIES`.

Two ordering constraints inside `build()`:

- `ExtiCr` (AFIO on F1, SYSCFG on F4) is built in a **first pass** because
  `build_exti` reads `ctx.machine.exti_cr`.
- The whole System Control Space (`0xE000E000`–`0xE000F000`) is served by our
  own `SystemControlSpace`; SVD peripherals in that range are skipped
  (`SVD_PERIPHERALS_TO_SKIP`). The SVDs disagree about it — F103 exposes one
  `NVIC` covering everything, F407 splits it into `STK`/`SCB`/`FPU`/`MPU`
  fragments — and SysTick/NVIC share a 1 KiB page.

The SVD is also the source of IRQ numbers (`first_irq()` in `peripherals/base.py`)
— do not hardcode interrupt tables.

`svd.py` reads the parts of CMSIS-SVD that ST's files never use but other
vendors' do: register properties (size/access/resetValue) inherited from
device, peripheral and cluster level; letter `dimIndex` ranges; peripheral
`dim` arrays; register `derivedFrom` (a sibling or `PERIPH.REG`); and a
derived peripheral's own registers merged over its base's. Every ST
SVD parses identically with and without them, register for register, so a
change here that alters an ST parse is a regression. The parse cache is
keyed on a hash of `svd.py` too, so a parser change can never be answered
from an old pickle; `_CACHE_VERSION` is only for the dataclasses' shape.

### F1 vs F4

Not one chip in two sizes. Each divergence has separate implementations chosen
by `ctx.family`:

| | F1 | F4 |
|---|---|---|
| GPIO | `CRL`/`CRH` 4-bit fields, `BRR` | `MODER`/`OTYPER`/`PUPDR`/`AFRL`/`AFRH` |
| Pin mux for EXTI | `AFIO` | `SYSCFG` |
| RCC | `CFGR` at 0x04 | `PLLCFGR`, `CFGR` at 0x08 |
| DMA | 7 channels, stride 0x14 | 8 streams, stride 0x18 |
| Core | Cortex-M3 | Cortex-M4F (extended FP exception frame) |

The ST SVDs report `fpuPresent=false` even for Cortex-M4F. **`data/devices.yaml`
is the authority** on core features, not the SVD.

### The run loop and why nothing hooks instructions (`emulator.py`)

A Python callback costs ~1 µs, and a `b .` loop is a one-instruction basic
block — so a `UC_HOOK_BLOCK` hook is exactly as expensive as `UC_HOOK_CODE`.
Hooking naively measured 0.41 MIPS.

Instead `run()` chunks execution with `emu_start(..., count=N)` (Unicorn enforces
the count in C) and runs `pump()` between chunks: SysTick, timers, UI callbacks,
GDB poll, then `nvic.pump()`. This gives **~35-40 MIPS**. Hooks are added only
when needed — block hook for `--busy-loop-stop`, code hook for `-vvvv`,
breakpoints or single-stepping (drops to ~3-5 MIPS).

Consequences to keep in mind when writing tests or peripherals:

- **Interrupts are delivered only at chunk boundaries.** Latency is up to
  `--interrupt-period` (default 2000) instructions. Test snippets that pend an
  interrupt and check a few `nop`s later will not see it — tests use
  `run_until_halt(..., interrupt_period=64)` and the `delay()` helper from
  `conftest.py`.
- The virtual clock counts **instructions, not core cycles**.
- `emu_start`'s `until` argument is set to `NEVER_REACHED` (0xFFFFFFFE) when no
  stop address is configured, since `until` would otherwise halt each chunk.

### Skipping waits (`waitskip.py`)

A loop is skipped only after one pass is run symbolically and every effect is
shown to be linear in the iteration count; anything else runs normally (fails
closed). `pump()` is still called once per chunk, which is what keeps interrupts
and timers at the same instruction positions. Traps:

* A peripheral is pollable only if `poll_safe(offset)` says reading it has no
  effect and its value moves only in `pump()` or by a known event. Adding a
  time-derived register that changes on read breaks skipping silently.
* A write may be absorbed only through `repeat_write` (IWDG kick).
* Code, block and memory hooks, GDB, watchpoints and tracing turn it off;
  hooks are seen by wrapping `uc.hook_add` (`HookTracker`).
* PC is written with bit 0 set, or XPSR loses the Thumb bit.
* Compare against `STM32EMU_FAST=0` at many budgets, not one.

### DMA is paced by the peripheral (`peripherals/dma.py`)

A channel does not run just because EN was set. `Peripheral.dma_request()`
says whether the peripheral is asking (USART `DMAT`/`DMAR`, SPI
`TXDMAEN`/`RXDMAEN`, ADC `CR2.DMA`; plain registers always are) and
`dma_available()` how much a peripheral-to-memory transfer can take now
(`None` means "a register, read it as often as asked"). A channel that cannot
finish stays in `armed` and is re-serviced every pump and whenever a
peripheral calls `machine.dma_kick()` -- which SPI does after a transmit
stream clocks bytes in for its receive stream, so HAL's
`TransmitReceive_DMA` (RX stream enabled first) gets the replies rather than
0xFFs. Before this a USART receive DMA completed the moment it was enabled
with a zero-filled buffer.

Each item is one bus access of `PSIZE` width through `read_dma`/`write_dma`,
whose defaults go through the bus exactly like a CPU access. It used to be
one *byte* access per byte at the same offset: 16-bit ADC samples read 0, a
word to BSRR set the pin it meant to reset, a halfword to CCR stored its low
byte. SPI and USART override them for speed and framing.

Circular mode wraps only where a peripheral paces it. An unpaced circular
channel (memory to a timer's CCR, say) runs once, as it always did --
re-running it every pump would be an interrupt storm with no rate behind it.

The SPI receive side is now **one register with overrun** (RM0090 28.4.8:
the unread frame stays, later ones are lost, OVR clears on DR-then-SR) unless
`RXDMAEN` is set, when it queues for the DMA. The old unbounded queue handed
stale echoes to the next exchange after a transmit-only loop.

### Bit-banged SPI needs the reply before the byte (`peripherals/sw_spi.py`)

Firmware samples MISO bit by bit *during* a frame, before the byte it is
sending is complete -- so `xfer()`, which takes a whole byte and returns the
reply, is called too late to answer it. A device on a bit-banged bus should
implement `SerialDevice.next_miso()`: the byte it will drive next, from bytes
already received, without consuming anything (`SpiFlash` and `Touchscreen`
do). Without it the bus falls back to the previous reply, one frame late.
The old code returned the previous reply's top bit on every clock, never
shifting: a JEDEC ID read as `01 ff fe 00`. In modes 0/2 the last bit stays
on MISO until the next shift edge -- moving on at the final sampling edge
made every LSB the next byte's MSB.

### Buses shared by several devices

`DeviceRegistry.find_serial` returns only the first match, so a peripheral with
more than one device attached must disambiguate. SPI does this with `cs_pin`:
`build_spi` registers a GPIO write callback per chip select and `Spi.target`
resolves to whichever is asserted (active low). Devices with no `cs_pin` remain
the sole fallback -- but **a device that frames commands by chip select still
needs one on a bus of its own.** Nothing calls `chip_select` on the fallback,
so an SPI flash or MFRC522 (`FRAMED_BY_CHIP_SELECT`) decodes its first command
and takes every later byte as that command's data; `build_spi` warns. To find
the pin, record the bus bytes against pin writes and keep the pin that falls
before every opcode.

### GPIO pin levels (`peripherals/gpio.py`)

BSRR: when set and reset are both written for one pin, **set wins** (RM0008
9.2.5, RM0090 8.4.7) -- the model and a test once both asserted the opposite.
Edges are judged on the pin's *effective* level (`GpioBase.pin_levels()`, a
side-effect-free `read_idr`), so a device driving a pulled-up pin high is not
a rising edge, and a CRL/CRH/MODER/OTYPER/PUPDR write that moves a pin
reaches write callbacks and EXTI like an ODR write does -- the "open drain by
switching direction" bit-bang idiom depends on it.

`read_idr` resolves in precedence order: a pin the chip drives *hard* wins,
then anything external, then the pull resistor. "Hard" excludes an open-drain
output driven high — that is released, which is what makes wired-AND buses and
diode keypads readable. A released open-drain pin idles high unless a
pull-down is configured, because the pull-up is usually external.

### Breakpoints (`emulator.py`, `gui.py`, `harness.py`)

One set of breakpoints, three front ends: the GDB stub, the panel
(click a disassembly line, or `B`), and `Target.break_at`/`run_to`. They all go
through `Emulator.set_breakpoint`/`clear_breakpoint`, which own installing the
`UC_HOOK_CODE` hook -- and, importantly, **removing it again** via
`disable_code_hook()` when the last breakpoint goes and nothing else (tracing,
single-step) still needs it. The hook costs roughly an order of magnitude of
throughput, so leaving it installed after a debugging session would quietly
slow the rest of the run.

`resolve_location` accepts an int, a hex string or a symbol name, and *raises*
on an unknown name with near misses listed. Returning None would turn a typo
into a silent no-op, which is the worst outcome for an automated caller.

### The run loop's two invariants (`emulator.py`)

Four rules, and all four were broken at some point by something that looked
obviously correct. The first two are about the **register file**, the second
two about the **clock**.

- **An out-of-band PC change must reach the register file before the loop can
  end.** `nvic.redirect_pc` carries the handler's address (or a semihosting
  resume) and the loop `continue`s with it in a local variable. Anything that
  ends the run between there and the next `emu_start` reads the *register*,
  not the local: a debugger halt, and — worse, because it is silent — the
  next `run()`, which resumes from `reg_read(PC)`. The instruction budget is
  checked at the top of the loop, so a chunk ending exactly on the limit
  *while* taking an exception left the handler address nowhere but the local.
  The next `run()` then resumed in the interrupted code with the frame
  stacked and the exception still marked active, which blocks every exception
  of equal or lower priority **for the rest of the session**. The board just
  stops taking interrupts. Nothing is logged. It needs `max_instructions` to
  land on a chunk boundary — which is to say it needs a round number, which
  is what everyone passes.
- **A debugger stop must reach the handoff.** The same branch used to
  `continue` past it; the next iteration's `if self._stop_requested: break`
  then ended the run, so a breakpoint landing in the same chunk as an
  interrupt *killed the GDB session* instead of halting it.
- **A pending debugger stop outranks interrupt delivery**, as a real debug
  halt does. `pump()` returns before `nvic.pump()` when a GDB or watchpoint
  stop is pending, so the halt reports the breakpoint's address rather than an
  exception handler's. The interrupt stays pending and is delivered on resume.
- **Only charge the clock for instructions that actually ran.** `pump()` is
  handed the chunk size on the reasonable grounds that Unicorn enforces the
  count in C — but a chunk can end *early*, and an exception return does
  exactly that after a handful of instructions. Charging the full chunk for
  those did not merely make `stats.instructions` optimistic: it starved
  thread mode. A handler that returned made the clock jump a whole period,
  which pended the next SysTick, which was taken before a single thread
  instruction could run. With SysTick's period near the chunk size the core
  ping-ponged between the handler and its own return address indefinitely,
  `exceptions_taken` climbing the whole time, the firmware frozen. `run()`
  now charges nothing for a chunk an exception return or semihosting call cut
  short (`_chunk_cut = 0`), which runs the clock slightly slow instead — a
  much better error to have. A *debugger* stop (breakpoint, step,
  watchpoint, busy loop) charges **1**, not 0 and not the chunk: the full
  chunk advanced SysTick and DWT.CYCCNT by `--interrupt-period` on every GDB
  `stepi`, and 0 let a budget never run out under a breakpoint in a loop --
  `TestBreakpointDuringInterrupt` hung until it was 1.

The last one also means **instruction counts dropped** for anything that
takes interrupts or uses semihosting, because the phantom charges are gone:
the F4 self-test went from 262,000 to 162,000 for the same work. Older
numbers are not comparable, and any MIPS figure measured on
interrupt-heavy firmware was inflated by the same amount.

**Do not read the resulting MIPS drop as a regression.** It looks exactly like
one -- interleaved medians put the bundled demo at 47.1 MIPS before and 39.1
after, distributions not even overlapping -- and it is not. The proof is in
two numbers. Profiling the same 8M-instruction budget shows **4000**
`emu_start` calls before and **5952** after, with the same number of
exceptions: the extra ~1950 chunks are the exception-return chunks that used
to be waved through with 2000 phantom instructions each, one per SysTick, on a
4096-cycle reload. And running the demo to the *same stopping point* takes
identical wall time in both builds while being charged 38,000 instructions
now against 58,000 before. Same work, same seconds, honest counter.

The lesson generalises: on this codebase a throughput comparison is only
meaningful against a **fixed amount of firmware work** (a stop address, a
busy-loop stop), never against a fixed instruction budget, because the budget
is denominated in the very thing under test.

Where these came from is the point. The first two were found by pointing the
real `arm-none-eabi-gdb` at the bluepill demo; the last one by making the
self-test firmware wait on a SysTick from C, which no test had done — every
snippet in the suite either had no interrupts or used a handler that never
returned. `TestBreakpointDuringInterrupt` and
`TestInterruptsAcrossRunBoundaries` in `tests/test_breakpoints.py` cover them
now, both pending exceptions by hand so the collision is deterministic.

One thing that is *not* a rule, recorded so it is not re-added: landing
`redirect_pc` in the register file before `nvic.pump()` delivers a new
exception. `take_exception` stacks `redirect_pc` itself when one is pending,
which is the same thing on the two older paths (`exception_return` writes the
popped PC through `_pop_frame`; a semihosting call leaves the register on the
halfword after the `bkpt`) and is what makes the third one right: a
synchronous SVC has already redirected to its handler, and an IRQ taken on
that boundary must return *into* the handler, not to the thread code after
the `svc`.

Three more that were broken on paths the loop did not go through:

- **`_step_over_watchpoint` writes the redirect to PC too.** It pumps, so it
  can take an exception, and the budget check right after it can end the run
  -- the first invariant above, by a second route.
- **A step is not a stop.** `step()` restores `_stop_requested` afterwards
  (keeping only terminal reasons): the panel's `poll()` asks to halt on every
  pump while paused, and the stale request ended the next Run.
- **Unicorn compiles `until` into translated blocks**, so `_emu_start` flushes
  the TB cache whenever `until` changes. Otherwise a stop address set after
  the code had run only matched by luck, at a chunk boundary.

**A pend from software is taken at once.** A CPU write to ICSR's SET bits,
ISPR or STIR that makes an exception able to preempt calls
`System.exception_ready`, which ends the chunk -- `portYIELD` expects the
switch before its next instruction, and a FreeRTOS task that called
`vTaskDelay` otherwise ran on after being taken off the ready list. Two
things about how, both learned the hard way:

- **Stopping from an MMIO callback leaves PC on the store**, write landed but
  not retired, so the exception returned into it and pended again for ever.
  `_retire_pending_store` re-runs that one instruction with delivery
  disarmed (the registers are idempotent), as `_step_over_watchpoint` does.
- **The cut chunk is charged half**, not 0 and not all of it (`_charge`,
  `CUT_FOR_DELIVERY`). How far it had got is unknowable; 0 froze the clock
  under a task yielding in a loop, so the SysTick that should end the loop
  never came. Interrupts raised by *peripherals* keep chunk latency.

**`--follow-reset` and `--fault-handlers` are opt-in** because stopping is the
more useful default for reverse-engineering: a reset ends the run with
`StopReason.RESET`, a fault stops with a call-site report. With the options,
a reset re-enters through `reset(cause="software")` -- RAM kept, RCC_CSR's
flags kept plus PINRSTF|SFTRSTF, because firmware branches on why it reset --
and a fault goes through `_raise_synchronous`, the same take-or-escalate-to-
HardFault-or-lock-up logic SVC uses, with CFSR/HFSR/BFAR filled in.

**Reset is a real reset.** `Emulator.__init__` captures every peripheral, the
NVIC, SysTick and the SCB with the snapshot walk, and every `reset()` after
the first pours that back and clears PRIMASK/BASEPRI/FAULTMASK/CONTROL/IPSR.
The first is skipped because tests and board `input:` stage state before it.
It used to write SP and PC only, so a reset from inside a handler kept
`nvic.stack` -- blocking equal-priority exceptions for good -- and Power after
`cpsid i; wfi` rebooted with PRIMASK still set.

### Resuming from a halt (`emulator.py`)

`UC_HOOK_CODE` fires **before** an instruction executes. Every resume out of a
debugger halt therefore has to exempt the instruction at PC exactly once
(`arm_resume_skip`), or the halt repeats itself:

- a breakpoint at X reports X again, so `continue` never leaves the line;
- single-stepping stops before X runs, so `stepi` never advances *at all* --
  PC and every register exactly as they were.

The second had been true since single-stepping was written. The suite missed
it for a precise and instructive reason: `test_step_resumes_and_arms_single_step`
asserts that `single_step` is *set*, and the protocol tests assert that a stop
reply *arrives*. Neither asserts that the machine moved. Real GDB shows five
`stepi`s reporting the same source line and the same PC, which is impossible
to misread. **When testing a debugger, assert on the state after the
operation, not on the operation being accepted.**

This is the mirror of `_step_over_watchpoint`: memory hooks fire *during* the
access, so there the instruction has already run and must not be repeated;
here it has not run and must not be skipped. Note `run()` arms the skip only
when the last stop was a breakpoint *at that PC*, so a fresh run still stops
at a breakpoint sitting on its first instruction.

**`--gdb` also halts the board at the reset vector until GDB continues.**
Accepting the connection is not the same as halting for it: `target remote`
talks to an all-stop target it believes is stopped, and the handshake takes
real time over a socket. The F4 self-test runs in about a tenth of a second,
so it reached `exit()` mid-handshake and GDB died with *"Remote communication
error. Target disconnected."* on its first command. Longer firmware merely
got a register dump of a moving target. The halt happens in `cli.py` just
before `run()`, not in `wait_for_connection`, because the connection is
accepted before `reset()` -- anything served earlier would describe a machine
that has not started.

### The GDB stub is only as good as the client you test it with (`gdbserver.py`)

The suite drives the stub with a socket and hand-built packets, which is a
genuine protocol test and still missed three bugs, because it only ever sent
packets the stub already knew about over a connection that behaved perfectly:

- `qSupported` advertised `QStartNoAckMode+` and the dispatch had no `Q`
  branch at all, only `q`. Real GDB refuses the session: *"Protocol error:
  QStartNoAckMode (noack) conflicting enabled responses."* Advertising a
  feature and then declining it is worse than never advertising it.
- `detached` was never reset on a new connection, so a debugger attaching
  after an earlier one dropped was orphaned.
- Losing the connection ended the run, while an explicit `D` did not. Since
  the accept path is driven from the pump, ending the run makes reattaching
  impossible, so any disconnect now behaves like detach and only `k` stops.
- A detach *while halted* made the run loop clear `emulator.gdb`, and then
  nothing polled the listening socket: the next `target remote` connected at
  TCP level and hung. The server now stays; `_end_session` closes the
  connection and hands back the per-instruction hook. The test that "covered"
  reattaching called `accept_if_pending()` by hand, which is the one thing
  the loop stopped doing -- `TestDetachWhileHalted` goes through `run()`.
- Attaching installed the 43x per-instruction hook and nothing ever removed
  it, and `Z0` added to `emulator.breakpoints` directly rather than through
  `set_breakpoint`. Now breakpoints get ranged hooks like every other front
  end's, stepping arms the global hook itself, and `continue` hands it back.

**Test against real GDB after touching this file.** The scratch harness that
found these was: run the emulator with `--gdb <port>`, put a logging TCP proxy
between it and `arm-none-eabi-gdb -batch -x script.gdb`, and read the wire
log. Waiting on the "GDB server listening" line rather than TCP-probing the
port matters -- a probe consumes the one connection the stub is waiting for,
which will send you chasing a phantom.

### The GUI (`gui.py`)

pygame panel, created by `attach_gui()` and set as `emulator.gui`. It shares
the debugger halt path with the GDB stub: the run loop calls
`serve_while_halted()` on whichever of `emulator.gdb` / `emulator.gui` is set,
and that call blocks until the user resumes. Everything runs on the emulator
thread, so Unicorn is never touched concurrently.

Stepping uses `Emulator.step(n)`, which is `emu_start(count=n)` -- exact, and
no code hook, so it does not slow the free-running case.

`Gui.poll()` is called from the pump and gates redraws **twice**: on virtual
cycles (`REFRESH_INTERVAL`) and then on wall-clock time (`MAX_FPS`). The second
gate is not redundant. Virtual cycles alone mean a faster board redraws more
often -- a 47 MIPS board hit 207 redraws/second for a 30 Hz screen and lost 34%
of its throughput to drawing. Capping recovers most of that:

| bluepill, 20M instructions | MIPS | redraws/s |
|---|---|---|
| no GUI | 48.7 | - |
| GUI, uncapped + trace on (the old behaviour) | 32.5 | 218 |
| GUI, capped + trace on | 41.1 | 29 |
| GUI, capped + trace off (the default) | 44.0 | 29 |

On an SPI-bound board the whole effect is smaller -- 3.29 to 3.63 MIPS --
because emulation, not drawing, is the bottleneck there.

Note the wall-clock check must **not** early-return from `poll()`: the pause
request sits below it, and skipping it would swallow a click on Pause.

**Drive the panel with events, not with its methods.** `_handle_events` was
almost entirely uncovered while `gui.py` sat at 78%, because every test called
`gui._step()` and friends directly -- which says nothing about whether a key
or a click ever reaches them. `TestTheDocumentedControlsWork` posts real
`pygame` events at the rects the panel drew, and `TestTheToolbarIsUsable`
checks what only a drawn panel can show: every button inside the window, no
two overlapping (`_handle_events` breaks on the first match, so an overlap
makes one unreachable), and every button clickable without the handler
logging. Note the handler *swallows* exceptions from an action into the log,
so a control broken by a refactor is otherwise silent.

Mutation-tested rather than assumed: breaking each of Space, S, N, B, End,
the disassembly click and the mouse-up release makes exactly the intended
test fail. `SDL_VIDEODRIVER=dummy` cannot set the mouse position, so the
wheel test skips rather than pretending.

One of those seven did *not* fail at first, and the reason generalises. The
keypad-release test originally did the pad's own work -- release, nudge the
pad's clock, assert the key is up -- so it passed with the handler's release
loop deleted. When a test drives a component that will do the thing anyway,
assert on the **call**, not on the state afterwards.

`Gui.trace` gates the registers and disassembly panels, which are the costly
ones (registers more than disassembly -- ~1.5 ms against ~0.4 ms per redraw).
It is off by default, and `show_trace` forces them back on whenever the board
is paused or powered off, where they cost nothing and are the entire point.

The panel takes over the display: it clears `config.window` on every
framebuffer so they do not open windows of their own.

**Never run the emulator with the panel attached and `gui.paused` set**, in a
test or a script. `poll()` runs from the pump and calls `serve_while_halted()`,
which blocks for input that a headless run never supplies -- the whole thing
deadlocks with no output. Run first, attach and pause afterwards. A scratch
renderer that got this backwards hung for the full ten-minute timeout.

Coverage, profiling and snapshots reach the panel through the same entry
points everything else uses -- `Emulator.enable_coverage()`, `bus.profiling`,
`snapshot.save_snapshot` -- rather than through panel-only code.
`enable_coverage` was factored out of `Target.record_coverage` when the panel
needed it, because two copies of "create the recorder, and install the block
hook only if nothing else already needs one" would drift.

Three columns: display, then registers/disassembly/pins/log, then exceptions.

The log panel scrolls, and `_log_offset` counts lines back from the **newest**,
not an index into the deque. Two consequences: while scrolled back the offset
has to be incremented as records arrive, or the text slides out from under the
reader; and the increment must come from `LogTail.total` rather than
`len(records)`, because the deque caps at 400 and stops growing while its
contents keep shifting.

The exceptions column deliberately shows **two different things**, because
"exception" is ambiguous here and showing only one of them is confusing. The
top half is `Nvic.taken` -- a per-exception-number tally kept by
`take_exception`, whose sum is the `stats.exceptions_taken` the toolbar counts.
The bottom half is `LogTail.problems`: a `logging.Handler` keeping a rolling
record deque *and* aggregating anything at WARNING or above into `Problem`
objects keyed on the **unformatted** `record.msg` -- that is what collapses
2151 copies of a per-address warning into one line with a count. Wiring the
panel to only the latter looks broken on a healthy board: the counter rises
while the list stays empty.

### The bus spy and the serial console (`devices/bus_spy.py`, `gui.py`)

A `bus_spy` is **passive**: it sits beside whatever is attached and never
answers. That is what makes it usable where a device would change the answer
-- including on a bus with *nothing* attached, which is when you most want it.
`DeviceRegistry.find_spies` is deliberately separate from `find_serial`,
because the latter returns the endpoint and a spy must never be mistaken for
one.

Attach by **bus name**. Hardware SPI, I2C and USART are modelled as
controllers, so the MCU's pin mux does not enter into it; pins matter only for
a device's `cs_pin` and for `software_spi`, which names a bit-banged bus and is
attached to identically. The panel *labels* a port with its pins where the
board file names them, which is presentation rather than plumbing.

Bytes are taken where every path converges -- `Spi._xfer`, the I2C and USART
data registers, `SoftwareSpi`'s shift loop -- so DMA is not a blind spot.
Framing differs per bus and is the part that makes a transcript readable: chip
select for SPI, START/STOP for I2C, and **direction change** for UART, which
has neither, plus a length cap so a console log does not become one
transaction.

The GUI attaches its own spy to every USART at construction, so `--gui` brings
a console for free. Typing into it goes through `Usart.push_rx`, the same path
a device uses. **The interaction to preserve: a focused console consumes every
key**, including Esc, or typing `s` at a firmware prompt would single-step the
machine and `Esc` would quit the panel. There is a test for exactly that.

It shows wiring mistakes at once: `i2c 0x50 write [1] 08` against a board file
given `addr_bytes: 2`, for example.

**The console shipped broken, and only a firmware with a prompt could show
it.** Its tests posted a key event and asserted the byte reached `DR`, which
is the plumbing and stops there; `tools/make_shell_firmware.py` was written to
close that gap and found three faults in the first run, all in the half a
synthetic target cannot reach:

- **The panel opened on a silent port.** Consoles are discovered by walking
  the bus, which is address-ordered, so an F1 offers USART2 (0x40004400)
  before USART1 (0x40013800) -- on the shell board USART1 is *fifth of five*.
  Worse, nothing could change `console_index`, so the port in use was
  unreachable and the console simply looked dead. `_default_console()` now
  prefers a port the board file shows an interest in (a device, or a spy it
  declared -- ours is already in `spies`, so a *second* one is the board's),
  and a **Port** button cycles the rest. The button is drawn inside the
  console panel deliberately: a focused console eats every key, so a keyboard
  shortcut could not work, and `_handle_events` tests buttons before the
  console so clicking it switches ports instead of taking focus.
- **One character per line.** UART frames split on direction change, and an
  interactive echo flips direction on *every byte*, so a row per transaction
  turned `add 2 40` into nine rows of one letter. `_console_text` now
  interprets the stream as a terminal would -- CR to column zero, LF a new
  row, backspace rubbing out, since firmware erases with `"\b \b"` and
  printing that literally shows the mistake beside the correction.
- **Every keystroke shown twice** (`aadddd  22  4400`), because the byte
  received and the byte echoed are both on the wire. The console renders the
  **transmit** stream only, which is exactly what a terminal at the other end
  of the cable sees. Typed characters therefore appear precisely when the
  firmware echoes them -- that is a feature, not a gap: it is how you tell a
  firmware that is reading input from one that is not.

The panel's own listeners also get `capacity=4000` rather than a tap's 256,
for the same framing reason: one frame per character means 256 frames is
three lines of scrollback.

### Logging (`logging_setup.py`)

`setup_logging()` installs the console formatter (`[clk=… pc=0x…]` header, and
the CLI attaches the emulator to it afterwards so the header can read the
clock). `add_file_logging()` adds two file handlers under `logs/`, named
`stm32emu-<date>-<time>-<pid>`: the full log at the console's verbosity, and an
exceptions-only log gated by `ExceptionFilter` (WARNING+ or `exc_info`). Tests
that call `cli.main(["run", ...])` should pass `--no-log-file` so the suite
does not litter the repo.

### RFID (`devices/mfrc522.py`)

Wire-level MFRC522: read is `(reg<<1)|0x80` sent twice with the value on the
*second* transfer, write is `reg<<1` then data, repeats stay on the same
register (FIFO bursts). 

A `Transceive` runs when `BitFramingReg.StartSend` is written while
`CommandReg` holds Transceive. `Picc` answers REQA/WUPA/anticollision/SELECT,
HLTA, and block READ and WRITE. `crc_a()` is CRC-16/ISO-IEC-14443-3-A, checked against the published
check value 0xBF05 for "123456789". Crypto1 is not
implemented, only the access decision: `MFAuthent` sets `MFCrypto1On` for the
sector's key and clears it for any other, and a block outside the opened sector
is answered with silence, as an out-of-sync card does.

Two things are invisible to a driver that drains the FIFO straight after
`StartSend`, and both matter to a real one:

- **A transceive produces two edges, not one.** On silicon `RxIRq` fires when
  the reply lands in the FIFO and `IdleIRq` a moment later when the command
  finishes. Raising both at once is fine for a one-stage driver and fatal for
  one that acknowledges the first by clearing `ComIrq` and then waits for the
  second. `_pending_idle` defers the `IdleIRq` to the acknowledgement -- and
  only when something answered, so a timeout cannot become a completion.
- **`RxModeReg.RxCRCEn` (bit 7) keeps the CRC out of the FIFO.** The reader
  checks CRC_A itself and hands the driver the payload alone; storing the two
  bytes makes every length check off by two. Frames sent with CRC off (REQA,
  anticollision) are unaffected, so only the SELECT stage shows it.

A fix verified against one driver can be right for the wrong reason on
another. And when testing whether a key press reaches the RF code, prefer an
oracle the firmware cannot fake, like RF traffic, over repainted pixels.

### Exception entry/return (`peripherals/core.py`)

Unicorn has no interrupt controller. `Nvic.take_exception()` builds the stack
frame, sets `EXC_RETURN` in LR and sets `redirect_pc`; the run loop stops and
re-enters there. Return is the mirror: firmware branching to an `EXC_RETURN`
value makes QEMU raise `EXCP_EXCEPTION_EXIT` (intno 8), routed to
`Nvic.exception_return()`.

`EXC_RETURN` is taken from **PC**, not LR: it is the value branched to, and a
handler that returns with `pop {pc}` after a `bl` has long since clobbered LR
(real firmware does this). LR is only a fallback.

This is the hottest non-emulation path, so it uses `reg_read_batch`/
`reg_write_batch` (a ~6x win over individual calls). Keep it that way.

Four rules the model follows and once did not:

- **Peripheral interrupts are levels, not pulses.** A peripheral registers
  `nvic.add_level_source(exc, fn)` where `fn(sys)` says whether its flag and
  enable are both set, and `exception_return` re-pends the vector if any
  source still holds it up. Pending only on the *edge* meant a shared
  EXTI9_5 handler that serviced one of two lines never came back for the
  other, a one-byte-per-interrupt USART receive stalled, and enabling
  DIER.UIE or SPI TXEIE with the flag already set did nothing. A new
  peripheral that raises an interrupt should do the same: compute its line
  in one place, pend when it rises, register it as a level source.
- **Preemption compares *group* priority** (`AIRCR.PRIGROUP`), and the full
  priority only orders pending exceptions. PRIGROUP used to read back as 0,
  which made StdPeriph's `NVIC_Init` compute a negative shift and give every
  IRQ priority 0.
- **SVC is synchronous.** `_take_svc` takes it inside the interrupt hook
  (or escalates to HardFault with HFSR.FORCED when it cannot preempt), with
  PC already past the `svc`. Merely pending it let thread code run on for a
  chunk, so `svc; mov r1, r0` read the old r0. `take_exception` stacks
  `redirect_pc` when one is set, so an IRQ arriving on the same boundary
  returns *into* the SVC handler rather than skipping it.
- **FPCA** is cleared on entry and restored from `NOT EXC_RETURN[4]` on
  return (M4F only).

Verified Unicorn 2.1.4 behaviours this relies on: MSP/PSP bank correctly and
`SP` aliases the active one; VFP instructions execute regardless of `CPACR`
(so intercepting the SCS cannot break F4 float firmware); writing PC from a
hook takes effect; `emu_stop` + resume works.

### When a GenericPeripheral is not enough (`peripherals/misc.py`)

`GenericPeripheral` is storage seeded with SVD reset values, and its docstring
warns that firmware polling a status bit which never sets will spin forever.
That is not hypothetical.

`OtgFsGlobal` is the worked example. Every USB OTG driver opens with

```c
while (!(GRSTCTL & AHBIDL));   /* AHB master idle */
GRSTCTL |= CSRST;              /* core soft reset */
while (GRSTCTL & CSRST);       /* wait for it     */
```

and GRSTCTL's SVD reset value is `0x20000000` -- AHBIDL clear -- so the first
loop never ends. The model is two rules, both matching idle hardware: AHBIDL
always reads set, and the self-clearing reset/flush bits read back done.

**How to find the next one of these.** Profile MMIO over a window once the
board has gone quiet and group by peripheral. A stuck board shows a single
register being hammered and nothing else; a healthy one shows the
delay timer plus its keypad port. Compare against a board that does boot.

That procedure is now a command rather than a manual exercise:
`--mmio-profile [N]`, or `monitor profile on` / `monitor profile` from GDB, or
`target.profiling = True` and `target.mmio_profile()` from Python. See
`Emulator.mmio_profile_report`.

**The report names the code, not just the register.** Each row is followed by
the program counters that made the accesses, so "this board is hammering
SysTick's VAL" comes with "100% of it from 0x080012FC" and you can go and read
the loop. Without that the profile stops halfway and you bisect with
breakpoints -- which actively misleads when a SysTick handler runs so often that the PC at any stop is almost always the handler
rather than the code doing the polling.

Call sites are **sampled**, one access in `SITE_SAMPLE` (32), and the report
quotes shares rather than totals because that is what sampling leaves valid.
Reading PC on every access instead cost 2.3x on top of profiling -- 3.34 MIPS
down to 1.48 -- and bought nothing, since the question is which
sites dominate. Sampling costs about 8% (3.35 -> 3.07) and answers it just as
well. Two invalidation rules matter and mirror the
ones `trace_level` already has: turning profiling on **clears `_fast`**, since
the fast path returns before any counting happens, and while it is on nothing
is added to `_fast` at all. That is what makes the counts complete, and it is
why profiling costs throughput and is opt-in.

### The ones already found this way

Each of these was a guaranteed hang and is now modelled. They are worth
reading as a set, because the next one will look like them:

| Peripheral | The loop that never ended | The rule |
|---|---|---|
| `Dwt` (`coredebug.py`) | `while (DWT->CYCCNT - t0 < n)` | CYCCNT follows the virtual clock |
| `Itm` (`coredebug.py`) | `while (ITM->PORT[0] == 0)` | stimulus ports always read ready |
| `Rng` (`misc.py`) | `while (!(RNG->SR & DRDY))` | DRDY tracks CR.RNGEN |
| `Can` (`misc.py`) | `while (!(CAN->MSR & INAK))` | INAK/SLAK track INRQ/SLEEP |
| `Sdio` (`misc.py`) | `while (!(SDIO->STA & ...))` | a command timeout: no card |
| `Cryp` (`crypto.py`) | `while (!(SR & OFNE))` | real AES-128/192/256, ECB, CBC and CTR |
| `Hash` (`crypto.py`) | `while (!(SR & DCIS))` | a real digest via `hashlib` |
| `Adc` (`misc.py`) | `while (ADC->CR2 & CAL)` | F1's calibration bits self-clear |
| `I2c` (`i2c.py`) | `while (!I2C_CheckEvent(...))` | ADDR and TXE are set together |
| `I2c` (`i2c.py`) | `while (!(SR1 & RXNE))` after STOP | STOP defers until the byte is read |
| `SysTick` (`core.py`) | `do { cur = CVR; } while (cur == prev)` | CVR counts down every chunk |
| `RtcF1`/`RtcF4` (`misc.py`) | `while (counter == t0)` | the clock actually runs |
| `OtgFs` (`usb.py`) | `while (!(GRSTCTL & AHBIDL))` | idle master, self-clearing resets |

Note where the last two came from, because it is a different route to the same
place: not from a stuck board, but from reading `misc.py` against the reference
manual while writing firmware to drive it. Both were then *confirmed* by
backing the fix out and watching `tests/boards/bluepill/selftest_f1.yaml` hang --
which is the step that separates a real bug from a plausible-looking one.

The ADC one is worth a second look because it is the most ordinary code
imaginable. `CR2` was stored, as a register should be; the two bits that
happen to be self-clearing on F1 (`CAL`, `RSTCAL`) were not special-cased, and
every ST driver for the part opens by spinning on them. A peripheral being
*mostly* modelled is no protection -- `Adc` had per-channel readings and an
EOC flag and still could not get past calibration.

Three judgement calls in there worth not re-litigating:

- **`Rng.SR.DRDY` is gated on `RNGEN`**, not always set. Every driver enables
  the block before polling, and reporting a disabled peripheral as ready would
  hide a genuine firmware bug. The profiler is the tool if this ever bites.
- **`Sdio` answers with a timeout rather than success.** There is no SD card
  model, and a timeout is what hardware reports for an empty slot -- so every
  driver already handles it and reports "no card". Reading zero from `STA`
  instead is the thing that hangs.
- **`Hash` and `Cryp` both compute for real** (`peripherals/crypto.py`), for
  the same reason: firmware *branches* on the result. A wrong digest or a
  wrong plaintext produces a board that boots and then quietly refuses to
  work, which is a worse symptom than a hang. DES/3DES is the one thing left
  unimplemented, and it says so once.

The two RTCs count **seconds of virtual time**, derived from the instruction
clock and the nominal `hclk` rather than from `PRL`/`PREDIV`: firmware
programs those for a 1 Hz tick off a 32.768 kHz crystal essentially always,
and honouring them would mean modelling a crystal that does not exist here.
The F4 calendar goes through `datetime`, so month lengths and leap years come
out right, and reading `TR` latches the pair so a `TR`-then-`DR` read cannot
straddle midnight. The cost to know: a virtual second is `hclk` instructions,
so a board at 72 MHz spends 72 million of them per RTC tick. That is why
`selftest_f1.yaml` declares `hclk: 8000000` -- it is a real HSI configuration
*and* it makes the "wait for the counter to move" check affordable.

`Dwt` deliberately equates one virtual cycle with one instruction rather than
scaling by `hclk`, because SysTick and the timers already do, and a second
inconsistent notion of a cycle would be worse than a slightly wrong one.
Resolution is one chunk: `clock.cycles` only advances when the run loop pumps,
so a delay shorter than `--interrupt-period` overshoots. That is the same
bound interrupt latency has. It is read from the clock rather than ticked
because a delay loop reads CYCCNT thousands of times per chunk. Within a chunk
each read adds one (`Dwt.cyccnt(advance=True)`), dropped when the clock moves:
otherwise the stock "is it running?" check -- `CYCCNT = 0; nop; nop; if
(CYCCNT == 0)` -- reads zero and reports a dead counter. A read is itself an
instruction, so the nudge never runs ahead of the truth. `peek` does not count.

Two per-call costs worth not reintroducing: the panel stats `panel.snap` once at
start-up and after Save, never per redraw (on a network share the stat cost
about 2.6 ms); and `Lf125.t5577_apply` frames the downlink **incrementally** --
re-framing the whole edge history on every edge is O(E²).
`tests/test_performance_fixes.py` checks it edge by edge against the simple
algorithm.

### HASH (`peripherals/crypto.py`)

MD5, SHA-1, SHA-224 and SHA-256, checked against published vectors in
`tests/test_hang_peripherals.py`. Three things are easy to get wrong:

- **`ALGO` is `{CR[18], CR[7]}`**, two separate bits, not one contiguous
  field. The F405/F407 parts only have the low bit (MD5 and SHA-1); the
  F429-class parts use both.
- **`CR.DATATYPE` decides the byte order inside each word**, and the block is
  word-fed but hashes a byte stream. `10` -- swap bytes -- is what a
  little-endian core uses to hash memory in address order and is nearly
  always what firmware sets. Getting it wrong gives a digest that is wrong
  but *looks* fine, which is the whole failure mode this peripheral exists to
  avoid, so all four orderings are implemented including the bit-string one.
- **`HR` presents the digest big-endian, most significant word first**, which
  is what ST's own HAL byte-swaps back out. `HR[i]` is
  `int.from_bytes(digest[4i:4i+4], "big")` for every algorithm, MD5 included.

`STR.NBLW` counts valid *bits* of the final word. Hardware can hash a partial
byte; `hashlib` cannot, so a non-multiple of 8 warns loudly rather than
rounding, because a silently-wrong digest is exactly what this is trying not
to produce. HMAC mode is not implemented and says so once.

### USB OTG FS (`peripherals/usb.py`)

Device mode plus enough host to enumerate. Both halves are ours, so
**self-agreement is the standing risk**. The mitigation is where each side gets
its expectations, and it is the only thing making the tests worth anything:

- the device model follows **RM0090** -- the GRSTCTL handshake, the receive
  FIFO's packet-status encoding, DIEPTSIZ's packet arithmetic;
- the host and `tests/test_usb.py` follow **USB 2.0 chapter 9** -- descriptor
  layouts, the eight-byte first read, and `SET_ADDRESS` taking effect only
  after its status stage.

That last test is the sharpest one and worth keeping: adopting the address
early is invisible from the device's side and fails against any real host. It
also asserts the firmware *had queued its status reply* before checking the
address, because otherwise it would pass simply by looking too early.

Two structural notes. `OtgFs` owns the **whole aperture** (0x50000000 +
256 KB), not the four peripherals the SVD declares, because the FIFO windows
at 0x50001000 are in no SVD at all and the device registers are meaningless
without the core ones -- the same reasoning that gives `SystemControlSpace`
the whole SCS. `OTG_FS_HOST`/`DEVICE`/`PWRCLK` are in
`SVD_PERIPHERALS_TO_SKIP`. And it needs `snapshot_state`/`restore_state`
rather than `SNAPSHOT_CHILDREN`, because its state is a *list* of endpoints
plus a deque of packets; `TestSnapshotCompleteness` caught that immediately,
which is exactly what it is for.

Four handshakes a non-ST driver (TinyUSB's dwc2) spins on without a timeout
are modelled now: EPDIS disables and raises EPDISD; DCTL's SGINAK/SGONAK make
GINAKEFF/GONAKEFF effective; a completed OUT transfer clears EPENA and a data
endpoint NAKs until re-armed (`accepts_out`; the host's `bulk_out` waits, as
a real host retries); DIEPMSK/DOEPMSK/DAINTMSK gate IEPINT/OEPINT. D{I,O}EPTSIZ
**read back** counting down, from per-transfer counters -- the programmed
value is kept in `dieptsiz`/`doeptsiz` because the FIFO trim and
`in_packet_ready` work from it, and making those count down would have
reopened the two-producer bugs documented in `take_in`.

**SysTick's CVR is a down-counter and firmware times things with it.** It used
to be written only when the counter *wrapped*, so between wraps it read as a
constant -- and the common `delay_us` shape, `prev = CVR; do { cur = CVR; }
while (cur == prev);` accumulating `prev - cur`, never advanced. The value was
also stored in the scaled units `period()` works in, so with CLKSOURCE
selecting HCLK/8 it read 166,464 against a reload of 21,000: larger than RVR,
which a 24-bit down-counter cannot be, and enough to make `prev - cur`
meaningless. `_refresh_current` now runs on every tick and scales back into
RVR's units. Resolution is one chunk, the same bound `Dwt.CYCCNT` has.

A CVR-timed delay of half a second at 21 counts per microsecond costs about
84 million instructions at HCLK/8. A board that appears hung in a CVR loop is
worth checking against this arithmetic before assuming a bug.

**`systick_period` must stay longer than the chunk.** CVR only moves when the loop pumps, so a forced period at or
below `--interrupt-period` advances it a whole sweep between two reads: every
read returns the same value, `prev - cur` is zero forever, and the delay
cannot finish. `SysTick.tick` now warns once when `cycles >= period`, naming both
numbers and both ways to fix it, because the symptom is otherwise
indistinguishable from slow firmware.

### Test firmware, and why it beats poking registers from Python

`tools/armbuild.py` builds C with the toolchain in `compiler/`; the startup and
linker script live there because both fail *silently* if you get them wrong.
There are **two images, one per family**, and that split is not cosmetic: the
F1/F4 table above lists five subsystems with entirely separate
implementations, so an F4 image passing says nothing about F1.

- `tools/make_selftest_firmware.py` -> `tests/boards/f4discovery/selftest.yaml`.
  CRC, HASH, CRYP, RNG, DWT, bxCAN, TIM, SPI, I2C, DMA streams, SPI driven
  *by* DMA, USART, and SysTick/TIM2 interrupts with the vector table in RAM.
  `TestPeripheralSelfTest` runs its 35 checks in 162,000 instructions.
- `tools/make_f1_selftest_firmware.py` -> `tests/boards/bluepill/selftest_f1.yaml`.
  The ADC calibration sequence, GPIO's `CRL`/`CRH` and `BRR`, AFIO-muxed EXTI
  delivered through the NVIC, the RTC counter, DMA channels, and the flash
  controller's own CR bit numbering. `TestF1PeripheralSelfTest` runs it in
  8.1 million -- nearly all of that is the RTC check waiting out one virtual
  second at the 8 MHz the board file declares. It is also the one image that
  stores the way CMSIS does -- `strh` to `USART1->DR` with bytes waiting,
  `strb` to ICER and EXTI_PR -- which every `REG32` image was blind to; the
  pre-`peek` bus fails five of those six checks.

Both check against constants from the manuals, print a line per check over
semihosting and exit with the failure count.

Both images take **interrupts** in C, which is worth keeping: they relocate
the vector table into RAM, install handlers at run time, and wait on them
(EXTI0 twice on F1; SysTick and TIM2 on F4), so exception entry *and* return
are on the path with the compiler's own prologue and epilogue. Every other
interrupt test in the suite drives a hand-assembled snippet, and the two
run-loop bugs above were reachable only from a handler that *returns* while a
periodic source keeps firing.

This is a different kind of test from the rest of `tests/`, and the difference
keeps paying. Python tests exercise the registers *we thought* a driver uses;
C compiled against the real layout exercises the ones it does, in the order it
does. Real GDB found four bugs the suite's own RSP client missed; real newlib
found two the hand-rolled `bkpt` snippets missed.

`PATH_MAPS` in `armbuild.py` keeps the builder's directory out of the debug
info of the committed ELFs.

Two rules when adding a check:

- **Derive the expected value from the algorithm, never from the emulator.**
  A constant read out of the thing under test only proves it agrees with
  itself. Writing this, a guessed CRC-32 constant was wrong by an entire word
  and the independent calculation caught it immediately.
- **Keep the image committed.** `selftest.bin` and `.elf` are in the tree, so
  the test runs without the toolchain -- `compiler/` is gitignored.

**The third image tests an interaction, not a register.**
`tools/make_shell_firmware.py` -> `tests/boards/bluepill/shell.yaml` is a command
shell on USART1: it blocks in `while (!(SR & RXNE))`, echoes what it is given
and acts on it. What that adds over a board file's canned `input:` is the
*timing* -- an `input:` string is staged before the run, so it cannot tell a
console that delivers bytes from one that does not, because the bytes were
already there. Here every byte arrives mid-run through `Usart.push_rx`.

It is deliberately built with `prelude=False` and no `printf`: the self-test
images write over semihosting, which never goes near a UART, so a shell built
on them would leave the console empty. And the assertion that matters is
`led on`, which moves PC13 -- checking only for text in the transcript would
pass against a firmware that parroted its input back. See the console section
above for the three faults it found on its first run.

### CRYP and the AES in `peripherals/crypto.py`

Written here rather than added as a dependency: the options were a compiled
wheel (awkward on a network share) or another package, and neither is worth
it for one peripheral. FIPS-197 specifies it exactly and the tests check it
against Appendix C for all three key sizes.

The register detail worth knowing: **`K` fills from the top.** A 128-bit key
lives in `K2`/`K3`, not `K0`/`K1`, and reading them in the obvious order gives
a wrong key and so a wrong-but-plausible ciphertext. `CR.DATATYPE` orders
bytes within each word exactly as HASH's does.

Both blocks raise their interrupts now (HASH_RNG and CRYP, from the SVD) as
level sources: HASH's IMR against DINIS/DCIS -- DINIS is permanently set, so
DINIE alone holds the line up, as on silicon -- and CRYP's IMSCR against
RISR (input FIFO below four words, output waiting; both only with CRYPEN).
The masks used to be stored and ignored, so the HAL `_IT` flows waited
forever.

It is **not a security primitive** -- no constant-time anything -- and does not
need to be. It exists so emulated firmware that encrypts gets the bytes the
silicon would have given it.

### `wants_raw_access` is now real (`peripherals/bus.py`)

`Peripheral.wants_raw_access` was declared on the base class and set by FSMC,
but the bus never consulted it -- FSMC got raw access by virtue of its address
being in the external-memory window. ITM made the flag necessary: the *width*
of a store to a stimulus port is how many bytes it emits, and the bus's normal
path merges narrow writes into the containing 32-bit word, so `strb` of `'H'`
arrived as a 4-byte write and printed `H\0\0\0`.

The bus now checks the flag on both paths. Raw peripherals never enter
`_fast`, because what that cache stores is exactly the alignment arithmetic
being skipped. If you write a peripheral where access width carries meaning,
set the flag; otherwise leave it alone.

### Powering off (`emulator.py`, `config.py`)

Unicorn **halts a chunk on `wfi`/`wfe`**, returning with PC on the following
halfword and no interrupt callback. The run loop used to resume there, so
firmware that had shut itself down carried straight on and the panel never went
dark -- which is exactly what "the power button does nothing" looks like.

Two triggers, both declared under `peripherals.power`:

- **Standby** (`standby_is_off`, on by default): a `wfi` with `SCR.SLEEPDEEP`
  set. The SLEEPDEEP test comes first so the common path costs one attribute
  read per chunk; only then is the halfword behind PC read and compared against
  `WFI_T1`/`WFE_T1`.
- **`hold_pin`**: the self-latching supply on battery boards. It arms on the
  first write of `hold_level` and fires when the firmware lets go. Arming
  matters -- at reset the pin is merely unconfigured, not released.

`power_off()` stops the run with `StopReason.POWERED_OFF`; `power_on()` is a
*cold* start, since Standby wakes through the reset vector. With the GUI
attached, `run()` does not end on power-off: it holds in `serve_while_halted()`
showing a dark screen until Power is pressed.

Declare `hold_pin` only when the pin really is the latch: a display-enable
line that drops on an idle timeout would switch the board off every time the
screen dimmed. Standby needs no such guess.

### Snapshots (`snapshot.py`)

Restore is **into a live machine, not a reconstructed one**. The board is
built from its YAML exactly as normal and the snapshot is poured into the
existing objects, which is the whole reason peripheral state can be captured
generically: every object reference -- a peripheral's link to the NVIC, a GPIO
write callback, an open file handle -- is already correct and is never
touched. `apply()` therefore checks identity (mcu, family, svd, peripheral
names) and refuses a mismatch, because a half-and-half machine would be far
worse than an error.

What gets captured from each peripheral and device is every attribute that is
*plain data* -- scalars, and containers of scalars, depth-limited. Enums are
stored as their value and bounded deques keep their `maxlen`, both rebuilt
from the **live attribute's own type**, so the file never names a class to
import. Everything else is skipped.

**The consequence to know: state held inside a helper object is silently not
captured.** A class needs one of two things or its state is lost on restore:

- `SNAPSHOT_CHILDREN = ("core",)` makes the walk recurse into named helpers.
  This is the common shape -- a front-end holding a protocol interpreter --
  and is what `SpiDisplay`/`FsmcDisplay` use for their `DisplayCore`.
- `snapshot_state()` / `restore_state(data)` is the full hatch, used in
  preference to the generic walk. `SpiFlash` needs it because its image is up
  to 8 MB, so it carries the image only when `dirty` and an untouched chip is
  reloaded from its file at build time. `Mfrc522` needs it because the card in
  its field may not exist in the restored board at all -- `present_card()`
  constructs a `Picc` at run time, so restore has to be able to *create* one
  rather than refill it.

**`tests/test_tooling.py::TestSnapshotCompleteness` enforces this**, against a
synthetic board declaring one of every device type. That test
exists because the first version of this shipped silently dropping four
things: the card behind an `Mfrc522`, the `State` enum in the I2C bus, the
`DisplayCore`, and the receive deque of every byte-oriented peripheral. Each
presented as "the restore mostly worked", which is the hardest kind of bug to
notice. If it fails, the fix is one of the two mechanisms above -- or, if the
attribute really is a reference to shared structure rather than state, adding
it to that test's `SHARED` set.

**Framebuffer pixels are captured separately** (`capture_framebuffers`), and
the reason is the general lesson here: they are neither a peripheral nor a
device -- a display device pokes them as SPI or FSMC traffic arrives -- so the
walk over `machine.bus` and `machine.devices` never saw them.
`TestSnapshotCompleteness` passed throughout, because it checks that known
state is capturable, not that the machine is complete. Only saving, restoring
and comparing the picture finds that.

Untouched framebuffers are not carried, on `SpiFlash`'s reasoning: they can be
large.

**Coverage taken on the first run after a restore over-reports blocks**, because
Unicorn's translation cache is cold and hands back many small blocks where a
warm cache reports few large ones. Warm up once before measuring. Compare
restored boards by framebuffer hash and virtual clock, which are stable.

Three details that are easy to get wrong:

- **MMIO is excluded from the memory capture, not merely skipped for speed.**
  Reading it would run every peripheral's read handler, and handlers have side
  effects -- a FIFO pops, a status flag clears. Snapshotting a board must not
  change it.
- **`CONTROL` is restored before `MSP`/`PSP`**, since it selects which bank
  `SP` aliases. `BANKED_REGISTERS` is ordered for this and the ordering is
  load-bearing.
- **Dict keys survive as tuples.** Pin state is keyed `(port, pin)` throughout
  the GPIO layer, so `_plain` has a tagged form for tuple keys; a version that
  only allowed scalar keys silently dropped `GpioBus.forced` and `.names`.

The file is a zlib-compressed pickle read back through `_SafeUnpickler`, whose
`find_class` raises unconditionally. Since a snapshot only ever contains
builtin containers, that is both the strictest possible policy and a complete
one -- it means opening a snapshot cannot execute code, which a bare
`pickle.load` very much can.

### Semihosting (`semihosting.py`)

`BKPT 0xAB` is a semihosting call; every other immediate is firmware asking
for a debugger and still halts. Unicorn reports both through the same
interrupt hook with no immediate available, so `is_semihosting_call()` reads
the halfword back out of memory to tell them apart.

**The trap, which cost a debugging round here:** the hook reports PC sitting
*on* the `BKPT`, and resuming means moving past it -- but writing
`UC_ARM_REG_PC` from inside the hook drops the Thumb bit, so execution resumes
in ARM state and the next instruction decodes as garbage (`invalid instruction
at 0x08000406`, where 0x08000406 is a perfectly valid `movs`). The fix is to
use the same `nvic.redirect_pc` path exception entry uses: the run loop
restarts the chunk with `emu_start(pc | 1, ...)`, and the `| 1` is what
restores Thumb state. Any future out-of-band PC change should go the same way.

Host file access is refused by design -- only the `:tt` console and the
capability probe below open. And `SYS_TIME` reports virtual time, not the host
clock, because a firmware whose behaviour depends on when you ran it defeats
the point of emulating it.

**`:semihosting-features` is load-bearing, not decoration.** Newlib opens that
special file to ask what the host supports, and two things depend on the
answer:

- Without `SH_EXT_EXIT_EXTENDED`, newlib uses plain `SYS_EXIT`, which on a
  32-bit target has nowhere to put a status -- so every `exit(n)` arrives as
  0. This was live: the README used to claim newlib "uses SYS_EXIT_EXTENDED
  automatically", and it does not. It uses it when *told* it may.
- Without `SH_EXT_STDOUT_STDERR`, newlib never opens `:tt` a second time for
  stderr, so both streams land on one handle.

The probe is answered as a real file -- open, `SYS_FLEN`, `SYS_READ`, `SEEK`,
close -- and `SYS_ISTTY` must return **0** for it.

And the other side of `exit()`: a plain `SYS_EXIT` whose reason is anything
but ApplicationExit -- `abort()`, a failed `assert`, an older newlib's
`_exit(n != 0)` send ADP_Stopped_RunTimeError -- is exit code **1**, not 0.
It used to be 0, so an aborting self-test exited the CLI with success. Claiming it is a terminal
makes newlib treat it as an unbuffered stream and skip the read.

This was all found by building an actual firmware, not by reading the spec:
see `tools/make_semihosting_demo.py`. The mode-to-handle mapping the code
already had (`<4` stdin, `4-7` stdout, `>=8` stderr) turned out to be exactly
what newlib uses, but nothing had ever demonstrated that.

Two notes for anyone writing firmware to run here. `initialise_monitor_handles()`
must be called early -- rdimon's own crt0 does it, a hand-written startup does
not, and without it newlib writes everything to handle 0. And a hand-written
linker script must define `.init_array`/`.fini_array` and keep `.init`/`.fini`;
omitting them does not fail the link, it just makes `__libc_init_array` walk
garbage and execute it.

### Watchpoints (`emulator.py`)

GDB's `Z2`/`Z3`/`Z4` and `Target.watch_at`, implemented as Unicorn memory
hooks installed over the watched range only.

**The trap:** Unicorn's memory hooks fire *during* the access. Stopping there
leaves PC on the instruction that did it -- the store has committed, but it
has not retired -- so a naive resume re-executes it, trips the same watchpoint
again, and never moves. In GDB that looks like `continue` hanging on one line
forever. `_step_over_watchpoint()` runs exactly one instruction with
`_watch_armed` false before resuming normally; `step()` does the same, because
single-stepping out of a watchpoint stop has the identical problem.

The stop reply has to name the kind GDB *asked for* (`watch`/`rwatch`/
`awatch`), not the access that happened, or an `awatch` reported as `watch:`
is not matched against the watchpoint that caused it and GDB cannot print the
old and new values.

### Coverage (`coverage.py`)

Shares the one `UC_HOOK_BLOCK` with busy-loop detection rather than adding a
second hook. Note `_on_block` now records `_last_block` even when
`busy_loop_stop` is off, because `report_call_site()` prints it when a fault
follows a plain `bx` that left no LR.

Blocks are deduplicated by start address, keeping the largest size seen --
Unicorn can report a partial block when a chunk boundary cuts one short, and
the larger extent is the real one.

**The `.drcov` writer is constrained by two real parsers, and they disagree.**
Both were read at source and the rules are encoded in
`tests/test_coverage_format.py`; change the writer and read that file first.

| | Lighthouse (`reader/parsers/drcov.py`) | Cartographer (`CoverageFile.java`) |
|---|---|---|
| module row split | `", "` | `","`, then `.trim()` per field |
| base address | `int(data[1], 16)` | `parseUnsignedLong(trim minus "0x", 16)` |
| checksum/timestamp | read only when the row has exactly **7** fields | ignored |
| version | asserts 2 or 3 | any first line starting `drcov` |
| binary detection | peeks **9** bytes for `b"module id"` | peeks **6** for `"module"` |
| bad module id | not checked | block silently dropped |

Writing `", "`-separated rows with explicit `0x` on the hex fields satisfies
both. Seven fields is what puts Lighthouse on its checksum branch; with six it
reads field 4 as the path and the module is named `0x00000000`.

The check worth keeping is the one neither parser can make: **the block table
holds offsets from the module base, not absolute addresses.** A file full of
absolute addresses is structurally perfect -- both tools load it without
complaint and then highlight code hundreds of kilobytes from what ran. The old
test re-read our own bytes with our own assumptions and caught 1 of 5
deliberately introduced breakages; the current suite catches 5 of 5, including
that one.

### Timers: capture/compare and PWM (`peripherals/timer.py`)

Two bit layouts that are easy to get backwards, and that the tests caught:

- **`SR`/`DIER`/`EGR` put the update event at bit 0 and channel N at bit N.**
  `CC1IF` is bit 1, not bit 2. `_cc_bit()` is the one place this is encoded.
- **Each `CCMR` register describes two channels in eight bits each**, with
  `OCxM` at bits 6:4 of its half. The second channel of a register is eight
  bits up, not four.

A compare value greater than `ARR` never matches, which is worth preserving:
it is how firmware parks a channel.

PWM is reported, not simulated. `channel_pwm()` returns `(frequency, duty)`
and listeners registered with `add_channel_listener()` are told only when that
*changes*. Toggling a pin per tick would be meaningless -- one tick can
advance the counter by thousands of counts, so a PWM period is far shorter
than the interval between pumps and nothing downstream could reconstruct a
waveform by sampling it. A buzzer wants the frequency, and the frequency only
changes when firmware writes a register.

`build_timer` binds PWM-driven devices through `ctx.devices.find_all(name)`,
the same way `build_usart` and `build_spi` bind theirs -- which is another
reason external devices must exist before `finish_system()`.

### FSMC chip selects (`peripherals/fsmc.py`)

Bank 1 is the NOR/PSRAM bank and carries **four chip selects** 64 MB apart,
NE1..NE4, each with its own pin. Routing masked with `0xF0000000`, so every
chip select resolved to whatever single device was attached to bank 1. A panel
on NE4 was delivered to a device declared as `FSMC.BANK1`, and looked right
because nothing else was attached to disagree.

`FSMC.NE1`..`FSMC.NE4` now attach per chip select, and offsets are measured
from the chip select's own base, so a device on NE4 sees offset 0 at
0x6C000000. `FSMC.BANK1` is kept as a catch-all for the whole bank -- boards
that do not care keep working, and a named chip select wins over it.

Banks 2 and 3 are NAND and bank 4 is PC Card; those keep whole-bank
granularity because they have one chip select each.

### Address decoding (`peripherals/bus.py`)

Handles bit-banding, sub-word access and dispatch (memoising dict in front of a
bisect). Bit-band aliases a **byte**: `bit = (offset % 32) // 4`, range 0-7; the
bit position within the containing 32-bit register is `(target & 3) * 8 + bit`.
The peripheral alias routes back through the bus; the SRAM alias reads/writes
`uc` memory directly. A bit-band write must change one bit only (`v &= 1 <<
bit` clears every other).

Unmapped access maps a zero page on demand and retries, so execution survives
null-pointer bugs. `--strict-memory` faults instead.

**A narrow store is merged against `peek()`, never `read()`.** F1 CMSIS
declares USART/SPI/I2C registers `uint16_t`, so `USART1->DR = c` is a `strh`,
and the bus used to merge it by *reading* DR first -- popping a received byte
per transmitted one, clocking a phantom `0xFF` out of every I2C device, and
(via ICER) disabling every other interrupt in the word. `Peripheral.peek` is
the side-effect-free read and defaults to `read`; **any peripheral whose read
consumes something (a FIFO, a clear-on-read flag, a latch) must override it.**
Write-1-to-clear registers list their offsets in `W1C_OFFSETS` (or override
`merge_narrow`), because there the unwritten byte lanes must be zero, not the
current bits. The same `peek` serves `System.peek_memory`, which is what GDB's
`m` packet and `--watch` use: `uc.mem_read` over an `mmio_map` region runs the
read callbacks, so a debugger's peripheral view used to drain the USART.
Bit-band writes still read-modify-write through `read`, which is what the
hardware does. `tests/test_narrow_access.py` drives real Thumb stores.

**The profiler resolves aliases to their target register.** `describe` and the
per-peripheral tally both follow `bitband_decode`, so an alias reads as
`peri=GPIOB reg=ODR bit=8 (bit-band 0x424082a0)` and counts towards GPIOB.
Before that it was `????`, which splits a port's traffic and hides the larger
part -- in a report whose whole job is naming what a stuck board is hammering. Note the bit
reported is its position in the containing 32-bit register,
`(byte_addr & 3) * 8 + bit`, not its position in the aliased byte; the latter
names a plausible register and the wrong bit, which is worse than `????`.

**The decode is cached.** A three-instruction busy-wait on a timer flag is one
MMIO access every 3.3 instructions, so `read()` keeps `self._fast`, mapping
address -> `(peripheral, offset, shift)`: the bit-band test, bisect lookup and
alignment maths happen once per address. It was worth +62% to +86% on MMIO-bound
firmware and nothing on a board that does little MMIO.

Two invalidations are mandatory and easy to forget. `trace_level` is a property
whose setter clears `_fast`, or an address cached before `-vvv` would silently
bypass the trace; and `add()` clears both caches, since a new peripheral can
change what an address resolves to. Traced addresses are never cached at all.
The dict is bounded at 65536 like `_cache`.

`--busy-loop-stop` ignores blocks executed inside a handler (`nvic.stack`
non-empty). Without that, a running SysTick resets the counter every ~4k
instructions and the detector never fires on realistic firmware.

## Testing notes

`pytest` runs with `-p no:faulthandler` (set in `pyproject.toml`). Unicorn's
Windows allocator raises one **handled** first-chance access violation per
`uc_mem_map()`; the faulthandler plugin prints these as fatal crash dumps and
buries real failures. Do not re-enable it.

The suite's wall time swings widely with the tree on a network share, because the
slowest tests do file and subprocess I/O across it (`test_symbols.py` shells out
to `arm-none-eabi-gcc` to build a real ELF). Do not read anything into a single
timing here. A real regression looks like `--durations` naming one test class
that dominates the run, not like everything being slower; that is exactly how
the `EmulatorFormatter` leak below was eventually found.

`conftest.py` restores the root logger's handlers after **every** test
(`_isolate_root_logging`). `cli.main` installs a console handler whose
`EmulatorFormatter` holds the emulator it was built for, and nothing removes it
afterwards; left in place it formats every later record against a Unicorn
instance that has been finished with. That read raises, and the raise costs
around 40 ms once a process has built a few emulators, so any test that logs
in a loop grinds. It cost the suite 230 of its 340 seconds and presented as
"the tests got slow", not as a logging bug -- the tests responsible ran in 9.8s
in isolation. `EmulatorFormatter` now also gives up after one failed read
(`_pc_unavailable`), which is the half of the fix that matters outside pytest.

`stm32emu/pygame_compat.py` exists because pygame can fail to import when
the venv lives on a network share. Depending on the launcher (console-script
shim, `uv run`, pytest, cmd.exe vs PowerShell) Windows may resolve part of
the installation through the extended-length form `\\?\UNC\host\...`,
which the DLL loader rejects: SDL2.dll fails with WinError 87 and the import
dies with "DLL load failed while importing base". The forms can be mixed in
one process, so there is nothing reliable to test up front -- `load_pygame()`
therefore tries the plain import and only preloads the bundled DLLs by their
ordinary path if that fails. Import pygame through `load_pygame()`, never
directly, and note `conftest.py` calls `preload_dlls()` so test modules can
`import pygame` at module scope.

`conftest.py` provides `make_target` (assembles a Thumb snippet at `CODE_BASE =
0x08000400`, writes a vector table, optional `handlers={exception_number: src}`)
and `assemble`. Snippets end in `b .` and run via `run_until_halt`.

Gotchas that have already cost time:

- `UC_ARM_REG_PC` is **11**, not 15 (15 is `D1`). Use `target.reg("pc")`.
- A Thumb `cmp` immediate only reaches **255**. A test snippet comparing
  against a larger constant needs `ldr rN, =value` first; keystone's error is
  just "Invalid operand".
- `run_until_halt` stops on busy-loop detection at ~20k repeats of one block,
  so a test that needs a *duration* (a buzzer tone must exceed a millisecond
  of virtual time, i.e. 72,000 cycles) has to call `target.run()` with an
  instruction budget instead.
- Addresses in `0x40000000`–`0xB0000000`, `0x22000000`–`0x24000000` and
  `0xE0000000`–`0xE1000000` are MMIO-mapped, so they are *not* unmapped. For a
  genuinely unmapped address use something like `0xC0000000`.
- RSP register numbers in `p`/`P` packets are **hex**.

Booting a large UI can take 100 million instructions before anything is drawn,
so a key pressed early looks like a dead button. Two independent signals say
whether a press landed: a changed framebuffer hash means the UI repainted,
while coverage proves the firmware ran the handler even when it did not.

The smoke test is to run the demo boards end to end:

```bash
uv run stm32emu run tests/boards/bluepill/board.yaml -b -n 2000000
uv run stm32emu run tests/boards/f4discovery/board.yaml --no-window -n 5000000
```

For "emulator bug or image bug?", transcribe the routine in question into an
independent implementation that shares no code with the emulator and compare
the two over the raw image.

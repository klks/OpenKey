# SPDX-License-Identifier: GPL-3.0-or-later
"""Breakpoints, and the button API a script drives the board through.

Both exist to be used from three places: the GUI, a GDB client, and a plain
Python harness. These cover the harness path, which is the one an automated
caller uses and the one with no human to notice when it silently does nothing.
"""

from __future__ import annotations

import pytest
from conftest import CODE_BASE, run_until_halt

from stm32emu.emulator import StopReason
from stm32emu.symbols import Symbols

SNIPPET = """
    movs r0, #1
    movs r1, #2
    movs r2, #3
    movs r3, #4
    b .
"""


class TestBreakpointDuringInterrupt:
    """A breakpoint that coincides with an interrupt.

    The run loop applies `nvic.redirect_pc` and `continue`s, which used to
    skip the debugger handoff further down. The next iteration's top-of-loop
    `if self._stop_requested: break` then ended the run instead of halting --
    so with a debugger attached, a breakpoint that happened to land in the
    same chunk as a SysTick killed the session. Real GDB against firmware with
    a running SysTick hit it every time; every test here used a snippet with
    no interrupts and never did.
    """

    SOURCE = """
        movs r0, #0
    loop:
        adds r0, r0, #1
        b    loop
    """
    #: Records that it ran in RAM, not in a register: r0-r3 are part of the
    #: exception frame, so the return would restore them and erase the proof.
    RAN = 0x2000_0200
    HANDLER = """
        movs r1, #1
        ldr  r2, =0x20000200
        str  r1, [r2]
        bx   lr
    """
    #: SysTick. Pended by hand rather than left to timing: the collision has
    #: to happen on the *first* breakpoint hit or the test proves nothing,
    #: and a free-running SysTick would not fire that early.
    EXC_SYSTICK = 15

    class FakeDebugger:
        """Stands in for the GDB stub, so the run loop takes the handoff path.

        Without something here `handler is None` and the run simply ends at
        the breakpoint, which is the documented no-debugger behaviour and
        hides the bug entirely.
        """

        detached = False

        def __init__(self):
            self.halts = 0
            self.pc_when_halted = []
            self.emulator = None

        def poll(self):
            """Called from the pump every chunk; a real stub reads its socket."""

        def serve_while_halted(self):
            self.halts += 1
            self.pc_when_halted.append(self.emulator.reg("pc"))
            return True                       # "GDB said continue"

    def _target(self, make_target):
        target = make_target(source=self.SOURCE, handlers={15: self.HANDLER})
        target.reset()
        return target

    def _attach(self, target):
        debugger = self.FakeDebugger()
        debugger.emulator = target.system
        target.emulator.gdb = debugger
        return debugger

    def test_the_debugger_is_handed_control(self, make_target):
        """The bug: the run loop applied `nvic.redirect_pc` and `continue`d,
        skipping the handoff, and the next iteration ended the run. With a
        debugger attached that killed the session outright."""
        target = self._target(make_target)
        debugger = self._attach(target)
        target.break_at(CODE_BASE + 2)
        target.machine.nvic.pend(self.EXC_SYSTICK)

        target.run(max_instructions=5_000, interrupt_period=2000)
        assert debugger.halts >= 1, (
            "the breakpoint coincided with an interrupt and the debugger was "
            "never given control -- the session would have died here"
        )

    def test_the_halt_reports_the_breakpoint_not_the_handler(self, make_target):
        """A debug halt outranks interrupt delivery, as on real hardware.

        Otherwise GDB says "breakpoint" and shows the SysTick handler's
        address, which reads as the breakpoint firing where it was never set.
        """
        target = self._target(make_target)
        debugger = self._attach(target)
        target.break_at(CODE_BASE + 2)
        target.machine.nvic.pend(self.EXC_SYSTICK)

        target.run(max_instructions=5_000, interrupt_period=2000)
        assert debugger.pc_when_halted, "never halted"
        assert debugger.pc_when_halted[0] == CODE_BASE + 2, (
            f"halted at 0x{debugger.pc_when_halted[0]:08x}, which is the "
            f"exception handler rather than the breakpoint"
        )

    def test_the_deferred_interrupt_is_not_lost(self, make_target):
        """Held back while halted, delivered once the run resumes."""
        target = self._target(make_target)
        self._attach(target)
        target.break_at(CODE_BASE + 2)
        target.machine.nvic.pend(self.EXC_SYSTICK)
        target.run(max_instructions=5_000, interrupt_period=2000)

        target.clear_breaks()
        target.emulator.gdb = None
        target.run(max_instructions=target.stats.instructions + 20_000,
                   interrupt_period=64)
        assert target.read_u32(self.RAN) == 1, "the handler never ran"

    def test_a_stop_with_a_redirected_pc_still_hands_off(self, make_target):
        """The other way `redirect_pc` and a debugger stop coincide.

        Interrupt *entry* can no longer collide with a halt -- the pump defers
        it -- but an exception *return* is raised from inside the chunk, so a
        watchpoint that fires on the same instruction leaves both set. The
        handoff has to survive that too, which is why the run loop writes the
        redirected PC back and falls through rather than restarting the chunk.
        """
        target = self._target(make_target)
        debugger = self._attach(target)
        fired = []

        def meddle():
            if fired:
                return
            fired.append(True)
            target.machine.nvic.redirect_pc = CODE_BASE + 2
            target.emulator.request_stop(StopReason.GDB)

        target.emulator.pump_callbacks.append(meddle)
        target.run(max_instructions=20_000, interrupt_period=2000)

        assert debugger.halts >= 1, "the redirect swallowed the debugger stop"
        assert debugger.pc_when_halted[0] == CODE_BASE + 2, (
            "the debugger saw a stale PC: the redirect was applied to the "
            "loop's local variable but never written back to the register file"
        )

    def test_without_a_debugger_the_run_still_ends_at_the_breakpoint(self, make_target):
        """The no-debugger behaviour is unchanged: stop, and say where."""
        target = self._target(make_target)
        target.break_at(CODE_BASE + 2)
        target.machine.nvic.pend(self.EXC_SYSTICK)
        stats = target.run(max_instructions=5_000, interrupt_period=2000)
        assert stats.stop_reason == StopReason.GDB
        assert target.stopped_at_breakpoint == CODE_BASE + 2


class TestEmulatorBreakpoints:
    @pytest.fixture
    def target(self, make_target):
        return make_target(source=SNIPPET)

    def test_setting_one_installs_a_RANGED_hook_not_the_global_one(self, target):
        """*** THE GLOBAL HOOK COSTS 43x AND A BREAKPOINT MUST NOT ASK FOR IT.
        *** Measured over 40 M instructions: 82.3 Minstr/s
        with no hooks, 1.9 with one GLOBAL UC_HOOK_CODE, 44.9 with one scoped
        to the breakpoint's own address.  This test is the whole point of
        _sync_breakpoint_hooks, so it asserts the absence as loudly as the
        presence."""
        assert target.emulator._code_hook is None
        assert target.emulator._bp_hooks == {}
        target.emulator.set_breakpoint(CODE_BASE + 2)
        assert target.emulator._code_hook is None, "no GLOBAL hook"
        assert set(target.emulator._bp_hooks) == {CODE_BASE + 2}

    def test_clearing_the_last_one_removes_its_hook(self, target):
        """Handed back rather than left installed for the session."""
        target.emulator.set_breakpoint(CODE_BASE + 2)
        target.emulator.clear_breakpoint(CODE_BASE + 2)
        assert target.emulator._bp_hooks == {}

    def test_each_breakpoint_keeps_its_own_hook(self, target):
        target.emulator.set_breakpoint(CODE_BASE + 2)
        target.emulator.set_breakpoint(CODE_BASE + 4)
        assert set(target.emulator._bp_hooks) == {CODE_BASE + 2, CODE_BASE + 4}
        target.emulator.clear_breakpoint(CODE_BASE + 2)
        assert set(target.emulator._bp_hooks) == {CODE_BASE + 4}

    def test_the_global_hook_takes_over_and_hands_back(self, target):
        """Both firing for one address would call `_on_instruction` twice, and
        the second call would consume the `_skip_hook_at` exemption the first
        just cleared - the "continue never leaves the line" bug.  So the ranged
        hooks come out while the global one is up, and go back afterwards."""
        target.emulator.set_breakpoint(CODE_BASE + 2)
        assert set(target.emulator._bp_hooks) == {CODE_BASE + 2}
        target.emulator.enable_code_hook()
        assert target.emulator._bp_hooks == {}, "ranged hooks stand down"
        target.emulator.disable_code_hook()
        assert target.emulator._code_hook is None
        assert set(target.emulator._bp_hooks) == {CODE_BASE + 2}, "and return"

    def test_the_thumb_bit_is_not_part_of_the_address(self, target):
        target.emulator.set_breakpoint(CODE_BASE + 3)
        assert (CODE_BASE + 2) in target.emulator.breakpoints

    def test_toggle_reports_the_new_state(self, target):
        assert target.emulator.toggle_breakpoint(CODE_BASE) is True
        assert target.emulator.toggle_breakpoint(CODE_BASE) is False

    def test_execution_stops_on_it(self, target):
        target.emulator.set_breakpoint(CODE_BASE + 4)
        run_until_halt(target)
        assert target.reg("pc") == CODE_BASE + 4
        assert target.reg("r1") == 2, "the instruction before it ran"
        assert target.reg("r2") == 0, "the one at the breakpoint did not"

    def test_it_records_which_breakpoint_stopped_the_run(self, target):
        target.emulator.set_breakpoint(CODE_BASE + 4)
        run_until_halt(target)
        assert target.emulator.last_breakpoint == CODE_BASE + 4


class TestHarnessApi:
    @pytest.fixture
    def target(self, make_target):
        target = make_target(source=SNIPPET)
        target.emulator.symbols = Symbols({
            CODE_BASE: "app_main", CODE_BASE + 4: "third_move",
        })
        return target

    def test_break_at_an_address(self, target):
        target.break_at(CODE_BASE + 4)
        assert (CODE_BASE + 4) in target.breakpoints

    def test_break_at_a_symbol_name(self, target):
        target.break_at("third_move")
        assert (CODE_BASE + 4) in target.breakpoints

    def test_break_at_a_hex_string(self, target):
        target.break_at(hex(CODE_BASE + 4))
        assert (CODE_BASE + 4) in target.breakpoints

    def test_an_unknown_symbol_raises_rather_than_doing_nothing(self, target):
        """Silently setting no breakpoint would let the run sail past."""
        with pytest.raises(KeyError):
            target.break_at("no_such_function")

    def test_the_error_suggests_near_misses(self, target):
        with pytest.raises(KeyError, match="third_move"):
            target.break_at("third_")

    def test_run_to_reports_arrival(self, target):
        assert target.run_to("third_move", max_instructions=1000) is True
        assert target.reg("pc") == CODE_BASE + 4

    def test_run_to_reports_a_miss(self, target):
        """A budget that runs out is False, not an exception -- the caller
        usually wants to look at where it actually got to."""
        target.emulator.symbols.add(0x0800_0800, "never_reached")
        assert target.run_to("never_reached", max_instructions=500) is False

    def test_run_to_does_not_leave_its_breakpoint_behind(self, target):
        target.run_to("third_move", max_instructions=1000)
        assert not target.breakpoints

    def test_run_to_keeps_a_breakpoint_that_was_already_there(self, target):
        target.break_at("third_move")
        target.run_to("third_move", max_instructions=1000)
        assert (CODE_BASE + 4) in target.breakpoints

    def test_clear_breaks_removes_everything(self, target):
        target.break_at(CODE_BASE)
        target.break_at(CODE_BASE + 4)
        target.clear_breaks()
        assert not target.breakpoints

    def test_symbol_helpers(self, target):
        assert target.symbol(CODE_BASE + 2) == "app_main+0x2"
        assert target.where(CODE_BASE) == f"0x{CODE_BASE:08x} (app_main)"


class TestButtonApi:
    """A script should be able to press what the panel shows, by label."""

    @pytest.fixture
    def target(self, make_target):
        return make_target(
            mcu="stm32f401rc",
            source="b .",
            peripherals={"pins": [{"pin": "PA0", "name": "PWR_BTN"}]},
            devices={
                "keypad": [{
                    "name": "keypad",
                    "lines": ["PC13", "PC14"],
                    "layout": [["PA0", 1], [2, None]],
                    "keys": [
                        {"key": 1, "drive": "PC13", "sense": "PC14", "name": "OK"},
                        {"key": 2, "ground": "PC13", "name": "back"},
                    ],
                }],
            },
        )

    def test_it_lists_both_kinds_of_button(self, target):
        buttons = target.buttons
        assert buttons["OK"] == "key"
        assert buttons["back"] == "key"
        assert buttons["PWR_BTN"] == "pin", "the wired power key counts too"

    def test_pressing_a_matrix_key(self, target):
        target.press("OK")
        assert target.keypad().pressed == 1

    def test_pressing_a_wired_pin(self, target):
        assert target.pin("PA0") is False
        target.press("PWR_BTN")
        assert target.pin("PA0") is True

    def test_release_lets_go_of_everything(self, target):
        target.press("PWR_BTN")
        target.press("OK")
        target.release()
        assert target.pin("PA0") is False
        assert target.keypad().pressed is None

    def test_an_unknown_button_lists_the_real_ones(self, target):
        with pytest.raises(KeyError, match="OK"):
            target.press("NOPE")

    def test_tap_presses_and_releases(self, target):
        target.tap("PWR_BTN", hold=20_000, settle=20_000)
        assert target.pin("PA0") is False, "released again afterwards"
        assert target.emulator.stats.instructions > 0, "and time passed"


class TestInterruptsAcrossRunBoundaries:
    """Two run-loop bugs, both of which silently stop a board taking
    interrupts and neither of which reports anything.

    They were found by making the self-test firmware wait on a SysTick from C
    and watching it never get there, while `exceptions_taken` climbed the
    whole time. Nothing in the suite had combined a *periodic* interrupt with
    a handler that returns; the snippets here do exactly that and nothing
    else.
    """

    SOURCE = """
        movs r0, #0
        ldr  r4, =0x20000300
    loop:
        adds r0, r0, #1
        str  r0, [r4]
        b    loop
    """
    #: Thread-mode progress counter. In RAM because r0-r3 are restored by the
    #: exception return, so a register would prove nothing.
    PROGRESS = 0x2000_0300
    #: Handler counter, and a handler that *returns* -- which is the half
    #: that matters. One that spins hides both bugs.
    COUNT = 0x2000_0304
    HANDLER = """
        ldr  r2, =0x20000304
        ldr  r1, [r2]
        adds r1, r1, #1
        str  r1, [r2]
        bx   lr
    """
    EXC_SYSTICK = 15

    def _target(self, make_target):
        target = make_target(source=self.SOURCE, handlers={15: self.HANDLER})
        target.reset()
        return target

    def test_a_stop_on_an_exception_entry_leaves_pc_in_the_handler(self, make_target):
        """The register file must agree with the exception the NVIC took.

        The budget is checked at the top of the loop, so a chunk that ends
        exactly on the limit *and* takes an exception used to leave the
        handler's address in a local variable and nowhere else. The next
        run() then resumed in the interrupted code with the frame stacked and
        the exception still active -- which blocks every exception of equal or
        lower priority for the rest of the session.
        """
        target = self._target(make_target)
        target.machine.nvic.pend(self.EXC_SYSTICK)
        # A budget that is an exact multiple of the chunk is what makes the
        # stop land on the boundary where the exception is delivered.
        target.run(max_instructions=2_000, interrupt_period=2_000)

        nvic = target.machine.nvic
        if not nvic.stack:
            pytest.skip("the exception was not delivered on the boundary")
        handler = target.read_u32(nvic.vtor + 4 * self.EXC_SYSTICK) & ~1
        assert target.reg("pc") & ~1 == handler, (
            "stopped with an exception active but PC left in the interrupted "
            "code -- the next run() would resume there and never return from "
            "the exception"
        )

    def test_the_handler_still_completes_after_a_run_boundary(self, make_target):
        """The consequence, end to end: run, stop mid-entry, run again."""
        target = self._target(make_target)
        target.machine.nvic.pend(self.EXC_SYSTICK)
        target.run(max_instructions=2_000, interrupt_period=2_000)
        target.run(max_instructions=20_000, interrupt_period=2_000)

        assert target.read_u32(self.COUNT) >= 1, "the handler never ran"
        assert not target.machine.nvic.stack, (
            "the exception is still active -- nothing else will ever be "
            "delivered"
        )

    def test_thread_mode_progresses_under_a_fast_interrupt(self, make_target):
        """The starvation bug, which needs no run boundary at all.

        An exception return ends its chunk after a handful of instructions,
        and the full chunk was charged to the clock anyway. With SysTick's
        period near the chunk size that pended the next tick immediately, so
        it was taken before a single thread instruction could run: the core
        ping-ponged between the handler and its own return address, forever,
        while `exceptions_taken` climbed and the firmware sat still.
        """
        target = self._target(make_target)
        systick = target.machine.systick
        systick.forced_period = 64          # far shorter than the chunk
        systick.ctrl = 0b111                # ENABLE | TICKINT | CLKSOURCE

        # Progress is measured as a *delta* after the interrupts are already
        # running. The first chunk always completes 2000 thread instructions
        # before anything is delivered, so an absolute count passes even with
        # the bug -- the first version of this test did exactly that.
        target.run(max_instructions=20_000, interrupt_period=2_000)
        settled = target.read_u32(self.PROGRESS)
        target.run(max_instructions=200_000, interrupt_period=2_000)

        assert target.read_u32(self.COUNT) > 1, "SysTick never fired at all"
        assert target.read_u32(self.PROGRESS) - settled > 1_000, (
            "thread mode stopped advancing once interrupts were firing -- "
            "the handler and its return address are ping-ponging"
        )

    def test_a_tail_chained_exception_returns_to_the_thread(self, make_target):
        """Two exceptions pending at once: the second is taken in the same
        pump the first returns in.

        `take_exception` stacks the PC it reads out of the register file, so
        the returning exception's out-of-band PC has to be landed there first
        or the second frame carries an address inside the handler. Returning
        from it then jumps back into the handler with a stale LR, and thread
        mode is never reached again.
        """
        target = make_target(
            source=self.SOURCE,
            handlers={15: self.HANDLER, 16: self.HANDLER},
        )
        target.reset()
        target.write_u32(0xE000_E100, 1)    # NVIC_ISER0: IRQ0 is exception 16
        target.machine.nvic.pend(15)
        target.machine.nvic.pend(16)

        target.run(max_instructions=40_000, interrupt_period=2_000)

        assert target.read_u32(self.COUNT) == 2, "both handlers should run once"
        assert not target.machine.nvic.stack, "an exception is still active"
        progress = target.read_u32(self.PROGRESS)
        target.run(max_instructions=80_000, interrupt_period=2_000)
        assert target.read_u32(self.PROGRESS) > progress, (
            "thread mode never resumed after the tail-chained pair"
        )


class TestResumingFromAHalt:
    """Getting *off* the instruction a debugger halted on.

    `UC_HOOK_CODE` fires before an instruction executes, so a resume from a
    halt at address X sees X again. Two bugs followed, and the second had been
    there since single-stepping was written:

    * a breakpoint reported itself again, so `continue` never left the line;
    * single-stepping stopped before X ran, so `stepi` never advanced at all.

    Both were invisible here because the suite's own RSP tests assert that a
    stop reply *arrives* and that `single_step` is set -- not that the machine
    moved. Real GDB shows five `stepi`s reporting the same line and the same
    PC, which is unmistakable.
    """

    SNIPPET = """
        movs r0, #0
    loop:
        adds r0, r0, #1
        adds r0, r0, #1
        b    loop
    """
    BREAKPOINT = CODE_BASE + 2

    class FakeDebugger:
        """What the stub does on `c` and `s`: set the flag, return True."""

        detached = False

        def __init__(self, emulator, step: bool):
            self.emulator = emulator
            self.step = step
            self.stops: list[tuple[int, int]] = []

        def poll(self):
            pass

        def serve_while_halted(self):
            system = self.emulator.system
            self.stops.append((system.reg("pc"), system.reg("r0")))
            self.emulator.single_step = self.step
            return True

    def _drive(self, make_target, step: bool):
        target = make_target(source=self.SNIPPET)
        target.reset()
        debugger = self.FakeDebugger(target.emulator, step)
        target.emulator.gdb = debugger
        target.break_at(self.BREAKPOINT)
        target.run(max_instructions=200, interrupt_period=64)
        return debugger.stops

    def test_stepping_advances_one_instruction_at_a_time(self, make_target):
        stops = self._drive(make_target, step=True)
        assert len(stops) >= 3, "the debugger was never given control"
        pcs = [pc for pc, _ in stops[:3]]
        assert pcs == [self.BREAKPOINT, self.BREAKPOINT + 2, self.BREAKPOINT + 4], (
            f"stepi did not move: {[hex(p) for p in pcs]}"
        )
        assert [r0 for _, r0 in stops[:3]] == [0, 1, 2], (
            "the instruction stepped over did not execute"
        )

    def test_continue_gets_past_the_breakpoint(self, make_target):
        stops = self._drive(make_target, step=False)
        assert len(stops) >= 3
        assert all(pc == self.BREAKPOINT for pc, _ in stops[:3]), (
            "should stop at the same breakpoint each time round the loop"
        )
        # Two `adds` per iteration, so the loop is genuinely running.
        assert [r0 for _, r0 in stops[:3]] == [0, 2, 4]

    def test_run_after_a_breakpoint_stop_makes_progress(self, make_target):
        """The harness rhythm, with no debugger attached at all: run_to()
        something, look around, run() again."""
        target = make_target(source=self.SNIPPET)
        target.reset()
        target.break_at(self.BREAKPOINT)
        target.run(max_instructions=200, interrupt_period=64)
        first = target.reg("r0")
        target.run(max_instructions=400, interrupt_period=64)
        assert target.reg("pc") == self.BREAKPOINT, "should stop there again"
        assert target.reg("r0") > first, "the second run executed nothing"

    def test_a_fresh_run_still_stops_at_a_breakpoint_on_the_first_pc(self, make_target):
        """The skip must not swallow a breakpoint nobody has stopped on yet."""
        target = make_target(source=self.SNIPPET)
        target.reset()
        target.break_at(CODE_BASE)          # the very first instruction
        target.run(max_instructions=200, interrupt_period=64)
        assert target.reg("pc") == CODE_BASE
        assert target.emulator.last_breakpoint == CODE_BASE

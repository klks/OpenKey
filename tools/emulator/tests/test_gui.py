# SPDX-License-Identifier: GPL-3.0-or-later
"""The interactive panel, driven headlessly through SDL's dummy video driver."""

from __future__ import annotations

import os

import pytest

# Must be set before pygame is imported: SDL picks its video driver at import
# time, and on Windows initialising a real one here fails outright.
os.environ.setdefault("SDL_VIDEODRIVER", "dummy")

pygame = pytest.importorskip("pygame")


@pytest.fixture(autouse=True)
def headless():
    """Render to nothing, so these run without a display."""
    yield
    try:
        pygame.display.quit()
    except Exception:
        pass


@pytest.fixture
def gui_target(make_target):
    from stm32emu.gui import attach_gui

    target = make_target(
        mcu="stm32f401rc",
        source="""
            movs r0, #1
            movs r1, #2
            movs r2, #3
            b .
        """,
        framebuffers=[{"name": "LCD", "width": 64, "height": 48, "mode": "rgb565"}],
        peripherals={"pins": [{"pin": "PC13", "name": "LED"}, {"pin": "PB1", "name": "CS"}]},
        devices={
            "keypad": [{"name": "keypad", "lines": ["PC13", "PC14"],
                        "keys": [{"key": 1, "drive": "PC13", "sense": "PC14"},
                                 {"key": 2, "ground": "PC13", "name": "power"}]}],
            "mfrc522": [{"peripheral": "SPI2", "name": "PCD1", "cs_pin": "PB10",
                         "uid": "04a1b2c3"}],
        },
    )
    target.reset()
    gui = attach_gui(target.emulator, target.framebuffers)
    yield target, gui
    gui.close()


class TestConstruction:
    def test_panel_is_built_from_the_board(self, gui_target):
        target, gui = gui_target
        assert gui.size[0] > 0 and gui.size[1] > 0
        assert len(gui.keypads) == 1
        assert len(gui.pcds) == 1
        # Named pins from config become the GPIO readout.
        assert {name for _, name in gui._named_pins} == {"LED", "CS"}

    def test_it_takes_over_the_framebuffer_windows(self, make_target):
        """The panel owns the display; per-framebuffer windows must be off."""
        from stm32emu.gui import attach_gui

        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            framebuffers=[{"name": "LCD", "width": 32, "height": 32, "window": True}],
        )
        gui = attach_gui(target.emulator, target.framebuffers)
        assert target.framebuffers.require("LCD").config.window is False
        assert target.framebuffers.windows == []
        gui.close()

    def test_registers_itself_with_the_emulator(self, gui_target):
        target, gui = gui_target
        assert target.emulator.gui is gui


class TestRendering:
    def test_draw_produces_buttons(self, gui_target):
        _, gui = gui_target
        gui.draw()
        labels = [b.label for b in gui._buttons]
        assert "Step" in labels and "Quit" in labels
        assert "1" in labels and "power" in labels, "keypad keys are buttons"
        assert any("card" in label for label in labels), "card control present"

    def test_draw_is_safe_before_any_execution(self, gui_target):
        _, gui = gui_target
        gui.draw()          # must not raise with a pristine machine

    def test_draw_survives_an_unreadable_pc(self, gui_target):
        target, gui = gui_target
        target.set_reg("pc", 0xC000_0000)     # nothing mapped there
        gui.draw()                            # disassembly must degrade, not raise

    def test_log_tail_captures_records(self, gui_target):
        import logging

        _, gui = gui_target
        logging.getLogger("stm32emu.test").warning("a distinctive message")
        assert any("distinctive" in m for _, m in gui._log.records)


class TestWatchpointPanel:
    """Watchpoints alongside the breakpoint list.

    There is no click-to-add: a watchpoint needs an address and the panel has
    no text field. The panel's job is showing what is set, clearing it, and
    above all saying which one just fired.
    """

    def test_it_says_how_to_set_one_when_empty(self, gui_target):
        _, gui = gui_target
        gui.draw()
        assert gui.emulator.watchpoints == []
        gui.draw()          # the empty state must render without raising

    def test_each_watchpoint_gets_a_remove_button(self, gui_target):
        target, gui = gui_target
        target.watch_at(0x2000_0100, 4, "write")
        target.watch_at(0x2000_0200, 2, "read")
        gui.draw()
        assert len([b for b in gui._buttons if b.label == "x"]) >= 2

    def test_the_remove_button_clears_that_watchpoint(self, gui_target):
        target, gui = gui_target
        target.watch_at(0x2000_0100, 4, "write")
        gui.draw()
        removers = [b for b in gui._buttons if b.label == "x"]
        assert removers
        removers[-1].action()
        assert target.watchpoints == []

    def test_all_three_kinds_render(self, gui_target):
        target, gui = gui_target
        for kind in ("write", "read", "access"):
            target.watch_at(0x2000_0300, 4, kind)
        gui.draw()
        assert len(target.watchpoints) == 3


class TestToolsPanel:
    def test_snapshot_round_trips_through_the_buttons(self, gui_target, tmp_path):
        """Save then Load, driven exactly as a click would."""
        target, gui = gui_target
        gui.snapshot_path = tmp_path / "panel.snap"

        target.run(max_instructions=2_000, interrupt_period=64)
        gui.draw()
        save = next(b for b in gui._buttons if b.label == "Save")
        save.action()
        assert (tmp_path / "panel.snap").is_file()

        instructions = target.stats.instructions
        target.run(max_instructions=instructions + 2_000, interrupt_period=64)
        load = next(b for b in gui._buttons if b.label == "Load")
        load.action()
        assert target.stats.instructions == instructions

    def test_loading_before_saving_warns_rather_than_raising(self, gui_target, tmp_path, caplog):
        import logging

        _, gui = gui_target
        gui.snapshot_path = tmp_path / "nothing-here.snap"
        gui.draw()
        with caplog.at_level(logging.WARNING):
            next(b for b in gui._buttons if b.label == "Load").action()
        assert any("no snapshot" in r.message for r in caplog.records)

    def test_coverage_starts_and_then_resets(self, gui_target):
        target, gui = gui_target
        gui.draw()
        assert target.emulator.coverage is None
        next(b for b in gui._buttons if b.label.startswith("Coverage")).action()
        assert target.emulator.coverage is not None

        target.run(max_instructions=2_000, interrupt_period=64)
        assert target.emulator.coverage.blocks, "blocks recorded once enabled"

        gui.draw()      # the label changes once recording
        next(b for b in gui._buttons if b.label.startswith("Coverage")).action()
        assert target.emulator.coverage.blocks == {}, "second press clears"

    def test_profiling_toggles_both_ways(self, gui_target):
        target, gui = gui_target
        bus = target.machine.bus
        assert bus.profiling is False
        gui.draw()
        button = next(b for b in gui._buttons if b.label.startswith("MMIO"))
        button.action()
        assert bus.profiling is True
        gui.draw()
        next(b for b in gui._buttons if b.label.startswith("MMIO")).action()
        assert bus.profiling is False

    def test_the_panel_reports_live_state(self, gui_target):
        """Draws with coverage and profiling both active, which is the branch
        that reads their counters."""
        target, gui = gui_target
        target.emulator.enable_coverage()
        target.machine.bus.profiling = True
        target.run(max_instructions=5_000, interrupt_period=64)
        gui.draw()          # must not raise with counters populated


class TestStepping:
    def test_single_step_advances_one_instruction(self, gui_target):
        target, gui = gui_target
        gui.paused = True
        start = target.reg("pc")
        gui._step(1)
        assert target.reg("pc") == start + 2, "one 16-bit Thumb instruction"
        assert target.reg("r0") == 1, "and it actually executed"

    def test_stepping_many(self, gui_target):
        target, gui = gui_target
        gui.paused = True
        gui._step(3)
        assert target.reg("r2") == 3, "three instructions retired"

    def test_step_while_running_just_pauses(self, gui_target):
        """Stepping is only meaningful when halted; asking for it mid-run
        stops first rather than reentering Unicorn."""
        target, gui = gui_target
        gui.paused = False
        before = target.reg("pc")
        gui._step(1)
        assert gui.paused is True
        assert target.reg("pc") == before

    def test_toggle_pause(self, gui_target):
        _, gui = gui_target
        assert gui.paused is False
        gui._toggle_pause()
        assert gui.paused is True
        gui._toggle_pause()
        assert gui.paused is False


class TestControls:
    def test_keypad_button_presses_and_releases(self, gui_target):
        target, gui = gui_target
        pad = gui.keypads[0]
        gui._press_key(pad, 1)
        assert pad.pressed == 1
        pad.release()
        assert pad.pressed is None

    def test_card_toggle(self, gui_target):
        target, gui = gui_target
        pcd = gui.pcds[0]
        assert pcd.card.present
        gui._toggle_card(pcd)
        assert not pcd.card.present
        gui._toggle_card(pcd)
        assert pcd.card.present

    def test_quit_releases_the_halt_loop(self, gui_target):
        _, gui = gui_target
        gui._quit()
        assert gui.quit_requested
        assert gui.serve_while_halted() is False, "run loop should end"

    def test_pin_level_readout_follows_the_gpio(self, gui_target):
        target, gui = gui_target
        from stm32emu.util import parse_pin

        port, pin = parse_pin("PB1")
        target.set_pin("PB1", True)
        assert gui._pin_level(port, pin) is True
        target.set_pin("PB1", False)
        assert gui._pin_level(port, pin) is False


class TestHaltLoop:
    def test_resuming_returns_control(self, gui_target):
        """serve_while_halted blocks until something clears `paused`; simulate
        that by clearing it from a draw hook."""
        _, gui = gui_target
        calls = {"n": 0}
        original = gui.draw

        def draw_once():
            calls["n"] += 1
            original()
            if calls["n"] >= 2:
                gui.paused = False

        gui.draw = draw_once
        assert gui.serve_while_halted() is True
        assert calls["n"] >= 2


class TestResetButton:
    def test_reset_restores_the_reset_vector(self, gui_target):
        target, gui = gui_target
        gui.paused = True
        gui._step(2)
        assert target.reg("pc") != 0x0800_0400

        gui._reset()
        assert target.reg("pc") == 0x0800_0400, "back at the reset vector"
        assert gui.paused is True, "reset halts so the state can be inspected"

    def test_reset_releases_held_keys(self, gui_target):
        target, gui = gui_target
        gui.keypads[0].press(1)
        gui._reset()
        assert gui.keypads[0].pressed is None

    def test_reset_button_is_on_the_toolbar(self, gui_target):
        _, gui = gui_target
        gui.draw()
        assert "Reset" in [b.label for b in gui._buttons]


class TestExceptionsAreLogged:
    def test_a_failing_button_action_is_reported_not_swallowed(self, gui_target, caplog):
        import logging

        _, gui = gui_target
        gui.draw()
        button = next(b for b in gui._buttons if b.label == "Step")

        def boom():
            raise RuntimeError("kaboom")

        button.action = boom
        pygame.event.post(
            pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1, pos=button.rect.center)
        )
        with caplog.at_level(logging.ERROR):
            gui._handle_events()
        messages = [r.getMessage() for r in caplog.records]
        assert any("panel action" in m for m in messages), messages
        assert any("kaboom" in (r.exc_text or "") for r in caplog.records if r.exc_info)

    def test_a_failing_redraw_is_reported(self, gui_target, caplog):
        import logging

        _, gui = gui_target

        def boom():
            raise RuntimeError("draw exploded")

        gui.draw = boom
        gui.paused = False
        gui._last_refresh = -1 << 30
        with caplog.at_level(logging.ERROR):
            gui.poll()
        assert any("panel refresh failed" in r.getMessage() for r in caplog.records)


class TestProblemsPanel:
    """Warnings and errors are aggregated so repeats do not drown the list."""

    def test_repeats_collapse_into_one_entry_with_a_count(self, gui_target):
        import logging

        _, gui = gui_target
        log = logging.getLogger("stm32emu.test.problems")
        for addr in (0x1000, 0x2000, 0x3000):
            log.warning("read to unimplemented peripheral space: addr=0x%08x", addr)

        assert len(gui._log.problems) == 1, "same template -> one problem"
        problem = next(iter(gui._log.problems.values()))
        assert problem.count == 3
        assert gui._log.problem_count == 3

    def test_different_messages_stay_separate(self, gui_target):
        import logging

        _, gui = gui_target
        log = logging.getLogger("stm32emu.test.problems")
        log.warning("first kind %d", 1)
        log.error("second kind %d", 2)
        assert len(gui._log.problems) == 2

    def test_info_is_not_a_problem(self, gui_target):
        import logging

        _, gui = gui_target
        logging.getLogger("stm32emu.test.problems").info("just chatter")
        assert gui._log.problems == {}

    def test_exception_detail_is_captured(self, gui_target):
        import logging

        _, gui = gui_target
        log = logging.getLogger("stm32emu.test.problems")
        try:
            raise ValueError("something specific")
        except ValueError:
            log.exception("an operation failed")
        problem = next(iter(gui._log.problems.values()))
        assert "ValueError" in problem.detail
        assert "something specific" in problem.detail

    def test_panel_is_always_on_screen(self, gui_target):
        """No toggle: the exceptions column and the log are both visible."""
        import logging

        _, gui = gui_target
        logging.getLogger("stm32emu.test.problems").warning("a problem %d", 1)

        gui.draw()                       # must render without raising
        assert any(b.label == "clear" for b in gui._buttons)

        gui._clear_problems()
        assert gui._log.problems == {}
        gui.draw()

    def test_the_window_leaves_room_for_the_column(self, gui_target):
        _, gui = gui_target
        assert gui.size[0] >= gui.left_w + gui.right_w + gui.exc_w


class TestTraceToggle:
    """Registers and disassembly are the expensive panels; they are opt-in
    while running and unconditional while halted."""

    def test_off_by_default(self, gui_target):
        _, gui = gui_target
        assert gui.trace is False

    def test_running_without_trace_skips_the_costly_panels(self, gui_target):
        _, gui = gui_target
        gui.paused = False
        drawn = []
        gui._draw_registers = lambda x, y: drawn.append("regs") or y
        gui._draw_disassembly = lambda x, y: drawn.append("disasm") or y
        gui.draw()
        assert drawn == []

    def test_turning_it_on_draws_them(self, gui_target):
        _, gui = gui_target
        gui.paused = False
        gui._toggle_trace()
        drawn = []
        gui._draw_registers = lambda x, y: drawn.append("regs") or y
        gui._draw_disassembly = lambda x, y: drawn.append("disasm") or y
        gui.draw()
        assert drawn == ["regs", "disasm"]

    def test_pausing_draws_them_regardless(self, gui_target):
        """Stepping with no registers on screen would be useless, and a halted
        board costs nothing to draw."""
        _, gui = gui_target
        gui.trace = False
        gui.paused = True
        assert gui.show_trace is True
        drawn = []
        gui._draw_registers = lambda x, y: drawn.append("regs") or y
        gui.draw()
        assert drawn == ["regs"]

    def test_the_toolbar_button_reports_the_state(self, gui_target):
        _, gui = gui_target
        gui.draw()
        assert any(b.label == "Trace off" for b in gui._buttons)
        gui._toggle_trace()
        gui.draw()
        assert any(b.label == "Trace on" for b in gui._buttons)


class TestFrameRateCap:
    """REFRESH_INTERVAL is virtual cycles, so a fast board would redraw far
    more often than any screen updates. A wall-clock cap bounds it."""

    def test_redraws_are_bounded_in_wall_clock_time(self, gui_target):
        target, gui = gui_target
        draws = []
        gui.draw = lambda: draws.append(1)

        # Many pump calls, each far enough apart in virtual cycles to ask for
        # a redraw; wall-clock time barely moves, so nearly all are dropped.
        for i in range(200):
            target.emulator.cycles = i * gui.REFRESH_INTERVAL * 2
            gui.poll()
        assert len(draws) <= 3, f"expected the cap to hold, got {len(draws)}"

    def test_pause_still_takes_effect_on_a_skipped_frame(self, gui_target):
        """The cap must not short-circuit the pause request below it."""
        from stm32emu.emulator import StopReason

        target, gui = gui_target
        gui.draw = lambda: None
        gui._last_draw_at = 1e18            # force every frame to be skipped
        gui.paused = True
        target.emulator.cycles = gui.REFRESH_INTERVAL * 10
        gui.poll()
        assert target.emulator._stop_requested == StopReason.GDB


class TestLogScrolling:
    """The log keeps 400 lines; the panel shows ~25 of them."""

    def _fill(self, gui, n=200):
        import logging

        log = logging.getLogger("stm32emu.test.scroll")
        # The logger's own level gates the record before any handler sees it,
        # and the default root level would drop INFO.
        log.setLevel(logging.INFO)
        for i in range(n):
            log.info("line %d", i)
        assert gui._log.records, "LogTail should have captured these"
        gui.draw()          # establishes the page size from the panel height

    def test_it_follows_the_tail_by_default(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        assert gui._log_offset == 0

    def test_wheel_scrolls_back_into_history(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log(9)
        assert gui._log_offset == 9
        gui.draw()

    def test_it_cannot_scroll_past_the_oldest_line(self, gui_target):
        _, gui = gui_target
        self._fill(gui, 60)
        # Measured, not assumed: other tests can leave the root logger at a
        # level that lets emulator records into this panel's log too.
        expected = len(gui._log.records) - gui._log_page
        gui._scroll_log(10_000)
        assert gui._log_offset == expected

    def test_it_cannot_scroll_past_the_newest_line(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log(-10_000)
        assert gui._log_offset == 0

    def test_nothing_to_scroll_when_everything_fits(self, gui_target):
        _, gui = gui_target
        self._fill(gui, 3)
        gui._scroll_log(50)
        assert gui._log_offset == 0

    def test_new_lines_do_not_slide_the_view(self, gui_target):
        """Offset counts back from the newest, so reading stays put."""
        import logging

        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log(20)
        shown = gui._visible_log_lines()

        logging.getLogger("stm32emu.test.scroll").info("something new")
        gui.draw()
        assert gui._visible_log_lines() == shown

    def _thumb_fraction(self, gui):
        bar, thumb = gui._log_bar, gui._log_thumb
        return (thumb.top - bar.top) / max(bar.height - thumb.height, 1)

    def test_the_thumb_sits_at_the_bottom_while_following(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        assert self._thumb_fraction(gui) == pytest.approx(1.0)

    def test_the_thumb_sits_at_the_top_at_the_oldest_line(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log(10_000)
        gui.draw()
        assert self._thumb_fraction(gui) == pytest.approx(0.0)

    def test_the_thumb_moves_up_as_you_scroll_back(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        seen = []
        for offset in (0, 30, 60, 120):
            gui._log_offset = offset
            gui.draw()
            seen.append(self._thumb_fraction(gui))
        assert seen == sorted(seen, reverse=True), "scrolling back moves it up"

    def test_the_thumb_fills_the_track_when_nothing_to_scroll(self, gui_target):
        """A full-height thumb is how "no scrollback" reads at a glance."""
        _, gui = gui_target
        self._fill(gui, 3)
        assert gui._log_thumb.height == gui._log_bar.height

    def test_dragging_the_thumb_to_the_top_shows_the_oldest(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log_to(gui._log_bar.top)
        assert gui._log_offset == len(gui._log.records) - gui._log_page

    def test_dragging_the_thumb_to_the_bottom_resumes_the_tail(self, gui_target):
        _, gui = gui_target
        self._fill(gui)
        gui._scroll_log(30)
        gui._scroll_log_to(gui._log_bar.bottom)
        assert gui._log_offset == 0


class TestCpuExceptionsPanel:
    """The panel's top half tracks what the toolbar's counter totals.

    These are two different senses of "exception" -- the CPU's and the log's --
    and the panel must show the CPU one, or a rising counter looks unexplained.
    """

    def test_taken_exceptions_are_counted_per_number(self, gui_target):
        from stm32emu.peripherals.core import EXC_PENDSV, EXC_SYSTICK

        target, gui = gui_target
        nvic = target.emulator.nvic
        assert nvic.taken == {}

        nvic.taken[EXC_SYSTICK] = 4
        nvic.taken[EXC_PENDSV] = 1
        gui.draw()                       # must render without raising

    def test_the_count_matches_the_toolbar_total(self, gui_target):
        target, _ = gui_target
        nvic = target.emulator.nvic
        nvic.pend(15)                    # SysTick
        target.emulator.run()
        assert sum(nvic.taken.values()) == nvic.total_taken
        assert nvic.total_taken > 0


class TestKeyLatching:
    """A click shorter than a firmware scan must still be seen."""

    def test_release_is_deferred_until_the_minimum_hold(self, gui_target):
        target, gui = gui_target
        pad = gui.keypads[0]
        pad.min_hold_cycles = 100_000

        pad.press(1, cycles=0)
        pad.release(cycles=1_000)              # a very quick click
        assert pad.pressed == 1, "still held so the firmware can scan it"

        pad.poll(50_000)
        assert pad.pressed == 1, "not yet"
        pad.poll(100_000)
        assert pad.pressed is None, "released once held long enough"

    def test_a_long_press_releases_immediately(self, gui_target):
        _, gui = gui_target
        pad = gui.keypads[0]
        pad.min_hold_cycles = 100_000
        pad.press(1, cycles=0)
        pad.release(cycles=200_000)
        assert pad.pressed is None

    def test_scripted_release_without_cycles_is_immediate(self, gui_target):
        """Tests and scripts drive the keypad directly and want no latching."""
        _, gui = gui_target
        pad = gui.keypads[0]
        pad.press(1)
        pad.release()
        assert pad.pressed is None

    def test_events_are_checked_more_often_than_redraws(self, gui_target):
        _, gui = gui_target
        assert gui.EVENT_INTERVAL < gui.REFRESH_INTERVAL


class TestKeypadLayout:
    """Boards can arrange the panel's keypad like the real device."""

    @pytest.fixture
    def laid_out(self, make_target):
        from stm32emu.gui import attach_gui

        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            framebuffers=[{"name": "LCD", "width": 32, "height": 32}],
            peripherals={"pins": [{"pin": "PA0", "name": "power"}]},
            devices={
                "keypad": [{
                    "name": "keypad",
                    "lines": ["PC13", "PC14"],
                    "layout": [["PA0", 1, 2], [None, 3, None]],
                    "keys": [
                        {"key": 1, "drive": "PC13", "sense": "PC14", "name": "up"},
                        {"key": 2, "ground": "PC13", "name": "OK"},
                        {"key": 3, "drive": "PC14", "sense": "PC13", "name": "down"},
                        {"key": 4, "ground": "PC14", "name": "spare"},
                    ],
                }]
            },
        )
        target.reset()
        gui = attach_gui(target.emulator, target.framebuffers)
        yield target, gui
        gui.close()

    def test_layout_order_is_respected(self, laid_out):
        _, gui = laid_out
        gui.draw()
        labels = [b.label for b in gui._buttons]
        # Toolbar first, then the keypad in layout order.
        keys = labels[labels.index("power"):]
        assert keys[:4] == ["power", "up", "OK", "down"]

    def test_keys_missing_from_the_layout_stay_reachable(self, laid_out):
        _, gui = laid_out
        gui.draw()
        assert "spare" in [b.label for b in gui._buttons], "key 4 was not in the layout"

    def test_a_pin_button_drives_its_gpio(self, laid_out):
        target, gui = laid_out
        gui.draw()
        power = next(b for b in gui._buttons if b.label == "power")
        assert target.pin("PA0") is False
        power.action()
        assert target.pin("PA0") is True, "power button drives PA0 high"

    def test_a_pin_button_is_latched_like_a_key(self, laid_out):
        target, gui = laid_out
        gui.draw()
        next(b for b in gui._buttons if b.label == "power").action()
        gui.keypads[0].min_hold_cycles = 100_000

        gui._release_pins()
        gui._poll_pin_buttons(1_000)
        assert target.pin("PA0") is True, "still held so the firmware can poll it"

        gui._poll_pin_buttons(200_000)
        assert target.pin("PA0") is False, "released after the minimum hold"

    def test_an_unparseable_pin_entry_does_not_crash(self, make_target):
        from stm32emu.gui import attach_gui

        target = make_target(
            mcu="stm32f401rc",
            source="b .",
            devices={"keypad": [{
                "name": "keypad",
                "lines": ["PC13", "PC14"],
                "layout": [["nonsense", 1]],
                "keys": [{"key": 1, "drive": "PC13", "sense": "PC14"}],
            }]},
        )
        gui = attach_gui(target.emulator, target.framebuffers)
        gui.draw()          # must render, not raise
        gui.close()


class TestTheDocumentedControlsWork:
    """The panel driven the way a person drives it: real pygame events.

    Everything else in this file calls the panel's methods. That covers what
    the methods do and nothing about whether a key or a click ever reaches
    them -- `_handle_events` was almost entirely uncovered, which is to say
    every keyboard shortcut, the mouse wheel, the log scrollbar, clicking a
    disassembly line, and the button *release* that lets a keypad key go.

    The claims checked here are the ones README.md makes to users: "Space
    pauses and resumes, S steps one instruction, N steps a thousand, T
    toggles trace" and "click any disassembly line to toggle one, or press B
    to toggle at the current PC".
    """

    def _press(self, gui, key):
        pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=key))
        gui._handle_events()

    def _click(self, gui, pos, button=1):
        pygame.event.post(
            pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=button, pos=pos)
        )
        gui._handle_events()

    def _release(self, gui, pos=(0, 0)):
        pygame.event.post(
            pygame.event.Event(pygame.MOUSEBUTTONUP, button=1, pos=pos)
        )
        gui._handle_events()

    # -- keyboard -----------------------------------------------------------

    def test_space_pauses_and_resumes(self, gui_target):
        _, gui = gui_target
        gui.paused = False
        self._press(gui, pygame.K_SPACE)
        assert gui.paused is True
        self._press(gui, pygame.K_SPACE)
        assert gui.paused is False

    def test_s_steps_one_instruction(self, gui_target):
        target, gui = gui_target
        gui.paused = True
        before = target.reg("pc")
        self._press(gui, pygame.K_s)
        assert target.reg("pc") != before, "S did not advance the PC"

    def test_n_steps_a_thousand(self, gui_target):
        target, gui = gui_target
        gui.paused = True
        before = target.stats.instructions
        self._press(gui, pygame.K_n)
        assert target.stats.instructions - before >= 1000

    def test_t_toggles_trace(self, gui_target):
        _, gui = gui_target
        before = gui.trace
        self._press(gui, pygame.K_t)
        assert gui.trace is not before

    def test_b_toggles_a_breakpoint_at_the_pc(self, gui_target):
        target, gui = gui_target
        pc = target.reg("pc")
        self._press(gui, pygame.K_b)
        assert pc in target.emulator.breakpoints, "B did not set one"
        self._press(gui, pygame.K_b)
        assert pc not in target.emulator.breakpoints, "B did not clear it"

    def test_escape_quits(self, gui_target):
        _, gui = gui_target
        assert not gui.quit_requested
        self._press(gui, pygame.K_ESCAPE)
        assert gui.quit_requested

    def test_the_log_scrolls_and_end_returns_to_the_newest(self, gui_target):
        import logging as _logging

        _, gui = gui_target
        # Straight into the panel's handler: going through a logger would
        # make this depend on whatever level pytest has left configured.
        for i in range(200):
            gui._log.emit(_logging.LogRecord(
                "stm32emu.test", _logging.INFO, __file__, i,
                "panel log line %d", (i,), None))
        gui.draw()
        self._press(gui, pygame.K_PAGEUP)
        assert gui._log_offset > 0, "PageUp did not scroll back"
        self._press(gui, pygame.K_END)
        assert gui._log_offset == 0, "End did not return to the newest"

    # -- mouse --------------------------------------------------------------

    def test_clicking_a_disassembly_line_toggles_a_breakpoint(self, gui_target):
        """The documented alternative to B, and the only way to arm a line
        that is not the current PC."""
        target, gui = gui_target
        # The disassembly panel is gated by `trace`, which is off by default
        # -- see CLAUDE.md on why the costly panels are opt-in.
        gui.trace = True
        gui.draw()
        assert gui._disasm_rows, "nothing was drawn to click"
        rect, addr = gui._disasm_rows[0]
        self._click(gui, rect.center)
        assert addr in target.emulator.breakpoints
        self._click(gui, rect.center)
        assert addr not in target.emulator.breakpoints

    def test_releasing_the_mouse_asks_the_keypad_to_let_go(self, gui_target):
        """Press and release are a pair, and nothing releases the key if the
        button-up branch is never reached -- the panel would hold it down for
        the rest of the session.

        The assertion is on the *call*, not on the pad's state afterwards.
        `release` is a request the pad honours once the firmware has scanned
        the key, so the obvious version of this test -- release, then nudge
        the pad's clock, then check it is up -- does the pad's work itself and
        passes with the handler's release loop deleted. It was written that
        way first and caught nothing.
        """
        _, gui = gui_target
        gui.draw()
        key_button = next(b for b in gui._buttons if b.label == "1")
        self._click(gui, key_button.rect.center)
        pad = gui.keypads[0]
        assert pad.pressed is not None, "the key never went down"

        asked = []
        real_release = pad.release
        pad.release = lambda cycles: (asked.append(cycles), real_release(cycles))[1]
        try:
            self._release(gui)
        finally:
            pad.release = real_release
        assert asked, "mouse-up never asked the keypad to release the key"

        # And the request does take effect once the key has been scanned.
        pad.release(asked[0] + 10_000_000)
        assert pad.pressed is None

    def test_a_held_button_is_unheld_on_release(self, gui_target):
        _, gui = gui_target
        gui.draw()
        button = next(b for b in gui._buttons if b.label == "Step")
        self._click(gui, button.rect.center)
        assert button.held
        self._release(gui)
        assert not button.held

    def test_the_wheel_scrolls_the_log_only_over_it(self, gui_target):
        import logging as _logging

        _, gui = gui_target
        # Straight into the panel's handler: going through a logger would
        # make this depend on whatever level pytest has left configured.
        for i in range(200):
            gui._log.emit(_logging.LogRecord(
                "stm32emu.test", _logging.INFO, __file__, i,
                "panel log line %d", (i,), None))
        gui.draw()
        assert gui._log_rect is not None

        pygame.mouse.set_pos(gui._log_rect.center)
        pygame.event.post(pygame.event.Event(pygame.MOUSEWHEEL, y=3, x=0))
        gui._handle_events()
        over = gui._log_offset

        if over == 0:
            pytest.skip("the mouse position is not settable in this driver")

        gui._log_offset = 0
        pygame.mouse.set_pos((gui._log_rect.right + 40, gui._log_rect.top))
        pygame.event.post(pygame.event.Event(pygame.MOUSEWHEEL, y=3, x=0))
        gui._handle_events()
        assert gui._log_offset == 0, "the wheel scrolled from outside the log"


class TestTheToolbarIsUsable:
    """Invariants no method-level test can see, because they are about where
    the controls are drawn rather than what they do."""

    def test_every_button_is_inside_the_window(self, gui_target):
        _, gui = gui_target
        gui.draw()
        surface = gui.screen.get_rect()
        outside = [b.label for b in gui._buttons if not surface.contains(b.rect)]
        assert not outside, f"drawn where they cannot be clicked: {outside}"

    def test_no_two_buttons_overlap(self, gui_target):
        """`_handle_events` breaks on the first rect that matches, so an
        overlap silently makes one of them unreachable."""
        _, gui = gui_target
        gui.draw()
        buttons = list(gui._buttons)
        clashes = []
        for i, a in enumerate(buttons):
            for b in buttons[i + 1:]:
                if a.rect.colliderect(b.rect):
                    clashes.append(f"{a.label}/{b.label}")
        assert not clashes, f"overlapping controls: {clashes}"

    def test_clicking_every_button_is_handled(self, gui_target, caplog):
        """The handler logs and swallows exceptions from an action, so a
        control broken by a refactor stays silent. Click them all.

        Quit and Power are included: Quit only sets a flag, and Power on a
        board with no power-hold pin is a cold restart. Both are safe here,
        and both are things a user will click.
        """
        import logging as _logging

        _, gui = gui_target
        gui.draw()
        with caplog.at_level(_logging.ERROR):
            for button in list(gui._buttons):
                pygame.event.post(pygame.event.Event(
                    pygame.MOUSEBUTTONDOWN, button=1, pos=button.rect.center))
                gui._handle_events()
                gui.draw()          # the panel is rebuilt after every action
        broken = [r.getMessage() for r in caplog.records
                  if "panel action" in r.getMessage()]
        assert not broken, broken


class TestSerialConsole:
    """Seeing the UART, and typing back at it.

    Viewing was half-possible already -- `usart_probe` logs each line and the
    log panel shows it -- but talking back was not: the only way to give
    firmware input was a canned `input:` string in the board file, which is no
    use against anything with a prompt.

    The panel attaches its own passive listener to every USART, so `--gui`
    brings a console with it and a board file need say nothing. Being a spy
    rather than a device is what makes that safe: it does not answer the bus
    or displace a `usart_probe` that is already there.
    """

    def _console(self, gui):
        gui.draw()
        assert gui.consoles, "no USART found to attach to"
        return gui.consoles[0]

    def test_a_listener_is_attached_to_each_usart(self, gui_target):
        target, gui = gui_target
        names = {periph.name for periph, _ in gui.consoles}
        assert names, "no consoles"
        for name in names:
            assert name.startswith(("USART", "UART"))

    def test_it_shows_what_the_firmware_transmitted(self, gui_target):
        target, gui = gui_target
        periph, spy = self._console(gui)
        for byte in b"hello\n":
            periph.write(target.system, periph.OFF_DR, byte)
        gui.draw()
        spy.flush()
        assert any("hello" in line
                   for line in gui._console_text(spy, 40, 10))

    def test_an_echoed_line_renders_as_one_line(self, gui_target):
        """UART frames split on direction change, and an interactive echo
        flips direction on every character -- so the transcript arrives as
        one frame per byte. Rendering a row per frame turned `hi` into two
        rows of one letter, which only a firmware with a prompt showed."""
        target, gui = gui_target
        periph, spy = self._console(gui)
        for char in b"hi":
            periph.push_rx(char)
            periph.read(target.system, periph.OFF_DR)          # firmware reads
            periph.write(target.system, periph.OFF_DR, char)   # and echoes
        for char in b"\r\n":
            periph.write(target.system, periph.OFF_DR, char)
        spy.flush()
        assert "hi" in gui._console_text(spy, 40, 10)

    def test_a_keystroke_is_not_shown_twice(self, gui_target):
        """The other half of the same bug: the byte received and the byte
        echoed are both on the wire, so showing both gave `hhii`."""
        target, gui = gui_target
        periph, spy = self._console(gui)
        periph.push_rx(ord("z"))
        periph.read(target.system, periph.OFF_DR)
        periph.write(target.system, periph.OFF_DR, ord("z"))
        spy.flush()
        assert gui._console_text(spy, 40, 10)[-1] == "z"

    def test_backspace_rubs_the_character_out(self, gui_target):
        """Firmware erases with `"\\b \\b"`. Printed literally that shows the
        mistake and the correction side by side."""
        target, gui = gui_target
        periph, spy = self._console(gui)
        for char in b"ax\b \bb\r\n":
            periph.write(target.system, periph.OFF_DR, char)
        spy.flush()
        assert "ab" in gui._console_text(spy, 40, 10)

    def test_typing_reaches_the_firmware(self, gui_target):
        target, gui = gui_target
        periph, _ = self._console(gui)
        gui.console_focus = 0
        pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=pygame.K_a,
                                             unicode="a"))
        gui._handle_events()
        assert periph.read(target.system, periph.OFF_DR) == ord("a")

    def test_enter_sends_a_carriage_return(self, gui_target):
        target, gui = gui_target
        periph, _ = self._console(gui)
        gui.console_focus = 0
        pygame.event.post(pygame.event.Event(pygame.KEYDOWN,
                                             key=pygame.K_RETURN, unicode=""))
        gui._handle_events()
        assert periph.read(target.system, periph.OFF_DR) == 13

    def test_typing_does_not_trigger_the_shortcuts(self, gui_target):
        """The interaction bug this feature could easily have shipped with:
        `s` is single-step, and it is also a letter someone types at a
        prompt."""
        target, gui = gui_target
        periph, _ = self._console(gui)
        gui.paused = True
        gui.console_focus = 0
        before = target.reg("pc")
        for key, char in ((pygame.K_s, "s"), (pygame.K_b, "b"),
                          (pygame.K_SPACE, " "), (pygame.K_t, "t")):
            pygame.event.post(pygame.event.Event(pygame.KEYDOWN, key=key,
                                                 unicode=char))
        gui._handle_events()

        assert target.reg("pc") == before, "a keystroke stepped the machine"
        assert gui.paused is True, "a keystroke toggled pause"
        assert not target.emulator.breakpoints, "a keystroke set a breakpoint"
        # And all four arrived at the firmware instead.
        got = bytes(periph.read(target.system, periph.OFF_DR) for _ in range(4))
        assert got == b"sb t"

    def test_escape_releases_focus_rather_than_quitting(self, gui_target):
        _, gui = gui_target
        self._console(gui)
        gui.console_focus = 0
        pygame.event.post(pygame.event.Event(pygame.KEYDOWN,
                                             key=pygame.K_ESCAPE, unicode=""))
        gui._handle_events()
        assert gui.console_focus is None
        assert not gui.quit_requested, "Esc quit the panel while typing"

    def test_the_shortcuts_work_again_once_focus_is_released(self, gui_target):
        _, gui = gui_target
        self._console(gui)
        gui.console_focus = None
        gui.paused = False
        pygame.event.post(pygame.event.Event(pygame.KEYDOWN,
                                             key=pygame.K_SPACE, unicode=" "))
        gui._handle_events()
        assert gui.paused is True

    def test_clicking_the_console_takes_focus(self, gui_target):
        _, gui = gui_target
        self._console(gui)
        assert gui.console_focus is None
        rect = gui._console_rects[0]
        pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1,
                                             pos=rect.center))
        gui._handle_events()
        assert gui.console_focus == 0

    def test_it_is_labelled_with_the_pins_when_the_board_names_them(self, make_target):
        from stm32emu.gui import attach_gui

        target = make_target(
            mcu="stm32f103c8",
            source="b .",
            peripherals={"pins": [{"pin": "PA9", "name": "USART1_TX"},
                                  {"pin": "PA10", "name": "USART1_RX"}]},
        )
        gui = attach_gui(target.emulator, target.framebuffers)
        try:
            periph = next(p for p, _ in gui.consoles if p.name == "USART1")
            label = gui._console_label(periph)
            assert "USART1_TX" in label and "USART1_RX" in label, label
        finally:
            gui.close()

    def test_a_probe_on_the_same_port_still_works(self, make_target):
        """Passive means passive: the board's own device is undisturbed."""
        from stm32emu.gui import attach_gui

        target = make_target(
            mcu="stm32f103c8",
            source="b .",
            devices={"usart_probe": [{"peripheral": "USART1"}]},
        )
        gui = attach_gui(target.emulator, target.framebuffers)
        try:
            usart = target.peripheral("USART1")
            for byte in b"hi":
                usart.write(target.system, usart.OFF_DR, byte)
            assert target.usart_output("USART1") == b"hi"
        finally:
            gui.close()


class TestTheConsoleAgainstAFirmwareThatAnswers:
    """The half of the console that a synthetic target cannot demonstrate.

    Everything above types at a snippet that loops forever, so the assertions
    stop at "the byte reached `DR`". That is the plumbing. Whether a *person*
    can hold a conversation through this panel is a different claim, and it
    needs firmware with a prompt: `tests/boards/bluepill/shell.yaml`, built by
    `tools/make_shell_firmware.py`.

    So these go the whole way -- click where the panel drew the console, press
    real keys, let the machine run, and check what came back and what moved.
    `led on` is the assertion that cannot be faked by an echo.
    """

    BOARD = None  # set in the fixture, which needs conftest's BOARDS

    @pytest.fixture
    def shell_gui(self):
        from conftest import BOARDS

        from stm32emu.gui import attach_gui
        from stm32emu.harness import Target

        board = BOARDS / "bluepill" / "shell.yaml"
        if not (board.parent / "shell.bin").is_file():
            pytest.skip("shell firmware not built; run tools/make_shell_firmware.py")
        target = Target.from_config(board)
        target.run(max_instructions=200_000)        # to the first prompt
        # Attached *after* the run, never with `paused` set: `poll()` runs
        # from the pump and would block in `serve_while_halted()` waiting for
        # input a headless test never supplies.
        gui = attach_gui(target.emulator, target.framebuffers)
        gui.draw()                                   # so `_console_rects` exists
        try:
            yield target, gui
        finally:
            gui.close()
            target.finish()

    def _focus(self, gui):
        rect = gui._console_rects[0]
        pygame.event.post(pygame.event.Event(pygame.MOUSEBUTTONDOWN, button=1,
                                             pos=rect.center))
        gui._handle_events()
        assert gui.console_focus == gui.console_index, (
            "clicking the console did not take focus"
        )

    def _shown(self, gui):
        return gui.consoles[gui.console_index][0]

    def _type(self, target, gui, text):
        """Press the keys, then let the firmware read them."""
        for char in text:
            if char == "\r":
                event = pygame.event.Event(pygame.KEYDOWN, key=pygame.K_RETURN,
                                           unicode="")
            else:
                event = pygame.event.Event(pygame.KEYDOWN,
                                           key=ord(char), unicode=char)
            pygame.event.post(event)
        gui._handle_events()
        target.run(max_instructions=target.stats.instructions + 300_000)

    def test_it_opens_on_the_port_the_board_uses(self, shell_gui):
        """Found by writing the test below, which typed into a silent port.

        Ports are discovered in bus order, which is address order, so an F1
        offers USART2 (0x40004400) before USART1 (0x40013800). The panel used
        to show whichever came first -- and with no way to switch, the
        console looked broken on any board that uses USART1.
        """
        _target, gui = shell_gui
        assert len(gui.consoles) > 1, "this board should have several USARTs"
        assert self._shown(gui).name == "USART1"

    def test_the_port_button_reaches_the_others(self, shell_gui):
        _target, gui = shell_gui
        first = self._shown(gui).name
        seen = {first}
        for _ in range(len(gui.consoles) - 1):
            gui._next_console()
            seen.add(self._shown(gui).name)
        assert len(seen) == len(gui.consoles), "some ports are unreachable"
        gui._next_console()
        assert self._shown(gui).name == first, "it should wrap round"

    def test_switching_port_does_not_type_into_the_old_one(self, shell_gui):
        """Focus follows the port on screen, or a keystroke would go to a
        console the user is no longer looking at."""
        target, gui = shell_gui
        self._focus(gui)
        was = self._shown(gui)
        gui._next_console()
        assert gui.console_focus == gui.console_index
        self._type(target, gui, "x")
        assert was.read(target.system, was.OFF_DR) == 0, (
            "the keystroke went to the port that is no longer shown"
        )

    def test_a_typed_command_makes_the_firmware_act(self, shell_gui):
        """Keyboard to hardware, through every layer in between."""
        target, gui = shell_gui
        assert target.pin("PC13") is True, "the LED should start off"

        self._focus(gui)
        self._type(target, gui, "led on\r")

        # PC13 is active low on this board, so `on` pulls it to ground.
        assert target.pin("PC13") is False, (
            "typing 'led on' at the panel did not reach the GPIO"
        )

    def test_what_you_type_appears_in_the_console(self, shell_gui):
        """The firmware echoes, so the console shows the command as well as
        the reply. Both come from the wire, not from the keystrokes."""
        target, gui = shell_gui
        self._focus(gui)
        self._type(target, gui, "add 2 40\r")

        _periph, spy = gui.consoles[gui.console_index]
        spy.flush()
        lines = gui._console_text(spy, 60, 40)
        assert any("add 2 40" in line for line in lines), lines
        assert any("42" in line for line in lines), lines

    def test_the_firmware_keeps_running_while_you_type(self, shell_gui):
        """A keystroke must not halt the machine or trip a shortcut -- `s` is
        single-step and it is also a letter in `echo`."""
        target, gui = shell_gui
        self._focus(gui)
        self._type(target, gui, "echo says hi\r")

        assert gui.paused is False, "a keystroke paused the board"
        assert not target.emulator.breakpoints, "a keystroke set a breakpoint"
        assert b"says hi" in target.usart_output("USART1")

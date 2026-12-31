# SPDX-License-Identifier: GPL-3.0-or-later
"""Interactive debugger and device panel.

A pygame window showing what the board is doing and letting you interfere with
it: the LCD, named GPIO levels, registers, live disassembly, the keypad, RF
card presence, and a log tail -- plus run/pause/step.

It runs on the emulator's own thread. While the target is running the panel is
refreshed from the emulation pump; when paused, :meth:`Gui.serve_while_halted`
blocks in an event loop until you resume, exactly like the GDB stub's halt
loop. That keeps Unicorn single-threaded, which it strongly prefers.

Layout adapts to the framebuffer: the display goes top-left, controls beneath
it, and the inspector fills the right-hand column.
"""

from __future__ import annotations

import logging
import time
from collections import deque
from collections.abc import Callable
from pathlib import Path
from typing import TYPE_CHECKING

from unicorn import arm_const as ac

from .cards import HF_CARDS, LF_BANDS, LF_FORMATS
from .devices.buzzer import Buzzer
from .devices.keypad import MatrixKeypad
from .devices.lf125 import Lf125
from .devices.mfrc522 import Mfrc522
from .peripherals.gpio import GpioBase
from .pygame_compat import load_pygame
from .util import parse_pin

if TYPE_CHECKING:

    from .emulator import Emulator
    from .framebuffer import FramebufferSet

log = logging.getLogger(__name__)

#: What Enter sends. Built rather than written as an escape so the
#: byte is unambiguous.
CARRIAGE_RETURN = bytes([13])

# --- palette ---------------------------------------------------------------
BG = (24, 26, 32)
PANEL = (32, 35, 43)
EDGE = (58, 63, 76)
TEXT = (214, 219, 228)
DIM = (128, 136, 152)
ACCENT = (94, 168, 245)
GOOD = (108, 200, 130)
WARN = (232, 178, 88)
BAD = (226, 106, 106)
HOT = (245, 160, 92)

#: The "nothing in the field" option, shared by both readers.
NO_CARD = "(no card)"

ROW = 16
PAD = 10
SCROLL_W = 8


class Problem:
    """One distinct warning or error, with however many times it recurred."""

    __slots__ = ("level", "logger", "text", "detail", "count", "first_cycle", "last_cycle")

    def __init__(self, level: int, logger: str, text: str, detail: str, cycle: int):
        self.level = level
        self.logger = logger
        self.text = text
        self.detail = detail
        self.count = 1
        self.first_cycle = cycle
        self.last_cycle = cycle


class LogTail(logging.Handler):
    """Keeps the recent log, and separately aggregates anything worrying.

    Problems are keyed on the *unformatted* message template, so a warning
    parameterised by an address collapses into one entry with a count instead
    of scrolling the interesting things off the screen.
    """

    def __init__(self, capacity: int = 400, cycles=None):
        super().__init__()
        self.records: deque[tuple[int, str]] = deque(maxlen=capacity)
        #: Every record ever emitted. `len(records)` stops growing once the
        #: deque is full, but the contents still shift, and scrollback has to
        #: know the difference.
        self.total = 0
        self.problems: dict[tuple, Problem] = {}
        self._cycles = cycles or (lambda: 0)

    def emit(self, record: logging.LogRecord) -> None:
        try:
            message = record.getMessage()
            self.records.append((record.levelno, message))
            self.total += 1
            if record.levelno < logging.WARNING:
                return

            key = (record.levelno, record.name, str(record.msg))
            cycle = self._cycles()
            problem = self.problems.get(key)
            if problem is None:
                detail = ""
                if record.exc_info:
                    detail = self.format_exception(record)
                self.problems[key] = Problem(
                    record.levelno, record.name, message, detail, cycle
                )
            else:
                problem.count += 1
                problem.last_cycle = cycle
                problem.text = message
        except Exception:
            pass

    def format_exception(self, record: logging.LogRecord) -> str:
        import traceback

        try:
            lines = traceback.format_exception(*record.exc_info)
            # The last line is the exception itself; the one before names the
            # site, which is what you want at a glance.
            site = ""
            for line in reversed(lines[:-1]):
                if line.strip().startswith("File "):
                    site = line.strip().splitlines()[0]
                    break
            return f"{lines[-1].strip()}  {site}"
        except Exception:
            return ""

    def clear_problems(self) -> None:
        self.problems.clear()

    @property
    def problem_count(self) -> int:
        return sum(p.count for p in self.problems.values())


class Button:
    __slots__ = ("rect", "label", "action", "tone", "held")

    def __init__(self, rect, label: str, action: Callable[[], None], tone=ACCENT):
        self.rect = rect
        self.label = label
        self.action = action
        self.tone = tone
        self.held = False


class Gui:
    """The device panel. One per emulation."""

    #: Refresh at most this often, in virtual cycles, while running.
    REFRESH_INTERVAL = 150_000
    #: Check for input far more often than we redraw. Gating both on the redraw
    #: interval made clicks feel laggy and, worse, dropped them outright: a
    #: press and its release could both land between two checks.
    EVENT_INTERVAL = 15_000
    #: Wall-clock ceiling on redraws while running. REFRESH_INTERVAL alone is
    #: in *virtual* cycles, so the faster the board runs the more often the
    #: panel redraws -- backwards, and it cost 34% of throughput on a board
    #: doing 47 MIPS (207 redraws/second for a 30 Hz screen). Capping here
    #: recovers most of that and looks identical.
    MAX_FPS = 30

    def __init__(self, emulator: "Emulator", framebuffers: "FramebufferSet", scale: int = 1):
        pygame = load_pygame()

        self.pygame = pygame
        self.emulator = emulator
        self.machine = emulator.machine
        self.system = emulator.system
        self.framebuffers = framebuffers
        self.scale = scale

        self.paused = False
        self.quit_requested = False
        self.detached = False
        #: Registers and disassembly are the costly panels -- together about a
        #: tenth of throughput once the frame rate is capped -- and they are
        #: only interesting when you are actually inspecting. Off while
        #: free-running; always drawn when halted, where they cost nothing and
        #: are the whole point.
        self.trace = False
        self._last_refresh = -1 << 30
        self._last_draw_at = 0.0
        self._last_events = -1 << 30
        self._buttons: list[Button] = []
        #: Which dropdown is open, by key, and the overlay draw deferred to
        #: the end of the frame so the option list sits ABOVE later panels.
        #: Immediate mode has no z-order otherwise.
        self._dropdown_open: str | None = None
        self._overlay = None
        #: Which catalogue entry each reader is showing.  Kept beside the
        #: device rather than on it: ATQA/SAK do not uniquely identify a
        #: catalogue NAME - Ultralight and NTAG21x are identical on the wire -
        #: so the label cannot be recovered from the card alone.
        self._hf_choice: dict[int, str] = {}
        self._lf_choice: dict[int, str] = {}
        #: Directly-wired buttons currently held, pin -> cycle it was pressed.
        self._pin_buttons: dict[tuple[int, int], int] = {}
        #: Serial consoles, one per USART, with the spy that feeds them.
        self.consoles = self._attach_consoles()
        #: Which console has the keyboard, or None. While one has focus the
        #: single-key shortcuts are suppressed -- otherwise typing "s" into a
        #: firmware shell would single-step the machine instead.
        self.console_focus: int | None = None
        #: Which port the panel is showing, if a board has several.
        self.console_index = self._default_console()
        self._console_rects: list = []
        self._pin_release_requested = False
        #: Log scrollback, counted in lines back from the newest. Zero means
        #: following the tail, which is what you want while something is
        #: running; any other value pins the view so it stops sliding.
        self._log_offset = 0
        self._log_seen = 0
        self._log_page = 1
        self._log_rect = None
        self._log_bar = None
        self._log_thumb = None
        self._dragging_log = False
        #: (rect, address) for each disassembly line drawn, for click-to-break.
        self._disasm_rows: list = []
        self._log = LogTail(cycles=lambda: self.emulator.cycles)
        self._log.setLevel(logging.DEBUG)
        logging.getLogger().addHandler(self._log)

        # The panel owns the display, so framebuffers must not open their own.
        self.panels = [fb for fb in framebuffers.by_name.values()]
        for fb in self.panels:
            fb.config.window = False
        self.display_fb = self.panels[0] if self.panels else None

        fb_w = (self.display_fb.width // scale) if self.display_fb else 0
        fb_h = (self.display_fb.height // scale) if self.display_fb else 0
        self.left_w = max(fb_w, 260) + 2 * PAD
        self.right_w = 620
        #: Exceptions get their own column so the rolling log never buries them.
        self.exc_w = 430
        self.top_h = 44
        width = self.left_w + self.right_w + self.exc_w + 2 * PAD
        height = max(self.top_h + fb_h + 320, 780)

        # Only the subsystems the panel actually needs: pygame.init() also
        # brings up the mixer and joystick, which is slow and would fight the
        # buzzer for the audio device.
        pygame.display.init()
        pygame.font.init()
        pygame.display.set_caption("stm32emu")
        self.screen = pygame.display.set_mode((width, height))
        self.font = self._load_font(13)
        self.mono = self._load_font(13, mono=True)
        self.bold = self._load_font(14)
        self.size = (width, height)

        #: Where the TOOLS panel's Save/Load buttons work. One fixed file
        #: beside the board rather than a dialog: the panel has no text input,
        #: and what the button is for is "put me back where I was ten seconds
        #: ago", not archival. Anything more deliberate is `--snapshot` on the
        #: command line or `Target.snapshot` from a script. Reassignable, so a
        #: caller can point the panel somewhere else.
        self.snapshot_path = Path(emulator.config.base_dir) / "panel.snap"
        self._snapshot_size = self._stat_snapshot()

        self.keypads = [d for d in self.machine.devices if isinstance(d, MatrixKeypad)]
        self.pcds = [d for d in self.machine.devices if isinstance(d, Mfrc522)]
        #: The 125 kHz front end is NOT a PCD - it is a tag answering on one
        #: GPIO pin - so it gets its own panel.  A board without one simply
        #: does not draw it.
        self.lf_tags = [d for d in self.machine.devices if isinstance(d, Lf125)]
        self.buzzers = [d for d in self.machine.devices if isinstance(d, Buzzer)]
        self._named_pins = sorted(
            self.machine.gpio.names.items(), key=lambda kv: (kv[0][0], kv[0][1])
        )
        log.info("GUI ready (%dx%d). Space pauses, S steps, Esc quits.", width, height)

    def _attach_consoles(self) -> list:
        """One passive listener per USART, created by the panel itself.

        Done here rather than asked of the board file so that `--gui` gives
        you a console for nothing. It is a spy, not a device, so it neither
        answers the bus nor displaces whatever the board already has
        attached -- a `usart_probe` keeps working exactly as before.
        """
        from .config import BusSpyConfig
        from .devices.bus_spy import BusSpy

        consoles = []
        for periph in self.emulator.machine.bus:
            name = periph.name
            if not (name.startswith("USART") or name.startswith("UART")):
                continue
            if not hasattr(periph, "spies"):
                continue
            # A far bigger backlog than a bus tap's default, because UART
            # frames split on direction change: an interactive session with
            # an echoing firmware makes one frame per *character*, so the
            # 256 a tap keeps would be three lines of scrollback.
            spy = BusSpy(BusSpyConfig(peripheral=name, name=f"{name} console",
                                      capacity=4000))
            periph.spies.append(spy)
            consoles.append((periph, spy))
        return consoles

    def _default_console(self) -> int:
        """Open on the port the board file shows an interest in.

        Ports are found by walking the bus, which is address-ordered, and on
        an F1 that puts USART2 (0x40004400) and USART3 ahead of USART1
        (0x40013800). So the panel opened on a silent port on essentially
        every board -- and until the Port button below there was no way to
        reach the one actually in use, which made the console look broken
        rather than merely misaimed.

        A device or a board-declared spy is the board file saying which port
        it cares about. Our own listener is already in `spies`, so a second
        one is the board's.
        """
        for i, (periph, _spy) in enumerate(self.consoles):
            if periph.device is not None or len(periph.spies) > 1:
                return i
        return 0

    def _next_console(self) -> None:
        """Show the next port, keeping the keyboard if it had it."""
        if len(self.consoles) < 2:
            return
        was_focused = self.console_focus == self.console_index
        self.console_index = (self.console_index + 1) % len(self.consoles)
        self.console_focus = self.console_index if was_focused else None

    def _console_label(self, periph) -> str:
        """Name the port by its pins where the board file supplies them.

        A hardware USART is a peripheral rather than a pair of wires, so
        this is presentation -- but it is how someone reading a schematic
        recognises the port, which is the whole point of showing it.
        """
        pins = [name for pin, name in self._named_pins
                if name.upper().startswith(periph.name)]
        return f"{periph.name} ({', '.join(pins)})" if pins else periph.name

    def _console_text(self, spy, width: int, lines: int) -> list[str]:
        """The port as a terminal would show it: one interleaved stream.

        Not one row per transaction, which is what this did first and what
        only a firmware with a prompt could expose as wrong. The spy frames
        UART on *direction change*, and an interactive session flips
        direction on every character -- the firmware echoes each byte as it
        arrives -- so typing `add 2 40` came out as nine rows of one letter.

        What is shown is the **transmit** stream only, which is what a
        terminal on the other end of the cable sees. Rendering both halves
        doubles every keystroke -- `add 2 40` came out as `aadddd  22  4400`,
        once for the byte the firmware received and once for the byte it
        echoed. So typed characters appear here exactly when the firmware
        echoes them, as on real hardware; a prompt that deliberately does
        not echo stays blank, and `spy.report()` shows both directions when
        that is the question.

        CR, LF and backspace are interpreted rather than stripped, because
        the firmware rubs a character out with `"\\b \\b"` -- printing that
        literally would show the mistake and the correction side by side.
        """
        rows: list[list[str]] = [[]]
        column = 0
        for transaction in spy.transactions:
            if not transaction.sending:
                continue
            for byte in transaction.mosi:
                if byte == 0x0A:                 # LF: a new row
                    rows.append([])
                    column = 0
                elif byte == 0x0D:               # CR: back to column zero
                    column = 0
                elif byte == 0x08:               # backspace
                    column = max(column - 1, 0)
                else:
                    row = rows[-1]
                    char = chr(byte) if 32 <= byte < 127 else "."
                    if column < len(row):
                        row[column] = char       # overwriting, after a CR
                    else:
                        row.extend(" " * (column - len(row)))
                        row.append(char)
                    column += 1

        out: list[str] = []
        for row in rows:
            text = "".join(row).rstrip()
            while len(text) > width:
                out.append(text[:width])
                text = text[width:]
            out.append(text)
        return out[-lines:]

    def _send_to_console(self, index: int, data: bytes) -> None:
        """Type into the firmware. `push_rx` is the same path a device uses."""
        periph, _spy = self.consoles[index]
        for byte in data:
            periph.push_rx(byte)

    def _load_font(self, size: int, mono: bool = False):
        pg = self.pygame
        pg.font.init()
        if mono:
            for name in ("consolas", "dejavusansmono", "couriernew", "monospace"):
                try:
                    return pg.font.SysFont(name, size)
                except Exception:
                    continue
        try:
            return pg.font.SysFont("segoeui,dejavusans,arial", size)
        except Exception:
            return pg.font.Font(None, size + 2)

    # -- lifecycle ----------------------------------------------------------

    def close(self) -> None:
        logging.getLogger().removeHandler(self._log)
        # Take our console listeners off the USARTs. Left behind they kept
        # recording 4000 frames apiece after the panel had gone, and a second
        # panel on the same emulator counted them as spies the BOARD had
        # declared, which is what _default_console keys on.
        for periph, spy in self.consoles:
            if spy in periph.spies:
                periph.spies.remove(spy)
        try:
            # Close the window, but leave the rest of pygame up: quitting it
            # wholesale would stop any beep still playing, and makes repeated
            # construction (as in the tests) needlessly expensive.
            self.pygame.display.quit()
        except Exception:
            pass

    # -- emulator integration ----------------------------------------------

    def poll(self) -> None:
        """Called from the emulation pump while the target is running."""
        cycles = self.emulator.cycles

        if cycles - self._last_events >= self.EVENT_INTERVAL:
            self._last_events = cycles
            try:
                self._handle_events()
                self._poll_devices(cycles)
            except Exception:
                log.exception("panel input handling failed")

        if cycles - self._last_refresh >= self.REFRESH_INTERVAL:
            self._last_refresh = cycles
            # Second gate, in wall-clock time. Deliberately not an early return
            # -- the pause request below has to run either way, or a click on
            # Pause would be swallowed on any frame we skip.
            now = time.perf_counter()
            if now - self._last_draw_at >= 1.0 / self.MAX_FPS:
                self._last_draw_at = now
                try:
                    self.draw()
                except Exception:
                    log.exception("panel refresh failed")

        if self.paused and not self.emulator.stepping:
            from .emulator import StopReason

            self.emulator.request_stop(StopReason.GDB)

    def serve_while_halted(self) -> bool:
        """Block until the user resumes. False ends the run."""
        self.paused = True
        clock = self.pygame.time.Clock()
        while self.paused and not self.quit_requested:
            try:
                self._handle_events()
                self._poll_devices(self.emulator.cycles)
                self.draw()
            except Exception:
                # Never trap the user in an unresponsive halted panel.
                log.exception("panel refresh failed while halted")
            clock.tick(60)
        return not self.quit_requested

    # -- actions ------------------------------------------------------------

    def _toggle_pause(self) -> None:
        # A powered-off board has nothing to resume into; Power is the way out.
        if self.emulator.powered_off and self.paused:
            log.info("device is off -- press Power to switch it back on")
            return
        self.paused = not self.paused
        if not self.paused:
            self._last_refresh = -1 << 30

    def _step(self, count: int = 1) -> None:
        if self.emulator.powered_off:
            return
        # Only meaningful while halted; the run loop is not inside emu_start.
        if not self.paused:
            self.paused = True
            return
        self.emulator.step(count)

    def _reset(self) -> None:
        """Restart the core from the vector table, as a reset pin would.

        Peripherals are reset too; external devices and their contents (SPI
        flash, framebuffer) survive, which is what happens on real hardware
        when only the MCU is reset.
        """
        log.info("reset requested from the panel")
        if self.emulator.powered_off:
            # Reset with the regulator off does nothing on hardware; here it is
            # the obvious thing to want, so treat it as power-on.
            self.emulator.power_on()
        else:
            self.emulator.reset()
        for pad in self.keypads:
            pad.release()
        self.paused = True

    def _power(self) -> None:
        """Toolbar power key: a cold start when off, a long press when on.

        Holding the board's own power button is what makes firmware shut down,
        so on a running board this just asserts that pin and lets the firmware
        decide -- the same thing the keypad's power key does.
        """
        emu = self.emulator
        if emu.powered_off:
            # Blank the panels first: a cold start repaints from scratch, and
            # leaving the last frame up makes the boot look instant.
            for fb in self.panels:
                fb.fill(0, 0, 0)
            emu.power_on()
            for pad in self.keypads:
                pad.release()
            self._pin_buttons.clear()
            self._pin_release_requested = False
            self.paused = False
            return

        pin = self._power_button_pin()
        if pin is None:
            log.warning("no power button pin declared for this board")
            return
        self._press_pin(pin)

    def _power_button_pin(self) -> tuple[int, int] | None:
        """The directly-wired key the board file marks as its power button."""
        for pad in self.keypads:
            for row in pad.layout:
                for entry in row:
                    if isinstance(entry, str):
                        try:
                            return parse_pin(entry)
                        except ValueError:
                            continue
        return None

    def _clear_problems(self) -> None:
        self._log.clear_problems()

    def _quit(self) -> None:
        self.quit_requested = True
        self.paused = False

    def _press_key(self, pad: MatrixKeypad, key: int) -> None:
        pad.press(key, self.emulator.cycles)

    def _press_pin(self, pin: tuple[int, int]) -> None:
        """Drive a directly-wired button. Held for the same minimum as a
        matrix key so a quick click cannot fall between two firmware polls."""
        self._pin_buttons[pin] = self.emulator.cycles
        self.machine.gpio.set_input(self.system, pin[0], pin[1], True)

    def _release_pins(self) -> None:
        for pin in list(self._pin_buttons):
            self._pin_buttons[pin] = min(self._pin_buttons[pin], self.emulator.cycles)
        self._pin_release_requested = True

    def _poll_pin_buttons(self, cycles: int) -> None:
        if not self._pin_release_requested:
            return
        hold = self.keypads[0].min_hold_cycles if self.keypads else 0
        for pin, pressed_at in list(self._pin_buttons.items()):
            if cycles - pressed_at >= hold:
                self.machine.gpio.set_input(self.system, pin[0], pin[1], False)
                del self._pin_buttons[pin]
        if not self._pin_buttons:
            self._pin_release_requested = False

    def _poll_devices(self, cycles: int) -> None:
        """Let time-dependent devices catch up: deferred key releases, and
        buzzer bursts that have gone quiet."""
        for pad in self.keypads:
            pad.poll(cycles)
        self._poll_pin_buttons(cycles)
        for buzzer in self.buzzers:
            buzzer.poll(self.system)

    def _toggle_card(self, pcd: Mfrc522) -> None:
        if pcd.card is not None and pcd.card.present:
            pcd.remove_card()
        else:
            pcd.present_card()

    # -- events -------------------------------------------------------------

    def _handle_events(self) -> None:
        pg = self.pygame
        for event in pg.event.get():
            if event.type == pg.QUIT:
                self._quit()
            elif event.type == pg.KEYDOWN:
                # A focused console eats every key, so the shortcuts below
                # cannot fire while someone is typing at a firmware prompt.
                if self._console_key(event):
                    continue
                if event.key == pg.K_ESCAPE:
                    self._quit()
                elif event.key == pg.K_SPACE:
                    self._toggle_pause()
                elif event.key == pg.K_s:
                    self._step(1)
                elif event.key == pg.K_n:
                    self._step(1000)
                elif event.key == pg.K_t:
                    self._toggle_trace()
                elif event.key == pg.K_b:
                    self._toggle_breakpoint_at_pc()
                elif event.key == pg.K_PAGEUP:
                    self._scroll_log(self._log_page)
                elif event.key == pg.K_PAGEDOWN:
                    self._scroll_log(-self._log_page)
                elif event.key == pg.K_END:
                    self._log_offset = 0
            elif event.type == pg.MOUSEWHEEL:
                # Wheel scrolls the log whenever the pointer is over it.
                if self._over_log(pg.mouse.get_pos()):
                    self._scroll_log(event.y * 3)
            elif event.type == pg.MOUSEBUTTONDOWN and event.button == 1:
                if self._log_bar is not None and self._log_bar.collidepoint(event.pos):
                    self._dragging_log = True
                    self._scroll_log_to(event.pos[1])
                    continue
                # Buttons win over the disassembly, so the per-breakpoint "x"
                # controls stay clickable where the two overlap.
                if not any(b.rect.collidepoint(event.pos) for b in self._buttons):
                    if self._console_click(event.pos):
                        continue
                    if self._click_disassembly(event.pos):
                        continue
                for button in self._buttons:
                    if button.rect.collidepoint(event.pos):
                        button.held = True
                        try:
                            button.action()
                        except Exception:
                            log.exception("panel action %r failed", button.label)
                        break
            elif event.type == pg.MOUSEMOTION and self._dragging_log:
                self._scroll_log_to(event.pos[1])
            elif event.type == pg.MOUSEBUTTONUP and event.button == 1:
                self._dragging_log = False
                for button in self._buttons:
                    button.held = False
                for pad in self.keypads:
                    # Ask, rather than release outright: the key stays down
                    # until the firmware has had a chance to scan it.
                    pad.release(self.emulator.cycles)
                self._release_pins()

    def _over_log(self, pos) -> bool:
        return self._log_rect is not None and self._log_rect.collidepoint(pos)

    # -- drawing helpers ----------------------------------------------------

    def _text(self, surface, x, y, text, colour=TEXT, font=None):
        font = font or self.font
        surface.blit(font.render(str(text), True, colour), (x, y))

    def _panel(self, x, y, w, h, title=None):
        pg = self.pygame
        rect = pg.Rect(x, y, w, h)
        pg.draw.rect(self.screen, PANEL, rect, border_radius=6)
        pg.draw.rect(self.screen, EDGE, rect, width=1, border_radius=6)
        if title:
            self._text(self.screen, x + 8, y + 5, title, DIM, self.bold)
            return y + 26
        return y + 8

    def _dropdown(self, x, y, w, key, current, options, on_select, enabled=None):
        """A closed control that opens a list of options when clicked.

        Immediate mode has no z-order, so the open list cannot simply be drawn
        here - a panel drawn later would cover it.  The list is DEFERRED into
        self._overlay and rendered after everything else, which is also when
        its option buttons get registered, so they win the hit test.

        `enabled` may name options that cannot be chosen; they are drawn dim
        and their click does nothing.  That is how a format the emulator
        cannot yet PRODUCE is listed honestly rather than silently returning
        "no card".
        """
        pg = self.pygame
        rect = pg.Rect(x, y, w, 24)
        is_open = self._dropdown_open == key
        tone = ACCENT if is_open else EDGE
        pg.draw.rect(self.screen, PANEL, rect, border_radius=4)
        pg.draw.rect(self.screen, tone, rect, width=1, border_radius=4)
        self._text(self.screen, x + 6, y + 5, current[: (w - 24) // 7], TEXT)
        self._text(self.screen, x + w - 14, y + 5, "v" if not is_open else "^", ACCENT)
        self._buttons.append(Button(rect, current, lambda k=key: self._toggle_dropdown(k), tone))

        if not is_open:
            return rect

        def _draw_list():
            top = y + 26
            height = len(options) * 22 + 6
            panel = pg.Rect(x, top, w, height)
            pg.draw.rect(self.screen, BG, panel, border_radius=4)
            pg.draw.rect(self.screen, ACCENT, panel, width=1, border_radius=4)
            for i, opt in enumerate(options):
                row = pg.Rect(x + 2, top + 3 + i * 22, w - 4, 22)
                ok = enabled is None or opt in enabled
                hover = row.collidepoint(pg.mouse.get_pos()) and ok
                if hover:
                    pg.draw.rect(self.screen, PANEL, row, border_radius=3)
                colour = (GOOD if opt == current else TEXT) if ok else DIM
                self._text(self.screen, x + 8, row.y + 4, opt[: (w - 16) // 7], colour)
                if ok:
                    self._buttons.append(
                        Button(row, opt, lambda o=opt: self._choose(key, o, on_select), ACCENT)
                    )
        self._overlay = _draw_list
        return rect

    def _toggle_dropdown(self, key: str) -> None:
        self._dropdown_open = None if self._dropdown_open == key else key

    def _choose(self, key: str, option: str, on_select) -> None:
        self._dropdown_open = None
        on_select(option)

    # -- card selection -----------------------------------------------------

    def _uid_for(self, pcd, length: int) -> bytes:
        """Keep the card's existing UID when the length still fits, so
        switching type does not silently renumber a card a test is watching."""
        old = pcd.card.uid if pcd.card is not None else b""
        if len(old) == length:
            return old
        return bytes(range(0xA0, 0xA0 + length))

    def _select_hf_card(self, pcd, name: str) -> None:
        if name == NO_CARD:
            pcd.remove_card()
            return
        spec = next((c for c in HF_CARDS if c.name == name), None)
        if spec is None:
            return
        pcd.present_card(self._uid_for(pcd, spec.uid_len), atqa=spec.atqa, sak=spec.sak)
        self._hf_choice[id(pcd)] = name

    def _select_lf_format(self, tag, name: str) -> None:
        if name == NO_CARD:
            tag.present = False
            return
        spec = next((f for f in LF_FORMATS if f.name == name), None)
        if spec is None or not spec.implemented:
            return
        tag.present = True
        # Rate first, THEN the waveform: set_format rebuilds from whatever the
        # rate then is, so doing it the other way round builds the old one.
        if spec.bit_rate_div:
            tag.bit_rate_div = spec.bit_rate_div
        # By name, which set_format understands for every implemented entry
        # (test_cards round-trips them). Mapping everything non-FSK to
        # "em4100" made SID and GID cards an EM4100 at their bit rate.
        tag.set_format("hid" if spec.modulation == "fsk" else spec.name)
        self._lf_choice[id(tag)] = name

    def _select_lf_band(self, tag, label: str) -> None:
        tag.carrier_khz = float(label.split()[0])

    def _button(self, x, y, w, label, action, tone=ACCENT):
        pg = self.pygame
        rect = pg.Rect(x, y, w, 24)
        button = Button(rect, label, action, tone)
        self._buttons.append(button)
        hover = rect.collidepoint(pg.mouse.get_pos())
        fill = tone if button.held or hover else PANEL
        pg.draw.rect(self.screen, fill, rect, border_radius=4)
        pg.draw.rect(self.screen, tone, rect, width=1, border_radius=4)
        colour = BG if (button.held or hover) else tone
        label_surface = self.font.render(label, True, colour)
        self.screen.blit(label_surface, label_surface.get_rect(center=rect.center))
        return rect

    # -- drawing ------------------------------------------------------------

    def draw(self) -> None:
        self._buttons.clear()
        self._overlay = None
        self.screen.fill(BG)
        self._draw_toolbar()
        y = self.top_h + PAD
        y = self._draw_display(PAD, y)
        y = self._draw_keypad(PAD, y)
        y = self._draw_rf(PAD, y)
        self._draw_lf(PAD, y)

        right = self.left_w + PAD
        ry = self.top_h + PAD
        if self.show_trace:
            ry = self._draw_registers(right, ry)
            ry = self._draw_disassembly(right, ry)
        else:
            ry = self._draw_trace_off(right, ry)
        ry = self._draw_pins(right, ry)
        if self.consoles:
            # Share what is left with the serial console. The log keeps the
            # larger half: it carries everything, the console only one port.
            remaining = max(self.size[1] - ry - PAD, 160)
            log_h = max(int(remaining * 0.55), 80)
            self._draw_log(right, ry, log_h)
            self._draw_console(right, ry + log_h + PAD,
                               max(remaining - log_h - PAD, 60))
        else:
            self._draw_log(right, ry)

        far = right + self.right_w
        w = self.exc_w - PAD
        fy = self.top_h + PAD
        fy += self._draw_breakpoints(far, fy, w)
        fy += self._draw_watchpoints(far, fy, w)
        fy += self._draw_tools(far, fy, w)
        # Exceptions take whatever is left. A negative height here would mean
        # the panels above have outgrown the window rather than that anything
        # is wrong with this one, so clamp instead of drawing nonsense.
        self._draw_exceptions(
            far, fy, w, max(self.size[1] - fy - PAD, 60)
        )
        # LAST, so an open dropdown's option list sits above every panel and
        # its option buttons are registered after theirs - immediate mode has
        # no z-order, and a list drawn where it is declared would be painted
        # over by the panels that follow.
        if self._overlay is not None:
            self._overlay()
        self.pygame.display.flip()

    @property
    def show_trace(self) -> bool:
        """Registers and disassembly are drawn when asked for, and always when
        halted -- stepping without them would be pointless, and nothing is
        running to slow down."""
        return self.trace or self.paused or self.emulator.powered_off

    def _draw_trace_off(self, x, y):
        w = self.right_w - PAD
        h = 46
        top = self._panel(x, y, w, h, "TRACE OFF")
        self._text(
            self.screen, x + 10, top,
            "registers and disassembly are off while running -- "
            "press Trace, or pause",
            DIM, self.mono,
        )
        return y + h + PAD

    def _toggle_trace(self) -> None:
        self.trace = not self.trace

    def _draw_toolbar(self) -> None:
        pg = self.pygame
        pg.draw.rect(self.screen, PANEL, pg.Rect(0, 0, self.size[0], self.top_h))
        pg.draw.line(self.screen, EDGE, (0, self.top_h), (self.size[0], self.top_h))

        x = PAD
        self._button(x, 10, 74, "Run" if self.paused else "Pause",
                     self._toggle_pause, GOOD if self.paused else WARN)
        x += 82
        self._button(x, 10, 60, "Step", lambda: self._step(1), ACCENT)
        x += 68
        self._button(x, 10, 74, "Step 1k", lambda: self._step(1000), ACCENT)
        x += 82
        self._button(x, 10, 70, f"Trace {'on' if self.trace else 'off'}",
                     self._toggle_trace, GOOD if self.trace else DIM)
        x += 78
        self._button(x, 10, 66, "Reset", self._reset, HOT)
        x += 74
        off = self.emulator.powered_off
        self._button(x, 10, 78, "Power on" if off else "Power", self._power, HOT if off else DIM)
        x += 86
        self._button(x, 10, 60, "Quit", self._quit, BAD)
        x += 76

        stats = self.emulator.stats
        pc = self.emulator.uc.reg_read(ac.UC_ARM_REG_PC)
        if off:
            state, tone = "OFF", BAD
        elif self.paused:
            state, tone = "PAUSED", WARN
        else:
            state, tone = "running", GOOD
        self._text(self.screen, x, 8, f"{state}", tone, self.bold)
        self._text(self.screen, x, 24, f"pc 0x{pc:08x}", DIM, self.mono)
        x += 130
        self._text(self.screen, x, 8, f"{stats.instructions:,} instructions", TEXT)
        rate = f"{stats.rate / 1e6:.1f} MIPS" if stats.elapsed else "-"
        self._text(self.screen, x, 24, f"{stats.exceptions_taken:,} exceptions   {rate}", DIM)

    def _draw_display(self, x, y):
        fb = self.display_fb
        w = self.left_w - 2 * PAD
        if fb is None:
            top = self._panel(x, y, w, 60, "DISPLAY")
            self._text(self.screen, x + 8, top, "no framebuffer configured", DIM)
            return y + 70
        pw = fb.width // self.scale
        ph = fb.height // self.scale
        h = ph + 34
        title = f"DISPLAY  {fb.width}x{fb.height} {fb.mode}"
        if self.emulator.powered_off:
            top = self._panel(x, y, w, h, title + "   -- OFF")
            self.pygame.draw.rect(self.screen, (0, 0, 0),
                                  self.pygame.Rect(x + 8, top, pw, ph))
            self.pygame.draw.rect(self.screen, EDGE,
                                  self.pygame.Rect(x + 8, top, pw, ph), width=1)
            self._text(self.screen, x + 16, top + ph // 2 - 8,
                       self.emulator.power_off_reason or "powered off", DIM, self.mono)
            return y + h + PAD
        top = self._panel(x, y, w, h, title)
        try:
            surface = self.pygame.image.frombuffer(bytes(fb.data), (fb.width, fb.height), "RGB")
            if self.scale > 1:
                surface = self.pygame.transform.smoothscale(surface, (pw, ph))
            self.screen.blit(surface, (x + 8, top))
            self.pygame.draw.rect(
                self.screen, EDGE, self.pygame.Rect(x + 8, top, pw, ph), width=1
            )
        except Exception as exc:  # a malformed framebuffer must not kill the GUI
            log.exception("could not render framebuffer %s", fb.name)
            self._text(self.screen, x + 8, top, f"cannot render: {exc}", BAD)
        return y + h + PAD

    def _draw_keypad(self, x, y):
        """Draw the keypad in the board's physical arrangement when it gives
        one, so the panel matches the device in your hand."""
        if not self.keypads:
            return y
        pad = self.keypads[0]
        w = self.left_w - 2 * PAD

        rows: list[list] = [list(r) for r in pad.layout]
        placed = {e for row in rows for e in row if isinstance(e, int)}
        leftover = [k for k in sorted(pad.keys) if k not in placed]
        if leftover:
            # Anything the layout omits still has to be clickable.
            for i in range(0, len(leftover), 3):
                rows.append(list(leftover[i : i + 3]))
        if not rows:
            rows = [sorted(pad.keys)[i : i + 4] for i in range(0, len(pad.keys), 4)]

        widest = max(len(r) for r in rows)
        h = 26 + len(rows) * 30
        top = self._panel(x, y, w, h, f"KEYPAD  ({pad.name})")
        cell = (w - 16 - (widest - 1) * 6) // widest

        for r, row in enumerate(rows):
            for c, entry in enumerate(row):
                if entry is None:
                    continue
                bx, by = x + 8 + c * (cell + 6), top + r * 30
                if isinstance(entry, str):
                    self._draw_pin_button(bx, by, cell, entry)
                    continue
                label = pad.key_names.get(entry, str(entry))
                tone = HOT if pad.pressed == entry else ACCENT
                self._button(
                    bx, by, cell, label,
                    lambda k=entry: self._press_key(pad, k), tone,
                )
        return y + h + PAD

    def _draw_pin_button(self, bx, by, cell, spec: str) -> None:
        """A button wired straight to a GPIO instead of into the matrix."""
        try:
            port, pin = parse_pin(spec)
        except ValueError:
            self._text(self.screen, bx, by + 4, f"?{spec}", BAD, self.mono)
            return
        label = self.machine.gpio.names.get((port, pin), spec)
        held = (port, pin) in self._pin_buttons
        self._button(
            bx, by, cell, label,
            lambda p=(port, pin): self._press_pin(p),
            HOT if held else ACCENT,
        )

    def _draw_rf(self, x, y):
        """13.56 MHz: one row per MFRC522, each with a card-type dropdown."""
        if not self.pcds:
            return y
        w = self.left_w - 2 * PAD
        h = 26 + len(self.pcds) * 30
        top = self._panel(x, y, w, h, "HF FIELD  (13.56 MHz)")
        names = [NO_CARD] + [c.name for c in HF_CARDS]
        for i, pcd in enumerate(self.pcds):
            row = top + i * 30
            present = pcd.card is not None and pcd.card.present
            uid = pcd.card.uid.hex(":") if pcd.card else "-"
            self._text(self.screen, x + 8, row + 4, pcd.name, TEXT, self.bold)
            self._text(self.screen, x + 52, row + 4, uid, GOOD if present else DIM, self.mono)
            current = self._hf_choice.get(id(pcd), NO_CARD) if present else NO_CARD
            self._dropdown(
                x + w - 166, row, 158, f"hf{i}", current, names,
                lambda name, p=pcd: self._select_hf_card(p, name),
            )
        return y + h + PAD

    def _draw_lf(self, x, y):
        """125 kHz, and NOT a PCD - a tag answering on one GPIO pin.

        Two independent axes, which is why there are two dropdowns: the FORMAT
        (which fixes the bit rate and the framing) and the CARRIER BAND the tag
        is tuned for.  The band is not cosmetic - a reader firmware may sweep
        the six LF bands and take the first answer, so the tag's own band
        decides which probe wins.
        """
        if not self.lf_tags:
            return y
        w = self.left_w - 2 * PAD
        h = 26 + len(self.lf_tags) * 56
        top = self._panel(x, y, w, h, "LF FIELD  (125-500 kHz)")
        fmt_names = [NO_CARD] + [f.name for f in LF_FORMATS]
        # Only formats the model can actually PRODUCE are selectable.  The rest
        # are listed and drawn dim: a
        # format offered but not generated returns "no card", which reads
        # exactly like a firmware defect.
        usable = {NO_CARD} | {f.name for f in LF_FORMATS if f.implemented}
        bands = [f"{b:g} kHz" for b in LF_BANDS]
        for i, tag in enumerate(self.lf_tags):
            row = top + i * 56
            on = bool(tag.present)
            self._text(self.screen, x + 8, row + 4, tag.name, TEXT, self.bold)
            self._text(self.screen, x + 52, row + 4,
                       f"{tag.tag_id:010X}", GOOD if on else DIM, self.mono)
            current = self._lf_choice.get(id(tag), NO_CARD) if on else NO_CARD
            self._dropdown(
                x + w - 166, row, 158, f"lffmt{i}", current, fmt_names,
                lambda name, t=tag: self._select_lf_format(t, name), usable,
            )
            self._text(self.screen, x + 8, row + 30, "carrier", DIM)
            self._dropdown(
                x + w - 166, row + 26, 158, f"lfband{i}",
                f"{tag.carrier_khz:g} kHz", bands,
                lambda label, t=tag: self._select_lf_band(t, label),
            )
        return y + h + PAD

    def _draw_registers(self, x, y):
        w = self.right_w - PAD
        top = self._panel(x, y, w, 26 + 5 * ROW + 8, "REGISTERS")
        uc = self.emulator.uc
        names = [
            ("r0", ac.UC_ARM_REG_R0), ("r1", ac.UC_ARM_REG_R1),
            ("r2", ac.UC_ARM_REG_R2), ("r3", ac.UC_ARM_REG_R3),
            ("r4", ac.UC_ARM_REG_R4), ("r5", ac.UC_ARM_REG_R5),
            ("r6", ac.UC_ARM_REG_R6), ("r7", ac.UC_ARM_REG_R7),
            ("r8", ac.UC_ARM_REG_R8), ("r9", ac.UC_ARM_REG_R9),
            ("r10", ac.UC_ARM_REG_R10), ("r11", ac.UC_ARM_REG_R11),
            ("r12", ac.UC_ARM_REG_R12), ("sp", ac.UC_ARM_REG_SP),
            ("lr", ac.UC_ARM_REG_LR), ("pc", ac.UC_ARM_REG_PC),
        ]
        try:
            values = uc.reg_read_batch([r for _, r in names])
        except Exception:
            values = [0] * len(names)
        for i, ((label, _), value) in enumerate(zip(names, values)):
            col, row = i % 4, i // 4
            cx = x + 10 + col * 148
            cy = top + row * ROW
            self._text(self.screen, cx, cy, f"{label:>3}", DIM, self.mono)
            self._text(self.screen, cx + 26, cy, f"0x{value:08x}", TEXT, self.mono)

        ipsr = uc.reg_read(ac.UC_ARM_REG_IPSR)
        control = uc.reg_read(ac.UC_ARM_REG_CONTROL)
        primask = uc.reg_read(ac.UC_ARM_REG_PRIMASK)
        depth = len(self.machine.nvic.stack)
        mode = self.machine.nvic.exc_name(ipsr) if ipsr else "thread"
        self._text(
            self.screen, x + 10, top + 4 * ROW,
            f"mode {mode}   depth {depth}   control 0x{control:x}   primask {primask}",
            DIM, self.mono,
        )
        return y + 26 + 5 * ROW + 8 + PAD

    def _draw_disassembly(self, x, y):
        w = self.right_w - PAD
        lines = 10
        top = self._panel(x, y, w, 26 + lines * ROW + 8, "DISASSEMBLY")
        pc = self.emulator.uc.reg_read(ac.UC_ARM_REG_PC)
        breakpoints = self.emulator.breakpoints
        addr = pc
        #: Where each line was drawn, so a click can be turned back into an
        #: address -- this is how breakpoints get set.
        self._disasm_rows = []
        for i in range(lines):
            try:
                text = self.emulator.disassemble(addr)
            except Exception:
                text = f"0x{addr:08x}  <unreadable>"
            row_y = top + i * ROW
            self._disasm_rows.append((self.pygame.Rect(x + 4, row_y, w - 8, ROW), addr))

            armed = (addr & ~1) in breakpoints
            colour = BAD if armed else (ACCENT if i == 0 else TEXT if i < 4 else DIM)
            marker = "*" if armed else (">" if i == 0 else " ")
            name = self.emulator.symbols.format(addr)
            suffix = f"   ; {name}" if name and i == 0 else ""
            self._text(self.screen, x + 10, row_y, f"{marker} {text}{suffix}", colour, self.mono)
            addr += self._insn_size(addr)
        return y + 26 + lines * ROW + 8 + PAD

    def _insn_size(self, addr: int) -> int:
        try:
            code = bytes(self.emulator.uc.mem_read(addr, 4))
            for insn in self.emulator._disassembler.disasm(code, addr, 1):
                return insn.size
        except Exception:
            pass
        return 2

    def _draw_pins(self, x, y):
        w = self.right_w - PAD
        pins = self._named_pins
        if not pins:
            return y
        cols = 3
        rows = (len(pins) + cols - 1) // cols
        h = 26 + rows * ROW + 8
        top = self._panel(x, y, w, h, "GPIO")
        cell = (w - 20) // cols
        for i, ((port, pin), name) in enumerate(pins):
            col, row = i % cols, i // cols
            cx = x + 10 + col * cell
            cy = top + row * ROW
            level = self._pin_level(port, pin)
            colour = GOOD if level else DIM
            self.pygame.draw.circle(self.screen, colour, (cx + 4, cy + 7), 4)
            label = f"P{chr(ord('A') + port)}{pin}"
            self._text(self.screen, cx + 14, cy, label, TEXT, self.mono)
            self._text(self.screen, cx + 58, cy, name[:14], DIM)
        return y + h + PAD

    def _pin_level(self, port: int, pin: int) -> bool:
        gpio = self.machine.bus.get(f"GPIO{chr(ord('A') + port)}")
        if not isinstance(gpio, GpioBase):
            return False
        try:
            # A peek: drawing the panel must not run callbacks with side
            # effects (the LF tag's read count, its downlink decoder).
            return bool(gpio.read_idr(self.system, peek=True) & (1 << pin))
        except Exception:
            return False

    def _draw_console(self, x, y, height):
        """Serial console: what the port carried, and somewhere to type.

        Viewing was already possible in a fashion -- `usart_probe` logs each
        line and the log panel shows it -- but *talking back* was not. The
        only way to give firmware input was a canned `input:` string in the
        board file, which is no use against anything with a prompt.
        """
        pg = self.pygame
        w = self.right_w - PAD
        periph, spy = self.consoles[self.console_index]
        focused = self.console_focus == self.console_index
        title = self._console_label(periph)
        if focused:
            title += "  <- typing goes here (Esc to stop)"
        elif len(self.consoles) > 1:
            title += f"  [{self.console_index + 1}/{len(self.consoles)}]"
        top = self._panel(x, y, w, height, title)
        self._console_rects = [pg.Rect(x, y, w, height)]
        if len(self.consoles) > 1:
            # A button rather than a key, because a focused console eats every
            # key by design. Buttons are tested before the console in
            # `_handle_events`, so clicking this switches ports instead of
            # taking focus.
            self._button(x + w - 62, y + 2, 56, "Port", self._next_console)

        rows = max((height - (top - y) - 4) // ROW, 1)
        width = max((w - 12) // 7, 8)
        spy.flush()
        for i, line in enumerate(self._console_text(spy, width, rows)):
            self._text(self.screen, x + 6, top + i * ROW, line, TEXT, self.mono)

        if focused:
            pg.draw.rect(self.screen, ACCENT, pg.Rect(x, y, w, height), 1)

    def _console_click(self, pos) -> bool:
        """Clicking the console takes the keyboard; clicking away releases it."""
        for rect in self._console_rects:
            if rect.collidepoint(pos):
                self.console_focus = self.console_index
                return True
        self.console_focus = None
        return False

    def _console_key(self, event) -> bool:
        """Send a keystroke to the firmware. Returns True if it was consumed.

        Consuming matters more than sending: while the console has focus the
        panel's single-key shortcuts must not fire, or typing `s` into a
        firmware shell would single-step the machine instead of reaching it.
        """
        pg = self.pygame
        if self.console_focus is None:
            return False
        if event.key == pg.K_ESCAPE:
            self.console_focus = None
            return True
        if event.key in (pg.K_RETURN, pg.K_KP_ENTER):
            self._send_to_console(self.console_focus, CARRIAGE_RETURN)
            return True
        if event.key == pg.K_BACKSPACE:
            self._send_to_console(self.console_focus, bytes([8]))
            return True
        if event.key == pg.K_TAB:
            self._send_to_console(self.console_focus, bytes([9]))
            return True
        text = getattr(event, "unicode", "")
        if text and text.isprintable():
            self._send_to_console(self.console_focus, text.encode("utf-8"))
            return True
        # Anything else (function keys, modifiers) is swallowed rather than
        # let through, so focus means focus.
        return True

    def _draw_log(self, x, y, height: int | None = None):
        w = self.right_w - PAD
        h = height if height is not None else max(self.size[1] - y - PAD, 80)
        lines = max((h - 30) // ROW, 1)

        records = list(self._log.records)
        total = len(records)
        max_offset = max(total - lines, 0)

        # Offset counts lines back from the newest, so while scrolled back it
        # has to grow as lines arrive or the text slides out from under you.
        # Counting emitted records rather than deque length matters once the
        # deque is full: the length stops changing but the contents still move.
        arrived = self._log.total - self._log_seen
        self._log_seen = self._log.total
        if self._log_offset and arrived:
            self._log_offset += arrived
        self._log_offset = min(self._log_offset, max_offset)
        first = max_offset - self._log_offset

        title = "LOG" if not self._log_offset else f"LOG  (scrolled back {self._log_offset})"
        top = self._panel(x, y, w, h, title)
        #: Remembered so wheel events can tell whether the pointer is over us.
        self._log_rect = self.pygame.Rect(x, y, w, h)
        self._log_page = lines

        for i, (level, message) in enumerate(records[first : first + lines]):
            colour = (
                BAD if level >= logging.ERROR
                else WARN if level >= logging.WARNING
                else TEXT if level >= logging.INFO
                else DIM
            )
            self._text(self.screen, x + 10, top + i * ROW, message[:96], colour, self.mono)

        self._draw_scrollbar(x + w - SCROLL_W - 4, top, h - (top - y) - 8,
                             total, lines, first)

    def _draw_scrollbar(self, x, y, h, total, visible, first) -> None:
        """Track plus thumb, sized by how much of the content is on screen.

        Drawn even when everything fits -- a full-height thumb is how you tell
        "nothing to scroll" apart from "scrolled to the top".
        """
        pg = self.pygame
        pg.draw.rect(self.screen, BG, pg.Rect(x, y, SCROLL_W, h), border_radius=3)

        if total <= visible:
            thumb_h, thumb_y = h, y
        else:
            thumb_h = max(int(h * visible / total), 18)
            span = h - thumb_h
            thumb_y = y + int(span * first / (total - visible))

        at_tail = self._log_offset == 0
        pg.draw.rect(
            self.screen, EDGE if at_tail else ACCENT,
            pg.Rect(x, thumb_y, SCROLL_W, thumb_h), border_radius=3,
        )
        self._log_bar = pg.Rect(x, y, SCROLL_W, h)
        self._log_thumb = pg.Rect(x, thumb_y, SCROLL_W, thumb_h)

    def _visible_log_lines(self) -> list[str]:
        """The messages currently on screen, newest last."""
        records = list(self._log.records)
        first = max(len(records) - self._log_page - self._log_offset, 0)
        return [m for _, m in records[first : first + self._log_page]]

    def _scroll_log(self, lines: int) -> None:
        """Positive scrolls back into history, negative towards the newest."""
        total = len(self._log.records)
        max_offset = max(total - self._log_page, 0)
        self._log_offset = max(0, min(self._log_offset + lines, max_offset))

    def _scroll_log_to(self, y: int) -> None:
        """Jump so the thumb centres on `y` within the track."""
        bar = self._log_bar
        if bar is None or bar.height <= 0:
            return
        total = len(self._log.records)
        max_offset = max(total - self._log_page, 0)
        if not max_offset:
            return
        frac = (y - bar.top - self._log_thumb.height / 2) / max(
            bar.height - self._log_thumb.height, 1
        )
        frac = max(0.0, min(1.0, frac))
        self._log_offset = max_offset - round(frac * max_offset)

    def _draw_breakpoints(self, x, y, w) -> int:
        """List the breakpoints, each removable. Returns the height used.

        Click a disassembly line to add one; `B` toggles at the PC.
        """
        points = sorted(self.emulator.breakpoints)
        rows = min(len(points), 6)
        # Each row carries a remove button, and _button draws 24px tall; on the
        # usual 16px ROW they would overlap and a click would hit the wrong
        # breakpoint. Give these rows their own pitch.
        pitch = 26
        h = 30 + max(rows, 1) * pitch + 6
        stopped = self.emulator.last_breakpoint
        title = "BREAKPOINTS" if not points else f"BREAKPOINTS  ({len(points)})"
        top = self._panel(x, y, w, h, title)
        if points:
            self._button(x + w - 60, y + 3, 52, "clear",
                         self.emulator.clear_breakpoints, DIM)

        if not points:
            self._text(self.screen, x + 10, top,
                       "click a disassembly line, or press B", DIM, self.mono)
            return h + PAD

        for i, addr in enumerate(points[:rows]):
            here = addr == stopped and self.paused
            colour = HOT if here else BAD
            label = self.emulator.symbols.format(addr)
            text = f"0x{addr:08x}" + (f"  {label}" if label else "")
            if here:
                text += "   <- stopped here"
            row_y = top + i * pitch
            self._text(self.screen, x + 10, row_y + 4, text[:42], colour, self.mono)
            self._button(x + w - 34, row_y, 26, "x",
                         lambda a=addr: self.emulator.clear_breakpoint(a), DIM)
        if len(points) > rows:
            self._text(self.screen, x + 10, top + rows * pitch,
                       f"... {len(points) - rows} more", DIM, self.mono)
        return h + PAD

    def _draw_watchpoints(self, x, y, w) -> int:
        """Watchpoints, listed like breakpoints and removed the same way.

        There is no click-to-add equivalent: a watchpoint needs an address,
        and the panel has no field to type one into. They arrive from GDB
        (``watch``), from ``Target.watch_at``, or from a board that sets them
        up -- this panel is for seeing and clearing them, and above all for
        showing which one just fired.
        """
        points = sorted(self.emulator.watchpoints)
        rows = min(len(points), 4)
        pitch = 26
        h = 30 + max(rows, 1) * pitch + 6
        title = "WATCHPOINTS" if not points else f"WATCHPOINTS  ({len(points)})"
        top = self._panel(x, y, w, h, title)

        hit = self.emulator.last_watchpoint
        if not points:
            self._text(self.screen, x + 10, top,
                       "set with `watch` in GDB, or Target.watch_at", DIM, self.mono)
            return h + PAD

        for i, (addr, length, kind) in enumerate(points[:rows]):
            here = hit is not None and hit[0] == addr and self.paused
            colour = HOT if here else WARN
            label = self.emulator.symbols.format(addr)
            text = f"0x{addr:08x}+{length} {kind}" + (f"  {label}" if label else "")
            if here:
                text += "   <- fired"
            row_y = top + i * pitch
            self._text(self.screen, x + 10, row_y + 4, text[:44], colour, self.mono)
            self._button(
                x + w - 34, row_y, 26, "x",
                lambda a=addr, n=length, k=kind: self.emulator.clear_watchpoint(a, n, k),
                DIM,
            )
        if len(points) > rows:
            self._text(self.screen, x + 10, top + rows * pitch,
                       f"... {len(points) - rows} more", DIM, self.mono)
        return h + PAD

    # -- tools --------------------------------------------------------------

    def _save_snapshot(self) -> None:
        from .snapshot import save_snapshot

        try:
            save_snapshot(self.emulator, self.snapshot_path)
        except Exception:
            log.exception("could not write %s", self.snapshot_path)
        self._snapshot_size = self._stat_snapshot()

    def _stat_snapshot(self) -> int | None:
        """The snapshot file's size, or None if there is none. Asked once at
        start and after each Save -- not per redraw: the file sits beside the
        board, and in a slow or remote folder two stat calls a frame measured
        ~2.6 ms, about 8% of the emulator thread at 30 fps."""
        try:
            return self.snapshot_path.stat().st_size if self.snapshot_path.is_file() else None
        except OSError:
            return None

    def _load_snapshot(self) -> None:
        from .snapshot import restore_snapshot

        if not self.snapshot_path.is_file():
            log.warning("no snapshot at %s yet -- press Save first",
                        self.snapshot_path)
            return
        try:
            restore_snapshot(self.emulator, self.snapshot_path)
        except Exception:
            log.exception("could not restore %s", self.snapshot_path)

    def _toggle_coverage(self) -> None:
        """On is one-way within a run: the block hook cannot be taken back
        cheaply, and `reset` is what you actually want mid-session anyway."""
        if self.emulator.coverage is None:
            self.emulator.enable_coverage()
            log.info("coverage recording started")
        else:
            self.emulator.coverage.reset()
            log.info("coverage counters cleared")

    def _toggle_profiling(self) -> None:
        bus = self.machine.bus
        bus.profiling = not bus.profiling
        log.info("MMIO profiling %s", "on" if bus.profiling else "off")

    def _draw_tools(self, x, y, w) -> int:
        """Snapshot, coverage and MMIO profiling.

        In their own panel rather than the toolbar, which is already full --
        and these want a line of state next to them, which a toolbar button
        has nowhere to put.
        """
        h = 116
        top = self._panel(x, y, w, h, "TOOLS")

        self._button(x + 10, top, 64, "Save", self._save_snapshot, ACCENT)
        self._button(x + 80, top, 64, "Load", self._load_snapshot, ACCENT)
        size = self._snapshot_size
        if size is not None:
            state = f"{self.snapshot_path.name}  {size / 1024:.0f} KiB"
            tone = DIM
        else:
            state = f"{self.snapshot_path.name} (not written yet)"
            tone = DIM
        self._text(self.screen, x + 152, top + 5, state[:34], tone, self.mono)

        row = top + 30
        cov = self.emulator.coverage
        self._button(x + 10, row, 134, "Coverage: reset" if cov else "Coverage: start",
                     self._toggle_coverage, GOOD if cov else DIM)
        if cov:
            self._text(self.screen, x + 152, row + 5,
                       f"{len(cov.blocks):,} blocks", TEXT, self.mono)
        else:
            self._text(self.screen, x + 152, row + 5, "not recording", DIM, self.mono)

        row += 30
        bus = self.machine.bus
        self._button(x + 10, row, 134,
                     f"MMIO profile: {'on' if bus.profiling else 'off'}",
                     self._toggle_profiling, GOOD if bus.profiling else DIM)
        if bus.profiling or bus.profile_total:
            busiest = bus.profile_top(1)
            note = f"{bus.profile_total:,} accesses"
            if busiest:
                name = busiest[0][3].split("peri=")[-1].split(" ")[0]
                note += f", top {name}"
            self._text(self.screen, x + 152, row + 5, note[:32], TEXT, self.mono)
        else:
            self._text(self.screen, x + 152, row + 5, "off (costs speed)", DIM, self.mono)
        return h + PAD

    def _toggle_breakpoint_at_pc(self) -> None:
        self.emulator.toggle_breakpoint(self.emulator.uc.reg_read(ac.UC_ARM_REG_PC))

    def _click_disassembly(self, pos) -> bool:
        """A click on a disassembly line toggles a breakpoint there."""
        for rect, addr in self._disasm_rows:
            if rect.collidepoint(pos):
                self.emulator.toggle_breakpoint(addr)
                return True
        return False

    def _draw_exceptions(self, x, y, w, h):
        """The two things "exception" can mean, one above the other.

        The top half is the CPU's: every exception number the NVIC has entered,
        which is what the ``N exceptions`` counter in the toolbar totals. The
        bottom half is the log's: warnings and errors the emulator itself
        raised. Keeping them in one column but separately labelled is the point
        -- a rising counter with an empty problem list means the firmware is
        servicing interrupts normally, not that something is wrong.
        """
        nvic = self.emulator.nvic
        top = self._panel(x, y, w, h, f"EXCEPTIONS  ({nvic.total_taken:,} taken)")

        row = 0
        room = max((h - 30) // ROW, 1)
        taken = sorted(nvic.taken.items(), key=lambda kv: (-kv[1], kv[0]))
        if not taken:
            self._text(self.screen, x + 10, top, "none taken", DIM, self.mono)
            row += 1
        for exc, count in taken:
            if row >= room:
                break
            active = exc in nvic.stack
            pending = bool(nvic.pending & (1 << exc))
            colour = HOT if active else (WARN if pending else TEXT)
            flag = " active" if active else (" pending" if pending else "")
            self._text(
                self.screen, x + 10, top + row * ROW,
                f"{count:>8}  {nvic.exc_name(exc)[:28]}{flag}", colour, self.mono,
            )
            row += 1

        row += 1
        problems = sorted(
            self._log.problems.values(),
            key=lambda p: (-p.level, -p.count, p.first_cycle),
        )
        if row < room:
            total = self._log.problem_count
            label = "WARNINGS AND ERRORS" + (f"  ({total:,})" if total else "")
            self._text(self.screen, x + 10, top + row * ROW, label, DIM, self.font)
            self._button(x + w - 66, top + row * ROW - 2, 58, "clear",
                         self._clear_problems, DIM)
            row += 1

        if not problems:
            if row < room:
                self._text(self.screen, x + 10, top + row * ROW, "none", GOOD, self.mono)
            return y + h

        for shown, problem in enumerate(problems):
            if row >= room:
                # Problems not yet drawn -- not `len - row`, since `row` also
                # counts the heading, the exception rows and detail lines.
                self._text(
                    self.screen, x + 10, top + row * ROW,
                    f"... {len(problems) - shown} more", DIM, self.mono,
                )
                break
            colour = BAD if problem.level >= logging.ERROR else WARN
            count = f"x{problem.count}" if problem.count > 1 else "  "
            self._text(
                self.screen, x + 10, top + row * ROW,
                f"{count:>6} {problem.text[:46]}", colour, self.mono,
            )
            row += 1
            if problem.detail and row < room:
                self._text(
                    self.screen, x + 10, top + row * ROW,
                    f"        {problem.detail[:44]}", DIM, self.mono,
                )
                row += 1
            if row < room:
                self._text(
                    self.screen, x + 10, top + row * ROW,
                    f"        clk {problem.first_cycle:,}"
                    + (f" .. {problem.last_cycle:,}" if problem.count > 1 else ""),
                    DIM, self.mono,
                )
                row += 1
        return y + h


def attach_gui(emulator: "Emulator", framebuffers: "FramebufferSet", scale: int = 1) -> Gui:
    """Create the panel and wire it into the emulation pump."""
    gui = Gui(emulator, framebuffers, scale)
    emulator.gui = gui
    return gui

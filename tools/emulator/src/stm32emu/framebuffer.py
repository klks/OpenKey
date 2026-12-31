# SPDX-License-Identifier: GPL-3.0-or-later
"""Framebuffers: where emulated displays put their pixels.

A framebuffer keeps an RGB888 byte array regardless of the source pixel format,
and can be drained to a PNG at exit and/or shown in a live pygame window. The
window doubles as the touch input source: clicking it is what the emulated
touch controller reports.

pygame is imported lazily so headless runs never need it.
"""

from __future__ import annotations

import logging
from pathlib import Path
from typing import TYPE_CHECKING

from .config import FramebufferConfig
from .pygame_compat import load_pygame

if TYPE_CHECKING:
    import pygame

log = logging.getLogger(__name__)

#: Redraw the window at most this often, in virtual cycles.
REDRAW_INTERVAL = 200_000


def rgb565_to_rgb888(value: int) -> tuple[int, int, int]:
    r = (value >> 11) & 0x1F
    g = (value >> 5) & 0x3F
    b = value & 0x1F
    # Replicate the high bits into the low ones so full-scale maps to 255.
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


class Framebuffer:
    """An RGB888 pixel buffer with optional PNG and window outputs."""

    def __init__(self, config: FramebufferConfig, base_dir: Path):
        self.config = config
        self.name = config.name
        self.width = config.width
        self.height = config.height
        self.mode = config.mode
        self.base_dir = base_dir
        self.data = bytearray(self.width * self.height * 3)
        self.dirty = False
        self.pixels_written = 0

        self._surface: "pygame.Surface | None" = None
        self._window = None
        #: Where in the (possibly shared) display this one is drawn.
        self._origin = (0, 0)
        self._last_redraw = 0
        #: Latest touch position, or None. Set from window events.
        self.touch: tuple[int, int] | None = None
        self.closed = False

    # -- drawing ------------------------------------------------------------

    def set_pixel(self, x: int, y: int, r: int, g: int, b: int) -> None:
        if not (0 <= x < self.width and 0 <= y < self.height):
            return
        offset = (y * self.width + x) * 3
        self.data[offset] = r
        self.data[offset + 1] = g
        self.data[offset + 2] = b
        self.dirty = True
        self.pixels_written += 1

    def set_pixel_rgb565(self, x: int, y: int, value: int, bgr: bool = False) -> None:
        r, g, b = rgb565_to_rgb888(value)
        if bgr:
            # The panel's colour filter is wired B-G-R, so the controller reads
            # the incoming word in that order (MADCTL bit 3).
            r, b = b, r
        self.set_pixel(x, y, r, g, b)

    def set_pixel_gray(self, x: int, y: int, level: int) -> None:
        self.set_pixel(x, y, level, level, level)

    def get_pixel(self, x: int, y: int) -> tuple[int, int, int]:
        """The stored RGB888 triple, or black for a coordinate off the panel.

        Reading out of range answers black rather than raising: a controller
        whose address window runs past the glass is a firmware question, and a
        device model that throws would turn it into an emulator crash.
        """
        if not (0 <= x < self.width and 0 <= y < self.height):
            return 0, 0, 0
        offset = (y * self.width + x) * 3
        return self.data[offset], self.data[offset + 1], self.data[offset + 2]

    def fill(self, r: int = 0, g: int = 0, b: int = 0) -> None:
        self.data[:] = bytes((r, g, b)) * (self.width * self.height)
        self.dirty = True

    # -- outputs ------------------------------------------------------------

    @property
    def window_size(self) -> tuple[int, int]:
        scale = max(1, self.config.window_scale)
        return self.width // scale, self.height // scale

    def open_window(self) -> None:
        """A display of its own. Only right when this is the one windowed
        framebuffer -- pygame has ONE display; see FramebufferSet.open_windows."""
        pygame = load_pygame()

        pygame.display.init()
        size = self.window_size
        self.attach_window(pygame.display.set_mode(size), (0, 0))
        pygame.display.set_caption(f"stm32emu - {self.name}")
        log.info("opened window for framebuffer %s (%dx%d)", self.name, *size)

    def attach_window(self, surface, origin: tuple[int, int]) -> None:
        """Draw into `surface` at `origin` -- a region of a shared display."""
        self._window = surface
        self._origin = origin

    def maybe_redraw(self, cycles: int) -> None:
        if self._window is None or self.closed:
            return
        if not self.dirty or cycles - self._last_redraw < REDRAW_INTERVAL:
            return
        self._last_redraw = cycles
        self.dirty = False
        self.redraw()

    def redraw(self) -> None:
        if self._window is None:
            return
        pygame = load_pygame()

        surface = pygame.image.frombuffer(bytes(self.data), (self.width, self.height), "RGB")
        scale = max(1, self.config.window_scale)
        if scale > 1:
            surface = pygame.transform.smoothscale(
                surface, (self.width // scale, self.height // scale)
            )
        self._window.blit(surface, self._origin)
        pygame.display.flip()

    def save_png(self, path: str | Path | None = None) -> Path | None:
        # Coerced rather than assumed: this is the one framebuffer method a
        # script calls directly, and passing a plain string is the obvious
        # thing to do. It used to fail on `target.parent` with an
        # AttributeError from three frames down, which reads like a bug in
        # the emulator rather than in the call.
        target = Path(path) if path is not None else None
        if target is None:
            if not self.config.image:
                return None
            target = Path(self.config.image)
            if not target.is_absolute():
                target = self.base_dir / target
        from PIL import Image

        image = Image.frombytes("RGB", (self.width, self.height), bytes(self.data))
        target.parent.mkdir(parents=True, exist_ok=True)
        image.save(target)
        log.info("wrote framebuffer %s to %s", self.name, target)
        return target


class FramebufferSet:
    """All configured framebuffers, plus the shared pygame event pump."""

    def __init__(self, configs: list[FramebufferConfig], base_dir: Path):
        self.by_name: dict[str, Framebuffer] = {}
        self.base_dir = base_dir
        for cfg in configs:
            self.by_name[cfg.name] = Framebuffer(cfg, base_dir)
        self._pygame_ready = False
        self.quit_requested = False

    def get(self, name: str) -> Framebuffer | None:
        return self.by_name.get(name)

    def require(self, name: str) -> Framebuffer:
        fb = self.by_name.get(name)
        if fb is None:
            known = ", ".join(self.by_name) or "none"
            raise KeyError(f"unknown framebuffer {name!r}; configured: {known}")
        return fb

    @property
    def windows(self) -> list[Framebuffer]:
        return [fb for fb in self.by_name.values() if fb.config.window]

    def open_windows(self) -> None:
        windows = self.windows
        if not windows:
            return
        try:
            pygame = load_pygame()
        except ImportError:
            log.error("pygame is not installed; framebuffer windows disabled")
            for fb in windows:
                fb.config.window = False
            return
        pygame.init()
        self._pygame_ready = True
        if len(windows) == 1:
            windows[0].open_window()
            return
        # pygame has exactly one display, so a second `set_mode` does not
        # open a second window -- it resizes the first, and both framebuffers
        # then paint over each other in it. Composite them side by side.
        sizes = [fb.window_size for fb in windows]
        width = sum(w for w, _ in sizes) + self.WINDOW_GAP * (len(windows) - 1)
        height = max(h for _, h in sizes)
        display = pygame.display.set_mode((width, height))
        pygame.display.set_caption("stm32emu - " + " | ".join(fb.name for fb in windows))
        x = 0
        for fb, (w, h) in zip(windows, sizes):
            fb.attach_window(display, (x, 0))
            log.info("framebuffer %s shown at x=%d (%dx%d)", fb.name, x, w, h)
            x += w + self.WINDOW_GAP

    #: Pixels between framebuffers sharing the display.
    WINDOW_GAP = 8

    def pump_events(self, cycles: int) -> None:
        """Redraw dirty windows and drain the event queue.

        Called from the emulator's pump. Without this the OS considers the
        window unresponsive.
        """
        if not self._pygame_ready:
            return
        pygame = load_pygame()

        for fb in self.windows:
            fb.maybe_redraw(cycles)

        for event in pygame.event.get():
            if event.type == pygame.QUIT:
                self.quit_requested = True
            elif event.type in (pygame.MOUSEBUTTONDOWN, pygame.MOUSEMOTION):
                if event.type == pygame.MOUSEMOTION and not any(event.buttons):
                    continue
                self._set_touch(event.pos, True)
            elif event.type == pygame.MOUSEBUTTONUP:
                self._set_touch(event.pos, False)
            elif event.type == pygame.KEYDOWN and event.key == pygame.K_ESCAPE:
                self.quit_requested = True

    def _set_touch(self, pos: tuple[int, int], pressed: bool) -> None:
        """Touch goes to the framebuffer under the pointer, in its own
        pixels. With several sharing the display, every one used to be told
        it had been touched at the same raw coordinates."""
        for fb in self.windows:
            scale = max(1, fb.config.window_scale)
            ox, oy = fb._origin
            w, h = fb.window_size
            inside = ox <= pos[0] < ox + w and oy <= pos[1] < oy + h
            if pressed and inside:
                fb.touch = ((pos[0] - ox) * scale, (pos[1] - oy) * scale)
            else:
                fb.touch = None

    def finish(self) -> None:
        for fb in self.by_name.values():
            try:
                if fb.config.window:
                    fb.redraw()
                fb.save_png()
            except Exception:
                log.exception("failed to finish framebuffer %s", fb.name)
        if self._pygame_ready:
            pygame = load_pygame()

            pygame.quit()
            self._pygame_ready = False

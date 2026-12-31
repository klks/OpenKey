# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared test fixtures."""

from __future__ import annotations

import logging
from pathlib import Path

import pytest
from keystone import KS_ARCH_ARM, KS_MODE_THUMB, Ks

from stm32emu.harness import Target

# The venv may live on a network share, where some launchers start the
# interpreter through Windows' extended-length path form and pygame's DLLs
# then refuse to load. The package handles this; do it once up front so any
# test module can `import pygame` at module scope.
from stm32emu.pygame_compat import preload_dlls

preload_dlls("pygame")

PROJECT_ROOT = Path(__file__).resolve().parent.parent
BOARDS = PROJECT_ROOT / "tests" / "boards"

#: Where test firmware is assembled to, and the stack it uses.
CODE_BASE = 0x0800_0400


@pytest.fixture(scope="session")
def ks() -> Ks:
    return Ks(KS_ARCH_ARM, KS_MODE_THUMB)


@pytest.fixture(scope="session")
def assemble(ks):
    """Assemble Thumb source to bytes at a given address."""

    def _assemble(source: str, address: int = CODE_BASE) -> bytes:
        encoding, _ = ks.asm(".syntax unified\n.thumb\n" + source, address)
        if encoding is None:
            raise AssertionError(f"failed to assemble:\n{source}")
        return bytes(encoding)

    return _assemble


@pytest.fixture(autouse=True)
def _isolate_root_logging():
    """Undo any logging setup a test performs.

    `cli.main` installs a console handler whose formatter holds the emulator it
    was built for, and nothing takes it off again. Left in place it formats
    every later record against a Unicorn instance that has been finished with
    -- which raises, expensively. That leak alone cost the suite 230 seconds
    before it was found, and it also let one test's verbosity change what
    another one logged.
    """
    root = logging.getLogger()
    before = list(root.handlers)
    level = root.level
    yield
    for handler in root.handlers:
        if handler not in before:
            try:
                handler.close()
            except Exception:
                pass
    root.handlers[:] = before
    root.setLevel(level)


@pytest.fixture
def make_target(assemble):
    """Build a Target running a snippet of hand-written Thumb.

    The snippet is placed at CODE_BASE and ends wherever you leave it; add a
    `b .` to park execution, and run with `stop_at_busy_loop=True`.
    """
    created: list[Target] = []

    def _make(
        mcu: str = "stm32f103c8",
        source: str = "b .",
        handlers: dict[int, str] | None = None,
        **kwargs,
    ) -> Target:
        target = Target.from_mcu(mcu, **kwargs)
        target.load(assemble(source, CODE_BASE), CODE_BASE)

        handler_addrs: dict[int, int] = {}
        offset = 0x0800_0800
        for exc, src in (handlers or {}).items():
            target.load(assemble(src, offset), offset)
            handler_addrs[exc] = offset
            offset += 0x100

        target.write_vector_table(CODE_BASE, handlers=handler_addrs)
        created.append(target)
        return target

    yield _make
    for target in created:
        target.finish()


@pytest.fixture(scope="session")
def demo_f103() -> Path:
    path = BOARDS / "bluepill" / "demo.bin"
    if not path.is_file():
        pytest.skip("demo firmware not built; run tools/make_demo_firmware.py")
    return path


@pytest.fixture(scope="session")
def demo_f407() -> Path:
    path = BOARDS / "f4discovery" / "demo.bin"
    if not path.is_file():
        pytest.skip("demo firmware not built; run tools/make_demo_firmware.py")
    return path


def run_until_halt(
    target: Target, max_instructions: int = 200_000, interrupt_period: int = 64
):
    """Run until the snippet parks in a busy loop, or the budget runs out.

    Interrupts are delivered between execution chunks, so `interrupt_period`
    bounds interrupt latency in instructions. Tests use a much smaller value
    than the CLI default so a short snippet can observe an interrupt at all.
    """
    return target.run(
        max_instructions=max_instructions,
        stop_at_busy_loop=True,
        interrupt_period=interrupt_period,
    )


#: A delay loop longer than the test interrupt period, so a pending interrupt
#: has a chance to be delivered while the snippet is still running.
DELAY = """
                movs r7, #100
        delay_%(tag)s:
                subs r7, r7, #1
                bne  delay_%(tag)s
"""


def delay(tag: str) -> str:
    return DELAY % {"tag": tag}

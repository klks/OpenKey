# SPDX-License-Identifier: GPL-3.0-or-later
"""Switches for the speed-ups.  Each has an environment variable; STM32EMU_FAST=0
turns all of them off, which is the original behaviour.
"""

from __future__ import annotations

import os

#: name -> (environment variable, what it does)
SPEEDUPS = {
    "waits": ("STM32EMU_SKIP_WAITS", "jump over loops that only wait"),
    "mmio": ("STM32EMU_FAST_MMIO", "one Python frame per MMIO access, cached writes"),
    "quiet": ("STM32EMU_QUIET", "`run` opens windows, writes PNGs and logs only if asked"),
}

MASTER = "STM32EMU_FAST"

_OFF = ("0", "off", "no", "false")


def enabled(name: str) -> bool:
    if os.environ.get(MASTER, "").lower() in _OFF:
        return False
    return os.environ.get(SPEEDUPS[name][0], "").lower() not in _OFF


def disable(name: str | None = None) -> None:
    """Turn one speed-up (or all) off for boards built from now on."""
    os.environ[SPEEDUPS[name][0] if name else MASTER] = "0"


def report(emulator) -> str:
    """What is switched on, and what is currently costing speed."""
    bus = emulator.machine.bus
    opts = emulator.options
    lines = ["speed-ups:"]
    for name, (var, text) in SPEEDUPS.items():
        on = enabled(name)
        if name == "waits":
            on = on and opts.skip_waits
        lines.append(f"  {name:<6} {'on ' if on else 'off'} {var:<20} {text}")
    waits = emulator.waits
    if waits is not None:
        lines.append(f"  waits skipped: {waits.skipped:,} instructions in {waits.plans:,} loops")

    slow = []
    if emulator._code_hook is not None:
        slow.append("per-instruction hook (tracing or single step): about 40x")
    if emulator._counting_blocks:
        slow.append("block hook (coverage or busy-loop detection): no wait skipping")
    if emulator.breakpoints:
        slow.append(f"{len(emulator.breakpoints)} breakpoint(s): a hook on each address")
    if emulator.watchpoints or opts.watch:
        slow.append("watchpoints")
    if bus.trace_level:
        slow.append(f"MMIO trace level {bus.trace_level}: no MMIO cache, no wait skipping")
    if bus.profiling:
        slow.append("MMIO profiling: no MMIO cache, no wait skipping")
    if emulator.gdb is not None:
        slow.append("GDB stub attached: no wait skipping")
    if emulator.gui is not None:
        slow.append("panel attached (redraws): no wait skipping")
    fbs = getattr(emulator.machine, "framebuffers", None)
    for fb in getattr(fbs, "by_name", {}).values():
        if fb.config.window:
            slow.append(f"framebuffer {fb.config.name}: live window redraw")
    if emulator.tracked_hooks:
        slow.append(f"{emulator.tracked_hooks} hook(s) added by the caller")
    import logging

    if logging.getLogger("stm32emu").isEnabledFor(logging.DEBUG):
        slow.append("DEBUG logging")
    lines.append("slowing this run:" + (" nothing" if not slow else ""))
    lines += [f"  {s}" for s in slow]
    return "\n".join(lines)

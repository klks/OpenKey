# SPDX-License-Identifier: GPL-3.0-or-later
"""Performance work that must not change behaviour: the LF downlink decoded
incrementally, DWT.CYCCNT advancing within a chunk, the panel's snapshot
status cached."""

from __future__ import annotations

import random
import time

from test_lf125 import _feed, _tag, _write_frame


def _frames(rng: random.Random, count: int) -> list[list[int]]:
    """A mixed stream: plain and passworded writes, reads, junk lengths."""
    out = []
    for _ in range(count):
        kind = rng.choice(["write", "pwd", "read", "junk"])
        data = [rng.getrandbits(1) for _ in range(32)]
        block = rng.randrange(8)
        if kind == "write":
            out.append(_write_frame(block, data))
        elif kind == "pwd":
            out.append(_write_frame(block, data, [rng.getrandbits(1) for _ in range(32)]))
        elif kind == "read":
            out.append([1, 0, 0] + [(block >> (2 - i)) & 1 for i in range(3)])
        else:
            out.append([rng.getrandbits(1) for _ in range(rng.randrange(1, 20))])
    return out


def _old_apply(tag):
    """t5577_apply as it was: re-frame the whole history (the uncached
    framing path -- any tolerance but the cached one takes it) and apply
    every frame again, open tail included."""
    tag.dl_foreign = 0
    frames = tag.downlink_frames(tolerance=0.25 + 1e-12, strict=False)
    decoded = [tag._t5577_frame(bits) for bits in frames]
    tag._t5577_replay()
    return decoded


def test_incremental_apply_matches_the_old_full_redecode():
    """Edge by edge, the incremental apply must leave the tag exactly where
    re-decoding the whole history did -- including the effects of a frame
    applied while still open, which both do on the same schedule."""
    rng = random.Random(1234)
    frames = _frames(rng, 40)
    fed = _tag()
    _feed(fed, frames)
    edges = fed._dl_edges

    old, new = _tag(), _tag()
    old._dl_edges, new._dl_edges = [], []
    new._dl_cache_clear()
    for i, edge in enumerate(edges):
        old._dl_edges.append(edge)
        new._dl_edges.append(edge)
        want, got = _old_apply(old), new.t5577_apply()
        assert got == want, f"decoded list differs after edge {i}"
        assert new.t5577_blocks == old.t5577_blocks, f"blocks differ after edge {i}"
        assert new.t5577_read_addr == old.t5577_read_addr
        assert new.dl_foreign == old.dl_foreign


def test_apply_cost_does_not_grow_with_history():
    rng = random.Random(7)
    tag = _tag()
    _feed(tag, _frames(rng, 400))
    edges, tag._dl_edges = tag._dl_edges, []
    tag._dl_cache_clear()
    start = time.perf_counter()
    for edge in edges:
        tag._dl_edges.append(edge)
        tag.t5577_apply()
    # ~20k edges. Re-decoding the whole history per edge took minutes; this
    # is linear and takes well under the bound.
    assert time.perf_counter() - start < 30


def test_cyccnt_moves_within_a_chunk(make_target):
    """`CYCCNT = 0; nop; nop; nop; if (CYCCNT == 0)` -- the usual "is the
    counter running?" check -- used to fail, because the clock only moves
    between chunks."""
    target = make_target(
        source="""
            ldr  r0, =0xE0001000
            movs r1, #1
            str  r1, [r0]              @ CYCCNTENA
            movs r1, #0
            str  r1, [r0, #4]          @ CYCCNT = 0
            nop
            nop
            ldr  r2, [r0, #4]
            ldr  r3, [r0, #4]
            b .
        """,
    )
    target.run(max_instructions=10_000, stop_at_busy_loop=True, interrupt_period=2000)
    r2, r3 = target.reg("r2"), target.reg("r3")
    assert 0 < r2 < r3, (r2, r3)
    dwt = target.peripheral("DWT")
    assert dwt.peek(target.system, dwt.OFF_CYCCNT) == dwt.peek(target.system, dwt.OFF_CYCCNT)


def test_the_panel_does_not_stat_the_snapshot_per_frame(make_target, monkeypatch):
    import os
    from pathlib import Path

    os.environ.setdefault("SDL_VIDEODRIVER", "dummy")
    from stm32emu.gui import attach_gui

    target = make_target(mcu="stm32f401rc", framebuffers=[
        {"name": "LCD", "width": 32, "height": 24, "mode": "rgb565"}])
    target.reset()
    gui = attach_gui(target.emulator, target.framebuffers)
    try:
        calls = []
        real = Path.stat
        monkeypatch.setattr(Path, "stat", lambda self, *a, **k: calls.append(self) or real(self, *a, **k))
        for _ in range(3):
            gui.draw()
        assert not [p for p in calls if p.name == "panel.snap"]
    finally:
        gui.close()

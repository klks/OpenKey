# SPDX-License-Identifier: GPL-3.0-or-later
"""A breakpoint set on code that has ALREADY RUN must still fire.

*** THIS IS THE FAILURE MODE, AND IT IS SILENT AND BACKWARDS. ***  Unicorn bakes
hook calls into a translated block, so `uc_hook_add` only affects code
translated *after* the call.  A breakpoint on a function that has never executed
therefore works, and a breakpoint on the function you have been watching go past
for the last ten minutes does nothing at all -- `run_to` returns False, which
reads exactly like "the firmware never got there".

*** AND IT IS INTERMITTENT, WHICH IS WHY IT SURVIVED. ***  `TestRawUnicorn`
shows the miss depends on where the translated block happens to END: the same
code, hooked at the same address, is seen or missed according to the `until`
address the run was started with.  So a caller cannot conclude "run_to works
here, so run_to works" -- one shape of run can be fine while the next is blind.

`Emulator._flush_translation_cache` is the fix; this file is what says it is
still there.
"""

from __future__ import annotations

import pytest
from conftest import CODE_BASE, run_until_halt
from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, UC_PROT_ALL, Uc

# Four moves and a park.  `first` runs before the breakpoint is set; the
# breakpoint then goes on `second`, which the loop re-enters.
SOURCE = """
    movs r0, #0
loop:
    adds r0, #1
    movs r1, #2
second:
    movs r2, #3
    cmp  r0, #20
    blt  loop
    b .
"""
SECOND = CODE_BASE + 6          # the `movs r2, #3` above


class TestRawUnicorn:
    """The mechanism, with no emulator around it.

    Kept because a future unicorn that stops needing the flush should show up
    HERE, as a test that no longer reproduces, rather than as this file quietly
    testing nothing.
    """

    BASE = 0x1000

    def _uc(self, nbytes):
        uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        uc.mem_map(self.BASE, 0x1000, UC_PROT_ALL)
        uc.mem_write(self.BASE, b"\x00\xbf" * (nbytes // 2))   # nop
        return uc

    def _probe(self, nbytes, until_off, flush):
        uc = self._uc(nbytes)
        uc.emu_start(self.BASE | 1, self.BASE + until_off, count=16)  # translate
        hits = []
        uc.hook_add(UC_HOOK_CODE, lambda u, a, s, x: hits.append(a),
                    begin=self.BASE + 2, end=self.BASE + 2)
        if flush:
            uc.ctl_flush_tb()
        uc.emu_start(self.BASE | 1, self.BASE + until_off, count=16)
        return len(hits)

    #: (bytes mapped, `until` offset).  These differ ONLY in where the run is
    #: told to stop, which is what moves the translated block's end.
    SHAPES = [(1024, 1024), (128, 128), (128, 1024)]

    def test_some_shape_misses_without_a_flush(self):
        missed = [s for s in self.SHAPES if self._probe(*s, flush=False) == 0]
        assert missed, (
            "no shape missed the late hook: unicorn may now invalidate on "
            "hook_add.  Check before removing _flush_translation_cache - and "
            "keep the stm32emu-level test either way")

    @pytest.mark.parametrize("nbytes,until_off", SHAPES)
    def test_every_shape_fires_after_a_flush(self, nbytes, until_off):
        assert self._probe(nbytes, until_off, flush=True) == 1


class TestBreakpointAfterExecution:
    """The property a caller actually depends on."""

    def test_run_to_reaches_code_that_has_already_run(self, make_target):
        target = make_target(source=SOURCE)

        # Run first: this translates the loop with no code hook in it.
        run_until_halt(target, max_instructions=2_000)
        assert target.reg("r2") == 3, "the snippet never reached `second`"

        # Now do it again from the top, with a breakpoint on code the
        # translation cache already holds.
        target.set_reg("pc", CODE_BASE)
        target.set_reg("r0", 0)
        assert target.run_to(SECOND, max_instructions=2_000), (
            "run_to did not stop at an address that had already executed - "
            "the translation cache still holds an un-hooked copy of the block")
        assert target.reg("pc") & ~1 == SECOND

    def test_a_watchpoint_does_not_need_the_flush(self, make_target):
        """CHARACTERISATION, not a gate - and it is why the flush is code-only.

        Unicorn checks MEMORY hooks at run time instead of baking them into
        the translated block, so a watchpoint set on an address the snippet
        has already written fires with or without a flush.  A flush was added
        to `set_watchpoint`/`clear_watchpoint` while chasing this and taken
        back out when it was measured to gate nothing.  This test passes
        either way BY DESIGN; what it is here to catch is a future unicorn
        that starts baking memory hooks in too, at which point it fails and
        the flush belongs there after all.
        """
        source = """
            ldr  r1, =0x20000100
            movs r0, #1
        again:
            str  r0, [r1]
            adds r0, #1
            cmp  r0, #10
            blt  again
            b .
        """
        target = make_target(source=source)
        run_until_halt(target, max_instructions=2_000)
        assert target.read_u32(0x20000100) == 9

        target.set_reg("pc", CODE_BASE)
        assert target.watch_at(0x20000100, 4, "write")
        target.run(max_instructions=target.stats.instructions + 2_000)
        assert target.stopped_at_watchpoint is not None, (
            "unicorn no longer honours a memory hook added after the store's "
            "block was translated - watchpoints now need the same flush the "
            "code hook gets (Emulator._flush_translation_cache)")

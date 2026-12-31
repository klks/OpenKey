# SPDX-License-Identifier: GPL-3.0-or-later
"""Semihosting calls the review found answered wrongly."""

from __future__ import annotations

from conftest import run_until_halt

SRAM_END = 0x2000_5000          # STM32F103C8


def test_an_abort_is_not_a_clean_exit(make_target):
    """ADP_Stopped_RunTimeError (abort, a failed assert) carries no status on
    plain SYS_EXIT; reporting 0 let a failing self-test pass."""
    target = make_target(source="""
        movs r0, #0x18
        ldr  r1, =0x20023
        bkpt 0xab
        b .
    """)
    target.run(max_instructions=10_000)
    assert target.semihosting.exit_code not in (None, 0)


def test_iserror_is_about_negative_statuses(make_target):
    target = make_target(source="""
        ldr  r1, =0x20000100
        movs r0, #8
        bkpt 0xab
        mov  r4, r0
        ldr  r1, =0x20000104
        movs r0, #8
        bkpt 0xab
        mov  r5, r0
        b .
    """)
    target.write_u32(0x2000_0100, 5)             # a byte count: fine
    target.write_u32(0x2000_0104, 0xFFFF_FFFF)   # -1: an error
    run_until_halt(target)
    assert (target.reg("r4"), target.reg("r5")) == (0, 1)


def test_a_string_at_the_top_of_sram_is_printed(make_target):
    """WRITE0 read 64 bytes at a time and failed on a string within 64 bytes
    of the end of a mapped region -- where the stack, and so a local buffer,
    lives."""
    target = make_target(source=f"""
        ldr  r1, ={SRAM_END - 3:#x}
        movs r0, #4
        bkpt 0xab
        b .
    """)
    target.write(SRAM_END - 3, b"hi\0")
    run_until_halt(target)
    target.semihosting.flush()
    assert b"hi" in bytes(target.semihosting.output)

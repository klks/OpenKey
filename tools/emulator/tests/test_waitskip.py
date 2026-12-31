# SPDX-License-Identifier: GPL-3.0-or-later
"""Wait skipping and the fast MMIO path: same machine, less work."""

from __future__ import annotations

import pytest
from unicorn import UC_HOOK_CODE
from unicorn import arm_const as ac

from stm32emu import speed
from stm32emu.emulator import StopReason

CODE_BASE = 0x0800_0400
REGS = [ac.UC_ARM_REG_R0 + i for i in range(13)] + [
    ac.UC_ARM_REG_SP, ac.UC_ARM_REG_LR, ac.UC_ARM_REG_PC, ac.UC_ARM_REG_XPSR]

TIM2 = 0x4000_0000
SYSTICK = 0xE000_E010

#: TIM2 free-running: update every 30 000 cycles.
TIM_ON = f"""
        ldr r0, ={TIM2:#x}
        movs r1, #29
        str r1, [r0, #0x28]
        movw r1, #999
        str r1, [r0, #0x2c]
        movs r1, #1
        str r1, [r0, #0]
        movs r1, #0
        str r1, [r0, #0x10]
"""

COUNTDOWN = """
        movw r0, #0x8000
        movt r0, #2
loop:   subs r0, r0, #1
        bne loop
        movs r5, #7
        b .
"""

#: A `volatile` delay loop.
STACK_COUNT = """
        sub sp, sp, #16
        movw r3, #0x7000
        str r3, [sp, #4]
loop:   ldr r3, [sp, #4]
        subs r2, r3, #1
        str r2, [sp, #4]
        cmp r3, #0
        bne loop
        b .
"""

#: delay_ms: timeout counter around a timer flag.
TIMER_POLL = TIM_ON + """
        movs r4, #3
outer:  movw r3, #0x2d00
        movt r3, #0x131
        b test
loop:   subs r3, #1
        beq done
test:   ldrh r2, [r0, #0x10]
        lsls r2, r2, #31
        bpl loop
done:   movs r2, #0
        str r2, [r0, #0x10]
        subs r4, #1
        bne outer
        b .
"""

#: Times out before the flag: the counter must end the loop.
TIMEOUT = TIM_ON + """
        movw r3, #900
loop:   ldr r2, [r0, #0x10]
        subs r3, #1
        beq done
        tst r2, #1
        beq loop
done:   b .
"""

#: at_cmd_send_expect: watchdog kicked while a tick word is compared.
KICKING = f"""
        ldr r5, =0x20000100
        ldr r6, =0x20000104
        movs r0, #0
        str r0, [r5]
        str r0, [r6]
        ldr r0, ={SYSTICK:#x}
        movw r1, #4999
        str r1, [r0, #4]
        movs r1, #7
        str r1, [r0]
        movs r4, #40
        b test
loop:   bl kick
        ldrb r3, [r5]
        cmp r3, #1
        beq done
test:   ldr r3, [r6]
        cmp r4, r3
        bhi loop
done:   b .
kick:   ldr r3, =0x40003000
        movw r2, #0xaaaa
        str r2, [r3]
        bx lr
"""
TICK = """
        ldr r0, =0x20000104
        ldr r1, [r0]
        adds r1, #1
        str r1, [r0]
        bx lr
"""

@pytest.fixture(autouse=True)
def _switches_on(monkeypatch):
    for var in (speed.MASTER, *(v for v, _ in speed.SPEEDUPS.values())):
        monkeypatch.delenv(var, raising=False)



def state(target):
    ram = bytes(target.uc.mem_read(0x2000_0000, 0x5000))
    periph = {p.name: {k: v for k, v in vars(p).items()
                       if isinstance(v, (int, list, dict))}
              for p in target.machine.bus}
    return (target.uc.reg_read_batch(REGS), ram, target.stats.instructions,
            target.emulator.cycles, target.stats.exceptions_taken, periph)


def both(make_target, budgets, period=200, **kwargs):
    """Run with and without skipping, compare at every budget."""
    fast = make_target(**kwargs)
    slow = make_target(**kwargs)
    slow.emulator.waits = None
    for budget in budgets:
        fast.run(max_instructions=budget, interrupt_period=period)
        slow.run(max_instructions=budget, interrupt_period=period)
        assert state(fast) == state(slow), f"differ at {budget}"
    return fast


BUDGETS = [1, 77, 1000, 5003, 40_000, 40_001, 123_456, 300_000, 700_000]


@pytest.mark.parametrize("period", [50, 64, 199, 2000])
@pytest.mark.parametrize("source", [COUNTDOWN, STACK_COUNT, TIMER_POLL, TIMEOUT],
                         ids=["countdown", "stack", "timer", "timeout"])
def test_same_state_and_actually_skipped(make_target, source, period):
    fast = both(make_target, BUDGETS, period, source=source)
    assert fast.emulator.waits.skipped > 0


@pytest.mark.parametrize("period", [64, 2000])
def test_watchdog_kick_loop_ended_by_an_interrupt(make_target, period):
    fast = both(make_target, BUDGETS, period, source=KICKING, handlers={15: TICK})
    assert fast.emulator.waits.skipped > 0
    assert fast.machine.bus.get("IWDG").kicks > 1000
    assert fast.stats.exceptions_taken >= 40


def test_every_chunk_boundary_matches(make_target):
    """A pump callback sees the same machine at every boundary."""
    fast = make_target(source=TIMER_POLL)
    slow = make_target(source=TIMER_POLL)
    slow.emulator.waits = None
    seen = {}
    for name, target in (("fast", fast), ("slow", slow)):
        log = seen[name] = []
        target.emulator.pump_callbacks.append(
            lambda log=log, t=target: log.append(t.uc.reg_read_batch(REGS)))
        target.run(max_instructions=200_000, interrupt_period=199)
    assert fast.emulator.waits.skipped > 0
    assert seen["fast"] == seen["slow"]


#: Loops that look like waits but do something.
SIDE_EFFECTS = {
    "toggles a pin": """
        ldr r0, =0x40010c0c
        movw r3, #5000
loop:   ldr r1, [r0]
        eor r1, r1, #1
        str r1, [r0]
        subs r3, #1
        bne loop
        b .
""",
    "fills a buffer": """
        ldr r0, =0x20000200
        movw r3, #900
loop:   str r3, [r0], #4
        subs r3, #1
        bne loop
        b .
""",
    "sums": """
        movs r1, #0
        movw r3, #9000
loop:   adds r1, r1, r3
        subs r3, #1
        bne loop
        b .
""",
    "sends bytes": """
        ldr r0, =0x40013800
        movw r3, #900
loop:   str r3, [r0, #4]
        subs r3, #1
        bne loop
        b .
""",
    "reads the data register": """
        ldr r0, =0x40013000
        movw r3, #900
loop:   ldr r1, [r0, #0xc]
        subs r3, #1
        bne loop
        b .
""",
}


@pytest.mark.parametrize("name", SIDE_EFFECTS)
def test_a_loop_with_an_effect_is_not_skipped(make_target, name):
    fast = both(make_target, [3000, 20_000, 60_000], source=SIDE_EFFECTS[name])
    # The closing `b .` is a real wait, the loop before it is not.
    waits = fast.emulator.waits
    assert fast.uc.reg_read(ac.UC_ARM_REG_R3) == 0
    assert waits.skipped <= 60_000 - 3 * 900       # only the closing `b .`


def test_a_dma_transfer_ends_the_poll_at_the_same_point(make_target):
    """DMA copies the flag the loop waits for, from a pump."""
    source = """
        ldr r0, =0x20000300
        movs r1, #0
        str r1, [r0]
        movs r1, #1
        str r1, [r0, #4]
        ldr r2, =0x40020000
        adds r3, r0, #4
        str r3, [r2, #0x10]
        str r0, [r2, #0x14]
        movs r1, #1
        str r1, [r2, #0x0c]
        movw r1, #0x4001
        str r1, [r2, #0x08]
loop:   ldr r1, [r0]
        cmp r1, #0
        beq loop
        b .
"""
    both(make_target, [100, 2000, 9000], source=source)


@pytest.mark.parametrize("how", ["breakpoint", "hook", "stop_at"])
def test_nothing_watching_the_loop_is_skipped_over(make_target, how):
    fast = make_target(source=COUNTDOWN)
    inside = CODE_BASE + 8                  # the `subs`
    hits = []
    if how == "hook":
        fast.uc.hook_add(UC_HOOK_CODE, lambda *a: hits.append(1), begin=inside, end=inside)
        fast.run(max_instructions=1000, interrupt_period=64)
        assert len(hits) > 400
    elif how == "breakpoint":
        fast.break_at(inside)
        fast.run(max_instructions=100_000, interrupt_period=64)
        assert fast.stats.stop_reason == StopReason.GDB
    else:
        fast.run(max_instructions=100_000, stop_at=inside, interrupt_period=64)
        assert fast.stats.stop_reason == StopReason.STOP_ADDRESS
    assert fast.emulator.waits.skipped == 0


def test_a_hang_is_still_reported(make_target):
    target = make_target(source="b .")
    target.run(max_instructions=10**7, stop_at_busy_loop=True)
    assert target.stats.stop_reason == StopReason.BUSY_LOOP


def test_an_endless_wait_still_runs_out_of_budget(make_target):
    fast = make_target(source="loop: b loop")
    fast.run(max_instructions=50_000_000)
    assert fast.stats.stop_reason == StopReason.MAX_INSTRUCTIONS
    assert fast.stats.instructions == 50_000_000
    assert fast.emulator.waits.skipped > 49_000_000


def test_the_master_switch(make_target, monkeypatch):
    monkeypatch.setenv(speed.MASTER, "0")
    target = make_target(source=COUNTDOWN)
    assert target.emulator.waits is None
    assert "off" in target.emulator.speed_report()


def test_report_names_what_slows(make_target):
    target = make_target(source="b .")
    assert "slowing this run: nothing" in target.emulator.speed_report()
    target.profiling = True
    assert "MMIO profiling" in target.emulator.speed_report()

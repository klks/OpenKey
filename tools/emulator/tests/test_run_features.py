# SPDX-License-Identifier: GPL-3.0-or-later
"""Following a firmware reset, delivering faults to the firmware, taking a
software-pended exception at once, and RCC's reset values and reset cause."""

from __future__ import annotations

from conftest import run_until_halt

from stm32emu.emulator import StopReason
from stm32emu.peripherals.core import EXC_PENDSV, EXC_SYSTICK

ICSR = 0xE000_ED04
AIRCR = 0xE000_ED0C
SHCSR = 0xE000_ED24
CFSR = 0xE000_ED28
HFSR = 0xE000_ED2C
BFAR = 0xE000_ED38
STIR = 0xE000_EF00
NVIC_ISER0 = 0xE000_E100
MRS_R2_MSP = ".short 0xf3ef\n.short 0x8208\n"


def r(target, addr):
    return target.machine.bus.read(target.system, addr, 4)


class TestImmediateDelivery:
    def test_pendsv_is_taken_before_the_next_instruction(self, make_target):
        """portYIELD: set PENDSVSET, dsb, isb -- and the switch has happened.
        With a 2000-instruction chunk the handler used to run up to 2000
        instructions later, so this read the old r5."""
        target = make_target(
            source=f"""
                movs r5, #0
                ldr  r0, ={ICSR:#x}
                ldr  r1, =0x10000000        @ PENDSVSET
                str  r1, [r0]
                dsb
                isb
                mov  r4, r5
                b .
            """,
            handlers={EXC_PENDSV: "movs r5, #0x42\n bx lr"},
        )
        run_until_halt(target, interrupt_period=2000)
        assert target.reg("r4") == 0x42

    def test_stir_is_taken_at_once(self, make_target):
        target = make_target(
            source=f"""
                movs r5, #0
                ldr  r0, ={NVIC_ISER0:#x}
                movs r1, #8                 @ IRQ3
                str  r1, [r0]
                ldr  r0, ={STIR:#x}
                movs r1, #3
                str  r1, [r0]
                mov  r4, r5
                b .
            """,
            handlers={16 + 3: "movs r5, #0x33\n bx lr"},
        )
        run_until_halt(target, interrupt_period=2000)
        assert target.reg("r4") == 0x33

    def test_a_masked_pend_does_not_cut_the_chunk(self, make_target):
        target = make_target(
            source=f"""
                cpsid i
                ldr  r0, ={ICSR:#x}
                ldr  r1, =0x10000000
                str  r1, [r0]
                movs r4, #1
                b .
            """,
            handlers={EXC_PENDSV: "movs r4, #9\n bx lr"},
        )
        run_until_halt(target, interrupt_period=2000)
        assert target.reg("r4") == 1
        assert target.machine.nvic.pending & (1 << EXC_PENDSV)

    def test_a_yield_loop_does_not_freeze_the_clock(self, make_target):
        """Each delivery cut is charged half a chunk. Charging nothing would
        stop the clock under a task that yields in a loop, and the SysTick
        that should interrupt it would never come."""
        target = make_target(
            source=f"""
                ldr  r0, ={ICSR:#x}
                ldr  r1, =0x10000000
            loop:
                str  r1, [r0]
                b    loop
            """,
            handlers={
                EXC_PENDSV: "bx lr",
                EXC_SYSTICK: """
                    ldr  r2, =0x20000100
                    ldr  r3, [r2]
                    adds r3, #1
                    str  r3, [r2]
                    bx   lr
                """,
            },
        )
        systick = target.machine.systick
        systick.reload = 9999
        systick.ctrl = systick.CTRL_ENABLE | systick.CTRL_TICKINT | systick.CTRL_CLKSOURCE
        target.run(max_instructions=200_000, timeout=30)
        assert target.read_u32(0x2000_0100) > 0


COUNT_RESETS = f"""
    ldr  r0, =0x20000100
    ldr  r1, [r0]
    adds r1, #1
    str  r1, [r0]
    cmp  r1, #3
    bge  done
    ldr  r0, ={AIRCR:#x}
    ldr  r1, =0x05FA0004
    str  r1, [r0]
    b .
done:
    b .
"""


class TestFollowReset:
    def test_the_firmware_comes_back_through_the_reset_vector(self, make_target):
        target = make_target(source=COUNT_RESETS, follow_reset=True)
        target.write_u32(0x2000_0100, 0)
        stats = run_until_halt(target)
        assert stats.stop_reason == StopReason.BUSY_LOOP
        assert target.read_u32(0x2000_0100) == 3, "RAM survives a system reset"
        assert target.emulator.resets_followed == 2

    def test_rcc_reports_a_software_reset(self, make_target):
        target = make_target(source=COUNT_RESETS, follow_reset=True)
        target.write_u32(0x2000_0100, 0)
        run_until_halt(target)
        rcc = target.peripheral("RCC")
        assert rcc.reset_flags() & rcc.SFTRSTF

    def test_without_the_option_it_still_stops(self, make_target):
        target = make_target(source=COUNT_RESETS)
        target.write_u32(0x2000_0100, 0)
        assert target.run(max_instructions=10_000).stop_reason == StopReason.RESET


class TestRcc:
    def test_f4_registers_start_at_their_reset_values(self, make_target):
        target = make_target(mcu="stm32f407vg")
        assert r(target, 0x4002_3804) == 0x2400_3010      # PLLCFGR, RM0090
        assert r(target, 0x4002_3874) == 0x0E00_0000      # CSR: BOR, PIN, POR

    def test_f1_power_on_flags_and_rmvf(self, make_target):
        target = make_target()
        assert r(target, 0x4002_1024) & 0xFE00_0000 == 0x0C00_0000
        target.machine.bus.write(target.system, 0x4002_1024, 4, 1 << 24)   # RMVF
        assert r(target, 0x4002_1024) & 0xFE00_0000 == 0

    def test_a_pin_reset_sets_only_pinrstf(self, make_target):
        target = make_target()
        target.reset()
        target.machine.bus.write(target.system, 0x4002_1024, 4, 1 << 24)
        target.reset()                                    # e.g. the panel's Reset
        assert r(target, 0x4002_1024) & 0xFE00_0000 == 1 << 26


class TestFaultDelivery:
    HANDLER = MRS_R2_MSP + """
        ldr  r7, [r2, #24]          @ stacked PC
        movs r6, #{tag}
        b .
    """

    def test_undefined_instruction_escalates_to_hardfault(self, make_target):
        target = make_target(
            source=".short 0xde00\n b .",          # udf #0
            handlers={3: self.HANDLER.format(tag=3)},
            fault_exceptions=True,
        )
        run_until_halt(target)
        assert target.reg("r6") == 3
        assert r(target, CFSR) & (1 << 16), "UFSR.UNDEFINSTR"
        assert r(target, HFSR) & (1 << 30), "HFSR.FORCED: UsageFault was disabled"
        assert target.reg("r7") == 0x0800_0400, "stacked PC is the faulting insn"

    def test_enabled_usagefault_gets_it_directly(self, make_target):
        target = make_target(
            source=f"""
                ldr  r0, ={SHCSR:#x}
                ldr  r1, =0x40000           @ USGFAULTENA
                str  r1, [r0]
                .short 0xde00
                b .
            """,
            handlers={6: self.HANDLER.format(tag=6), 3: self.HANDLER.format(tag=3)},
            fault_exceptions=True,
        )
        run_until_halt(target)
        assert target.reg("r6") == 6

    def test_a_strict_memory_access_is_a_busfault(self, make_target):
        target = make_target(
            source="""
                ldr  r0, =0xC0000000
                ldr  r1, [r0]
                b .
            """,
            handlers={3: self.HANDLER.format(tag=3)},
            fault_exceptions=True, auto_map=False,
        )
        run_until_halt(target)
        assert target.reg("r6") == 3
        assert r(target, CFSR) & ((1 << 9) | (1 << 15)) == (1 << 9) | (1 << 15)
        assert r(target, BFAR) == 0xC000_0000

    def test_without_the_option_a_fault_stops_the_run(self, make_target):
        target = make_target(source=".short 0xde00\n b .", handlers={3: "b ."})
        assert run_until_halt(target).stop_reason == StopReason.ERROR

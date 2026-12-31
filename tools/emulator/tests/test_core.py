# SPDX-License-Identifier: GPL-3.0-or-later
"""Memory decoding, GPIO, and the interrupt controller."""

from __future__ import annotations

import pytest
from conftest import delay, run_until_halt

from stm32emu.peripherals.bus import bitband_decode
from stm32emu.peripherals.core import EXC_IRQ0, EXC_PENDSV, EXC_SYSTICK


class TestBitBand:
    def test_peripheral_alias_decode(self):
        # Byte 0 of the peripheral region, bit 0.
        assert bitband_decode(0x4200_0000) == (0x4000_0000, 0)
        # Each byte is aliased by 32 bytes; each bit by 4.
        assert bitband_decode(0x4200_0004) == (0x4000_0000, 1)
        assert bitband_decode(0x4200_001C) == (0x4000_0000, 7)
        assert bitband_decode(0x4200_0020) == (0x4000_0001, 0)

    def test_sram_alias_decode(self):
        assert bitband_decode(0x2200_0000) == (0x2000_0000, 0)
        assert bitband_decode(0x2200_009C) == (0x2000_0004, 7)

    def test_non_alias_addresses_pass_through(self):
        for addr in (0x0800_0000, 0x2000_0000, 0x4000_0000, 0xE000_E010):
            assert bitband_decode(addr) is None

    def test_bit_number_never_exceeds_seven(self):
        """Regression: bit-band addresses a *byte*, so the bit is 0..7."""
        for offset in range(0, 0x400, 4):
            _, bit = bitband_decode(0x4200_0000 + offset)
            assert 0 <= bit <= 7

    def test_peripheral_bitband_write_sets_one_bit(self, make_target):
        """Writing a bit-band alias must not disturb the other bits."""
        # GPIOD ODR (F4) = 0x40020C14. Bit 13 is byte 0x40020C15 bit 5.
        alias = 0x4200_0000 + (0x2_0C15 * 32) + (5 * 4)
        target = make_target(
            mcu="stm32f407vg",
            source=f"""
                movw r0, #0x0C00
                movt r0, #0x4002          // GPIOD
                movw r1, #0x0000
                movt r1, #0x5500          // MODER: pins 12-15 output
                str  r1, [r0, #0]
                movw r1, #0x1000
                str  r1, [r0, #0x18]      // BSRR: set PD12
                movw r2, #{alias & 0xFFFF}
                movt r2, #{alias >> 16}
                movs r1, #1
                str  r1, [r2]             // set PD13 through the alias
                ldr  r4, [r0, #0x14]      // ODR
                ldr  r5, [r2]             // read the same bit back
                movs r1, #0
                str  r1, [r2]             // clear it again
                ldr  r6, [r0, #0x14]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0x3000, "bit-band set should add bit 13 to bit 12"
        assert target.reg("r5") == 1
        assert target.reg("r6") == 0x1000, "bit-band clear must leave bit 12 alone"

    def test_sram_bitband_roundtrip(self, make_target):
        alias = 0x2200_0000 + (0x10 * 32) + (3 * 4)  # 0x20000010 bit 3
        target = make_target(
            source=f"""
                movw r0, #0x0000
                movt r0, #0x2000
                movs r1, #0
                str  r1, [r0, #0x10]
                movw r2, #{alias & 0xFFFF}
                movt r2, #{alias >> 16}
                movs r1, #1
                str  r1, [r2]
                ldr  r4, [r0, #0x10]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0x08


class TestMmioFastPath:
    """`PeripheralBus.read` caches the address decode.

    Firmware busy-waiting on a status register hits one address millions of
    times, so the decode is done once and remembered. A stale entry would be silent, so
    these check it agrees with the slow path and is invalidated when it must be.
    """

    TIM_SR = 0x4001_4810          # TIM11_SR on an F4

    @pytest.fixture
    def bus(self, make_target):
        target = make_target(mcu="stm32f401rc", source="b .")
        return target, target.machine.bus

    def test_it_agrees_with_the_slow_path(self, bus):
        target, b = bus
        for addr, size in (
            (self.TIM_SR, 4), (self.TIM_SR, 2), (self.TIM_SR, 1),
            (self.TIM_SR + 1, 1), (self.TIM_SR + 2, 2), (self.TIM_SR + 3, 1),
            (0x4002_0000, 4), (0x4002_0014, 2),
        ):
            b._fast.clear()
            slow = b._read_slow(target.system, addr, size)
            b._fast.clear()
            b.read(target.system, addr, size)        # populate
            fast = b.read(target.system, addr, size)  # now cached
            assert fast == slow, f"0x{addr:08x} size {size}"

    def test_the_second_read_is_cached(self, bus):
        target, b = bus
        b._fast.clear()
        b.read(target.system, self.TIM_SR, 2)
        assert self.TIM_SR in b._fast

    def test_it_tracks_a_changing_register(self, bus):
        """Caching the decode must not cache the value."""
        target, b = bus
        tim = b.find(self.TIM_SR)
        tim.sr = 0
        assert b.read(target.system, self.TIM_SR, 2) == 0
        tim.sr = 1
        assert b.read(target.system, self.TIM_SR, 2) == 1

    def test_enabling_tracing_invalidates_it(self, bus):
        """Otherwise an address cached earlier would bypass the trace."""
        target, b = bus
        b.read(target.system, self.TIM_SR, 2)
        assert b._fast
        b.trace_level = 3
        assert not b._fast

    def test_traced_addresses_are_not_cached(self, bus):
        target, b = bus
        b.trace_level = 3
        b.read(target.system, self.TIM_SR, 2)
        assert not b._fast, "tracing must see every access"
        b.trace_level = 0

    def test_bitband_is_never_fast_pathed(self, bus):
        """Bit-band aliases route back through the bus and must not be cached
        as if they were plain registers."""
        target, b = bus
        alias = 0x4228_0000
        b.read(target.system, alias, 4)
        assert alias not in b._fast

    def test_the_cache_is_bounded(self, bus):
        target, b = bus
        b._fast = {i: None for i in range(65536)}
        b.read(target.system, self.TIM_SR, 2)
        assert len(b._fast) == 65536, "must not grow without limit"


class TestGpioF1:
    def test_crl_configures_output_and_idr_follows_odr(self, make_target):
        target = make_target(
            source="""
                movw r0, #0x1000
                movt r0, #0x4001          // GPIOC
                movw r1, #0x0000
                movt r1, #0x0030          // CRH: PC13 output 50MHz push-pull
                str  r1, [r0, #4]
                movs r1, #1
                lsls r1, r1, #13
                str  r1, [r0, #0x10]      // BSRR set
                ldr  r4, [r0, #8]         // IDR
                lsls r1, r1, #16
                str  r1, [r0, #0x10]      // BSRR reset (high half)
                ldr  r5, [r0, #8]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0x2000
        assert target.reg("r5") == 0x0000

    def test_brr_clears_bits(self, make_target):
        target = make_target(
            source="""
                movw r0, #0x1000
                movt r0, #0x4001
                movw r1, #0x3333          // CRL: PC0-3 outputs
                str  r1, [r0, #0]
                movs r1, #0x0F
                str  r1, [r0, #0x0C]      // ODR = 0x0F
                movs r1, #0x05
                str  r1, [r0, #0x14]      // BRR: clear bits 0 and 2
                ldr  r4, [r0, #0x0C]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0x0A

    def test_input_pin_reads_external_level(self, make_target):
        target = make_target(source="b .")
        target.set_pin("PA3", True)
        assert target.pin("PA3") is True
        target.set_pin("PA3", False)
        assert target.pin("PA3") is False

    def test_forced_pin_ignores_external_drive(self, make_target):
        target = make_target(
            peripherals={"pins": [{"pin": "PB0", "level": True, "name": "BUTTON"}]}
        )
        assert target.pin("PB0") is True
        target.set_pin("PB0", False)
        assert target.pin("PB0") is True, "config-forced pins override device drive"


class TestGpioF4:
    def test_moder_and_bsrr(self, make_target):
        target = make_target(
            mcu="stm32f407vg",
            source="""
                movw r0, #0x0C00
                movt r0, #0x4002          // GPIOD
                movw r1, #0x0000
                movt r1, #0x5500          // pins 12-15 output
                str  r1, [r0, #0]
                movw r1, #0xF000
                str  r1, [r0, #0x18]      // set all four
                ldr  r4, [r0, #0x10]
                movw r1, #0x0000
                movt r1, #0xA000          // reset 13 and 15
                str  r1, [r0, #0x18]
                ldr  r5, [r0, #0x10]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0xF000
        assert target.reg("r5") == 0x5000

    def test_bsrr_set_wins_over_reset(self, make_target):
        """Writing set and reset for the same pin leaves it HIGH: RM0090
        8.4.7, "If both BSx and BRx are set, BSx has priority" (RM0008 9.2.5
        says the same). This test used to assert the opposite."""
        target = make_target(
            mcu="stm32f407vg",
            source="""
                movw r0, #0x0C00
                movt r0, #0x4002
                movw r1, #0x0000
                movt r1, #0x5500
                str  r1, [r0, #0]
                movw r1, #0x1000
                movt r1, #0x1000          // set PD12 and reset PD12
                str  r1, [r0, #0x18]
                ldr  r4, [r0, #0x14]
                b .
            """,
        )
        run_until_halt(target)
        assert target.reg("r4") == 0x1000

    def test_debug_pins_reset_to_alternate_function(self, make_target):
        """PA13-15 are SWD pins and come out of reset in AF mode."""
        target = make_target(mcu="stm32f407vg", source="b .")
        gpioa = target.peripheral("GPIOA")
        assert gpioa.moder == 0xA800_0000


class TestNvic:
    def _interrupt_target(self, make_target, mcu="stm32f103c8"):
        # main: enable IRQ0, pend it, spin. handler: bump a counter and return.
        return make_target(
            mcu=mcu,
            source="""
                movw r0, #0xE100
                movt r0, #0xE000          // NVIC_ISER0
                movs r1, #1
                str  r1, [r0]             // enable IRQ0 (WWDG)
                movw r0, #0xE200
                movt r0, #0xE000          // NVIC_ISPR0
                movs r1, #1
                str  r1, [r0]             // pend IRQ0
                nop
                nop
                nop
                nop
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    ldr  r2, [r3]
                    adds r2, r2, #1
                    str  r2, [r3]
                    bx   lr
                """
            },
        )

    def test_irq_is_taken_and_returns(self, make_target):
        target = self._interrupt_target(make_target)
        target.write_u32(0x2000_0000, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0000) == 1, "handler should have run exactly once"
        assert target.stats.exceptions_taken >= 1
        # Back in thread mode after the return.
        assert target.reg("ipsr") == 0

    def test_disabled_irq_is_not_taken(self, make_target):
        target = make_target(
            source="""
                movw r0, #0xE200
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]             // pend IRQ0 without enabling it
                nop
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #1
                    str  r2, [r3]
                    bx   lr
                """
            },
        )
        target.write_u32(0x2000_0000, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0000) == 0

    def test_primask_defers_the_interrupt(self, make_target):
        target = make_target(
            source="""
                cpsid i                   // mask interrupts
                movw r0, #0xE100
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]
                movw r0, #0xE200
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]             // pend IRQ0 while masked
                movw r5, #0x1000
        wait1:
                subs r5, r5, #1
                bne  wait1
                movw r3, #0x0000
                movt r3, #0x2000
                ldr  r6, [r3]             // must still be zero here
                cpsie i                   // unmask
                nop
                nop
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #1
                    str  r2, [r3]
                    bx   lr
                """
            },
        )
        target.write_u32(0x2000_0000, 0)
        run_until_halt(target)
        assert target.reg("r6") == 0, "interrupt must not fire while PRIMASK is set"
        assert target.read_u32(0x2000_0000) == 1, "and must fire once unmasked"

    def test_pendsv_via_icsr(self, make_target):
        target = make_target(
            source="""
                movw r0, #0xED04
                movt r0, #0xE000          // SCB_ICSR
                movs r1, #1
                lsls r1, r1, #28          // PENDSVSET
                str  r1, [r0]
                nop
                nop
                b .
            """,
            handlers={
                EXC_PENDSV: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #0x5A
                    str  r2, [r3]
                    bx   lr
                """
            },
        )
        target.write_u32(0x2000_0000, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0000) == 0x5A

    def test_higher_priority_interrupt_preempts(self, make_target):
        """IRQ1 (priority 0) fires while IRQ0 (priority 0x80) is active."""
        target = make_target(
            source="""
                movw r0, #0xE400
                movt r0, #0xE000          // NVIC_IPR0: IRQ0=0x80, IRQ1=0x00
                movw r1, #0x0080
                str  r1, [r0]
                movw r0, #0xE100
                movt r0, #0xE000
                movs r1, #3
                str  r1, [r0]             // enable IRQ0 and IRQ1
                movw r0, #0xE200
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]             // pend IRQ0 only
                nop
                nop
                nop
                nop
                nop
                nop
                b .
            """,
            handlers={
                # IRQ0 records that it ran, pends IRQ1, waits long enough for
                # delivery, then records whether IRQ1 got in ahead of it.
                EXC_IRQ0: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #1
                    str  r2, [r3]
                    movw r0, #0xE200
                    movt r0, #0xE000
                    movs r1, #2
                    str  r1, [r0]         // pend IRQ1 (higher priority)
                """ + delay("irq0") + """
                    ldr  r2, [r3, #4]     // did IRQ1 run before we returned?
                    str  r2, [r3, #8]
                    bx   lr
                """,
                EXC_IRQ0 + 1: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #1
                    str  r2, [r3, #4]
                    bx   lr
                """,
            },
        )
        for addr in (0x2000_0000, 0x2000_0004, 0x2000_0008):
            target.write_u32(addr, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0000) == 1, "IRQ0 handler ran"
        assert target.read_u32(0x2000_0004) == 1, "IRQ1 handler ran"
        assert target.read_u32(0x2000_0008) == 1, "IRQ1 preempted IRQ0 rather than waiting"

    def test_equal_priority_does_not_preempt(self, make_target):
        target = make_target(
            source="""
                movw r0, #0xE100
                movt r0, #0xE000
                movs r1, #3
                str  r1, [r0]             // enable IRQ0 and IRQ1, both priority 0
                movw r0, #0xE200
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]
                nop
                nop
                nop
                nop
                nop
                nop
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movw r0, #0xE200
                    movt r0, #0xE000
                    movs r1, #2
                    str  r1, [r0]         // pend equal-priority IRQ1
                """ + delay("irq0eq") + """
                    ldr  r2, [r3, #4]
                    str  r2, [r3, #8]     // should still be 0: no preemption
                    bx   lr
                """,
                EXC_IRQ0 + 1: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #1
                    str  r2, [r3, #4]
                    bx   lr
                """,
            },
        )
        for addr in (0x2000_0004, 0x2000_0008):
            target.write_u32(addr, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0008) == 0, "equal priority must not preempt"
        assert target.read_u32(0x2000_0004) == 1, "but it must run after the return"

    def test_registers_are_restored_across_an_interrupt(self, make_target):
        """The caller-saved frame must survive a handler that clobbers it."""
        target = make_target(
            source="""
                movw r0, #0xE100
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]
                movw r0, #0x1234
                movw r1, #0x5678
                movw r2, #0x9ABC
                movw r3, #0x0DEF
                movw r4, #0xE200
                movt r4, #0xE000
                movs r5, #1
                str  r5, [r4]             // pend IRQ0
                nop
                nop
                nop
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    movw r0, #0xDEAD
                    movw r1, #0xDEAD
                    movw r2, #0xDEAD
                    movw r3, #0xDEAD
                    bx   lr
                """
            },
        )
        run_until_halt(target)
        assert target.reg("r0") == 0x1234
        assert target.reg("r1") == 0x5678
        assert target.reg("r2") == 0x9ABC
        assert target.reg("r3") == 0x0DEF

    def test_return_via_pc_when_the_handler_clobbers_lr(self, make_target):
        """EXC_RETURN comes from the value branched to, not from LR.

        A handler that calls something (clobbering LR) and then returns with
        `pop {pc}` is completely ordinary. Reading LR instead of PC sends execution to a garbage
        address.
        """
        target = make_target(
            source="""
                movw r0, #0xE100
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]             // enable IRQ0
                movw r0, #0xE200
                movt r0, #0xE000
                movs r1, #1
                str  r1, [r0]             // pend it
                nop
                nop
                movs r6, #0x77            // must be reached after the return
                b .
            """,
            handlers={
                EXC_IRQ0: """
                    push {r0, r1, lr}
                    movw r3, #0x0000
                    movt r3, #0x2000
                    movs r2, #0x5A
                    str  r2, [r3]
                    movw lr, #0xDEAD      // clobber LR, as any `bl` would
                    movt lr, #0xDEAD
                    pop  {r0, r1, pc}     // return through PC
                """
            },
        )
        target.write_u32(0x2000_0000, 0)
        run_until_halt(target)
        assert target.read_u32(0x2000_0000) == 0x5A, "handler ran"
        assert target.reg("r6") == 0x77, "and returned to the interrupted code"
        assert target.reg("ipsr") == 0, "back in thread mode"

    def test_systick_fires_periodically(self, make_target):
        target = make_target(
            source="""
                movw r0, #0xE010
                movt r0, #0xE000
                movw r1, #0x0100
                str  r1, [r0, #4]         // reload
                movs r1, #0
                str  r1, [r0, #8]         // clear current
                movs r1, #7               // enable | tickint | hclk
                str  r1, [r0, #0]
                b .
            """,
            handlers={
                EXC_SYSTICK: """
                    movw r3, #0x0000
                    movt r3, #0x2000
                    ldr  r2, [r3]
                    adds r2, r2, #1
                    str  r2, [r3]
                    bx   lr
                """
            },
        )
        target.write_u32(0x2000_0000, 0)
        target.run(max_instructions=200_000, interrupt_period=64)
        ticks = target.read_u32(0x2000_0000)
        assert ticks > 10, f"SysTick should have fired repeatedly, got {ticks}"

    def test_vtor_relocation(self, make_target):
        target = make_target(source="b .")
        scs = target.peripheral("SCS")
        scs.write(target.system, 0xD08, 0x2000_0000)
        assert target.machine.nvic.vtor == 0x2000_0000

    def test_nvic_enable_and_pending_registers_read_back(self, make_target):
        target = make_target(source="b .")
        scs = target.peripheral("SCS")
        sysm = target.system
        scs.write(sysm, 0x100, 0x0000_000F)   # ISER0: enable IRQ0-3
        assert scs.read(sysm, 0x100) & 0xF == 0xF
        scs.write(sysm, 0x180, 0x0000_0005)   # ICER0: disable IRQ0 and IRQ2
        assert scs.read(sysm, 0x100) & 0xF == 0xA
        scs.write(sysm, 0x200, 0x0000_0002)   # ISPR0: pend IRQ1
        assert scs.read(sysm, 0x200) & 0x2
        scs.write(sysm, 0x280, 0x0000_0002)   # ICPR0
        assert not scs.read(sysm, 0x200) & 0x2


class TestSysTickCurrentValue:
    """CVR is a down-counter, and firmware times things with it.

    The idiom that matters is a `delay_us` built by watching the register
    move --

        prev = CVR; do { cur = CVR; } while (cur == prev);

    accumulating `prev - cur` until it reaches the requested count. Two bugs
    made that impossible. CVR was written only when the counter *wrapped*, so
    between wraps it read as a constant and the loop above never advanced;
    and the value stored was in the scaled units `period()` works in, so with
    CLKSOURCE selecting HCLK/8 it read 166,464 against a reload of 21,000 --
    larger than RVR, which a 24-bit down-counter cannot be, and which turns
    `prev - cur` into nonsense.

    Both are the kind of thing a board file papers over with a patch that
    skips the delay.
    """

    CTRL = 0xE000_E010
    LOAD = 0xE000_E014
    VAL = 0xE000_E018

    def _running(self, make_target, reload_value=21_000, clksource=True):
        target = make_target(mcu="stm32f407vg", source="b .")
        target.write_u32(self.LOAD, reload_value)
        target.write_u32(self.VAL, 0)
        # ENABLE and CLKSOURCE only: TICKINT would vector into an empty
        # table, and a delay built on CVR does not want interrupts anyway.
        ctrl = 0b001 | (0b100 if clksource else 0)
        target.write_u32(self.CTRL, ctrl)
        return target

    def _advance(self, target, n=3000):
        target.run(max_instructions=target.stats.instructions + n,
                   interrupt_period=1000)

    def test_it_never_exceeds_the_reload(self, make_target):
        target = self._running(make_target)
        for _ in range(8):
            self._advance(target)
            assert target.read_u32(self.VAL) <= 21_000, (
                "CVR above RVR: it is being reported in scaled cycles"
            )

    def test_it_moves_every_chunk_not_only_on_a_wrap(self, make_target):
        """The delay loop waits for the register to change; a value that
        only updates once per period makes it spin for a whole period, and
        with HCLK/8 and a big reload that is indistinguishable from a hang."""
        target = self._running(make_target)
        seen = []
        for _ in range(6):
            self._advance(target)
            seen.append(target.read_u32(self.VAL))
        assert len(set(seen)) == len(seen), f"CVR did not move: {seen}"

    def test_it_counts_down(self, make_target):
        target = self._running(make_target)
        readings = []
        for _ in range(5):
            self._advance(target)
            readings.append(target.read_u32(self.VAL))
        assert readings == sorted(readings, reverse=True), (
            f"CVR must decrease within a period: {readings}"
        )

    def test_it_reloads_rather_than_going_negative(self, make_target):
        """Small reload, so several periods elapse: it must stay in range."""
        target = self._running(make_target, reload_value=100)
        for _ in range(10):
            self._advance(target, 5000)
            value = target.read_u32(self.VAL)
            assert 0 <= value <= 100, f"out of range: {value}"

    @pytest.mark.parametrize("clksource,divider", [(True, 1), (False, 8)])
    def test_the_elapsed_arithmetic_a_delay_loop_does_works_out(
        self, make_target, clksource, divider
    ):
        """The whole point: accumulate `prev - cur` across reads and get a
        count proportional to the instructions executed.

        Parametrised over CLKSOURCE because that bit is the difference
        between counting core cycles and counting them at HCLK/8, so counts
        advance eight times slower, and a delay that ignores the bit is wrong by that factor.
        """
        reload_value = 10_000
        target = self._running(make_target, reload_value, clksource=clksource)
        prev = target.read_u32(self.VAL)
        elapsed = 0
        instructions = 0
        for _ in range(12):
            before = target.stats.instructions
            self._advance(target, 2000)
            instructions += target.stats.instructions - before
            cur = target.read_u32(self.VAL)
            elapsed += (prev - cur) if cur <= prev else (prev + reload_value + 1 - cur)
            prev = cur

        expected = instructions / divider
        assert 0.5 * expected <= elapsed <= 1.5 * expected, (
            f"measured {elapsed} counts for {instructions} instructions at "
            f"HCLK/{divider}; expected about {expected:.0f}"
        )

    def test_a_stopped_counter_does_not_move(self, make_target):
        target = self._running(make_target)
        target.write_u32(self.CTRL, 0)          # disable
        before = target.read_u32(self.VAL)
        self._advance(target, 10_000)
        assert target.read_u32(self.VAL) == before

    def test_a_period_no_longer_than_the_chunk_says_so(self, make_target,
                                                       caplog):
        """The other way to freeze CVR, and the one that is configured rather
        than coded.

        CVR only moves when the run loop pumps. A `systick_period` at or below
        the chunk size therefore advances it a whole sweep between two reads,
        so `prev - cur` is zero every time and a delay built on it never
        finishes -- silently, in firmware that is doing nothing wrong.
        """
        import logging

        target = make_target(mcu="stm32f407vg", source="b .",
                             peripherals={"systick_period": 1000})
        target.write_u32(self.LOAD, 21_000)
        target.write_u32(self.VAL, 0)
        target.write_u32(self.CTRL, 0b101)

        with caplog.at_level(logging.WARNING):
            seen = []
            for _ in range(4):
                self._advance(target, 2000)
                seen.append(target.read_u32(self.VAL))

        assert len(set(seen)) == 1, (
            "this configuration should be the frozen one, or the warning is "
            f"about the wrong thing: {seen}"
        )
        assert any("systick_period" in r.getMessage() for r in caplog.records), (
            "CVR froze and nothing said why"
        )
        assert sum("systick_period" in r.getMessage()
                   for r in caplog.records) == 1, "warned more than once"

# SPDX-License-Identifier: GPL-3.0-or-later
"""ARMv7-M exception semantics the NVIC model used to get wrong.

Priority grouping, SVC being synchronous, FPCA across entry and return,
peripheral interrupts as *levels* rather than pulses, and the SCB status
registers that describe all of that back to firmware.
"""

from __future__ import annotations

from conftest import run_until_halt

from stm32emu.peripherals.core import EXC_IRQ0, EXC_SVCALL, EXC_SYSTICK

#: Keystone cannot assemble MRS of the M-profile special registers, so these
#: are hand-encoded (MRS T1: F3EF 8dss, SYSm MSP=8, CONTROL=20).
MRS_R2_MSP = ".short 0xf3ef\n.short 0x8208\n"


def mrs_control(reg: int) -> str:
    return f".short 0xf3ef\n.short {0x8014 | (reg << 8):#06x}"


AIRCR = 0xE000_ED0C
ICSR = 0xE000_ED04
SHCSR = 0xE000_ED24
HFSR = 0xE000_ED2C
NVIC_ISER0 = 0xE000_E100
NVIC_ISER1 = 0xE000_E104
EXTI = 0x4001_0400
EXTI_IMR, EXTI_SWIER, EXTI_PR = EXTI + 0x00, EXTI + 0x10, EXTI + 0x14
USART1 = 0x4001_3800


def _write(target, addr, value, size=4):
    target.machine.bus.write(target.system, addr, size, value)


def _read(target, addr):
    return target.machine.bus.read(target.system, addr, 4)


class TestPriorityGrouping:
    def test_prigroup_reads_back(self, make_target):
        target = make_target()
        _write(target, AIRCR, 0x05FA_0500)
        assert _read(target, AIRCR) == 0xFA05_0500

    def test_subpriority_does_not_preempt(self, make_target):
        target = make_target()
        nvic = target.machine.nvic
        nvic.priorities[EXC_IRQ0 + 0] = 0x50
        nvic.priorities[EXC_IRQ0 + 1] = 0x40
        nvic.enabled |= 1 << (EXC_IRQ0 + 1)
        nvic.stack.append(EXC_IRQ0 + 0)
        nvic.pend(EXC_IRQ0 + 1)
        # PRIGROUP=5: group priority is bits [7:6] -- 0x50 and 0x40 are both
        # group 1, so the second may not preempt the first.
        nvic.prigroup = 5
        assert nvic.next_exception(target.system) is None
        # With PRIGROUP=0 every bit is group priority and it may.
        nvic.prigroup = 0
        assert nvic.next_exception(target.system) == EXC_IRQ0 + 1

    def test_subpriority_still_orders_pending(self, make_target):
        target = make_target()
        nvic = target.machine.nvic
        nvic.prigroup = 5
        for irq, prio in ((0, 0x50), (1, 0x40)):
            nvic.priorities[EXC_IRQ0 + irq] = prio
            nvic.enabled |= 1 << (EXC_IRQ0 + irq)
            nvic.pend(EXC_IRQ0 + irq)
        assert nvic.next_exception(target.system) == EXC_IRQ0 + 1


class TestSvcIsSynchronous:
    SVC_HANDLER = MRS_R2_MSP + """
            movs r3, #42
            str  r3, [r2]          @ stacked r0 = 42: the SVC's return value
            ldr  r3, [r2, #24]     @ stacked pc
            subs r3, #2
            ldrb r3, [r3]          @ the svc immediate, RTX-style
            str  r3, [r2, #8]      @ stacked r2 = svc number
            bx   lr
    """

    def test_return_value_and_number(self, make_target):
        target = make_target(
            source="""
                movs r0, #0
                svc  #7
                mov  r1, r0
                b .
            """,
            handlers={EXC_SVCALL: self.SVC_HANDLER},
        )
        run_until_halt(target)
        assert target.reg("r1") == 42, "thread code ran on before the SVC handler"
        assert target.reg("r2") == 7, "stacked PC does not point after the svc"

    def test_svc_with_primask_escalates_to_hardfault(self, make_target):
        target = make_target(
            source="""
                cpsid i
                svc  #0
                b .
            """,
            handlers={
                EXC_SVCALL: "movs r5, #0x11\n b .",
                3: "movs r5, #0x77\n b .",
            },
        )
        run_until_halt(target)
        assert target.reg("r5") == 0x77
        assert _read(target, HFSR) & (1 << 30), "HFSR.FORCED not set"


class TestFpca:
    def test_cleared_on_entry_and_restored_on_return(self, make_target):
        target = make_target(
            mcu="stm32f407vg",
            source=f"""
                .short 0xee00
                .short 0x0a10               @ vmov s0, r0
                {mrs_control(6)}
                svc  #0
                {mrs_control(5)}
                b .
            """,
            handlers={EXC_SVCALL: f"{mrs_control(4)}\n mov r7, lr\n bx lr"},
        )
        run_until_halt(target)
        assert target.reg("r6") & 4, "precondition: the vmov should set FPCA"
        assert target.reg("r7") == 0xFFFF_FFE9, "entry should stack an extended frame"
        assert not target.reg("r4") & 4, "handler must start with FPCA clear"
        assert target.reg("r5") & 4, "FPCA must come back from EXC_RETURN[4]"


class TestLevelSensitiveInterrupts:
    def test_shared_exti_vector_reenters_for_the_second_line(self, make_target):
        # The handler services only the LOWEST pending line and returns; the
        # other is still pending, so EXTI9_5 has to come straight back.
        target = make_target(
            source=f"""
                movs r6, #0
                ldr  r0, ={EXTI_IMR:#x}
                movs r1, #0x60
                str  r1, [r0]
                ldr  r0, ={NVIC_ISER0:#x}
                ldr  r1, =0x00800000         @ IRQ23 = EXTI9_5
                str  r1, [r0]
                ldr  r0, ={EXTI_SWIER:#x}
                movs r1, #0x60               @ lines 5 and 6 at once
                str  r1, [r0]
                b .
            """,
            handlers={EXC_IRQ0 + 23: f"""
                ldr  r0, ={EXTI_PR:#x}
                ldr  r1, [r0]
                rsbs r2, r1, #0
                ands r2, r1                  @ lowest set bit
                str  r2, [r0]
                adds r6, #1
                bx   lr
            """},
        )
        run_until_halt(target)
        assert target.reg("r6") == 2

    def test_unmasking_a_pending_exti_line_raises_it(self, make_target):
        target = make_target()
        exti = target.peripheral("EXTI")
        exti.pr = 1 << 0
        _write(target, EXTI_IMR, 1)
        assert target.machine.nvic.pending & (1 << (EXC_IRQ0 + 6))

    def test_swier_needs_imr_and_reads_back(self, make_target):
        target = make_target()
        _write(target, EXTI_SWIER, 1 << 3)
        assert _read(target, EXTI_PR) == 0, "SWIER on a masked line must not set PR"
        _write(target, EXTI_IMR, 1 << 3)
        _write(target, EXTI_SWIER, 1 << 3)
        assert _read(target, EXTI_SWIER) == 1 << 3
        _write(target, EXTI_PR, 1 << 3)
        assert _read(target, EXTI_SWIER) == 0

    def test_enabling_uie_with_uif_set_pends(self, make_target):
        target = make_target()
        tim = target.peripheral("TIM2")
        tim.sr = tim.SR_UIF
        _write(target, tim.base + tim.OFF_DIER, tim.DIER_UIE)
        assert target.machine.nvic.pending & (1 << (EXC_IRQ0 + tim.irq))

    def test_spi_txeie_pends(self, make_target):
        target = make_target()
        spi = target.peripheral("SPI1")
        _write(target, spi.base + spi.OFF_CR2, spi.CR2_TXEIE)
        assert target.machine.nvic.pending & (1 << (EXC_IRQ0 + spi.irq))

    def test_usart_push_rx_pends(self, make_target):
        target = make_target()
        usart = target.peripheral("USART1")
        usart.cr1 = usart.CR1_UE | usart.CR1_RXNEIE
        usart.push_rx(0x41)
        assert target.machine.nvic.pending & (1 << (EXC_IRQ0 + usart.irq))

    def test_one_byte_per_interrupt_drains_the_queue(self, make_target):
        target = make_target(
            source=f"""
                movs r6, #0
                ldr  r0, ={USART1 + 0x0C:#x}
                ldr  r1, =0x2020              @ UE | RXNEIE
                str  r1, [r0]
                ldr  r0, ={NVIC_ISER1:#x}
                movs r1, #0x20                @ IRQ37 = USART1
                str  r1, [r0]
                b .
            """,
            handlers={EXC_IRQ0 + 37: f"""
                ldr  r0, ={USART1 + 0x04:#x}
                ldr  r1, [r0]
                adds r6, #1
                bx   lr
            """},
        )
        usart = target.peripheral("USART1")
        for byte in b"abc":
            usart.push_rx(byte)
        run_until_halt(target)
        assert target.reg("r6") == 3
        assert not usart.rx


class TestScbStatus:
    def test_icsr_vectpending_is_by_priority(self, make_target):
        target = make_target()
        nvic = target.machine.nvic
        nvic.priorities[EXC_IRQ0 + 0] = 0xF0
        nvic.priorities[EXC_IRQ0 + 1] = 0x10
        for irq in (0, 1):
            nvic.enabled |= 1 << (EXC_IRQ0 + irq)
            nvic.pend(EXC_IRQ0 + irq)
        assert (_read(target, ICSR) >> 12) & 0x1FF == EXC_IRQ0 + 1

    def test_icsr_isrpending_excludes_systick(self, make_target):
        target = make_target()
        target.machine.nvic.pend(EXC_SYSTICK)
        icsr = _read(target, ICSR)
        assert not icsr & (1 << 22)
        assert icsr & (1 << 26)

    def test_icsr_rettobase(self, make_target):
        target = make_target()
        nvic = target.machine.nvic
        nvic.stack.append(EXC_SYSTICK)
        assert _read(target, ICSR) & (1 << 11)
        nvic.stack.append(EXC_IRQ0)
        assert not _read(target, ICSR) & (1 << 11)

    def test_shcsr_reports_active_and_wires_enables(self, make_target):
        target = make_target()
        nvic = target.machine.nvic
        nvic.active |= 1 << EXC_SYSTICK
        assert _read(target, SHCSR) & (1 << 11)
        _write(target, SHCSR, 1 << 18)             # USGFAULTENA
        assert nvic.enabled & (1 << 6)
        assert _read(target, SHCSR) & (1 << 18)

    def test_systick_with_zero_reload_never_fires(self, make_target):
        target = make_target()
        systick = target.machine.systick
        systick.reload = 0
        systick.ctrl = systick.CTRL_ENABLE | systick.CTRL_TICKINT | systick.CTRL_CLKSOURCE
        systick.tick(10_000)
        assert not target.machine.nvic.pending & (1 << EXC_SYSTICK)
        assert not systick.countflag


def test_f1_rcc_reports_pll2_and_pll3_ready(make_target):
    target = make_target()
    rcc = target.peripheral("RCC")
    _write(target, rcc.base, (1 << 26) | (1 << 28))
    cr = _read(target, rcc.base)
    assert cr & (1 << 27) and cr & (1 << 29)

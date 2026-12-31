#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the F1 half of the peripheral self-test.

    uv run python tools/make_f1_selftest_firmware.py

Writes ``tests/boards/bluepill/selftest_f1.{elf,bin}``. The F4 image
(``tools/make_selftest_firmware.py``) covers the peripherals that only exist
on the bigger parts -- HASH, CRYP, RNG, the DMA *streams*. This one covers the
places where the two families genuinely diverge, which is where the bugs are:
the ``CLAUDE.md`` table lists five such splits and every one of them is a
separate implementation selected by ``ctx.family``.

Three bugs were fixed alongside it, and to be accurate about the order: they
were found by reading `peripherals/misc.py` against the reference manual, not
by running this. What the image does is *settle* them, since "that would have
hung a driver" is a claim until something drives it. Backing each fix out and
re-running gives:

    ADC calibration bits stored   stops after the first check, in
                                  `while (CR2 & RSTCAL)` -- never exits
    RTC counter frozen            stops in `while (counter == t0)`
    flash CR with F4 bit numbers  runs to the end, 2 checks failed

So two were unconditional hangs on any F1 firmware that calibrates its ADC or
times anything off the RTC, and the third was the quieter kind: a wrong answer
to "is the flash controller locked?".

The rules for adding a check are the F4 image's rules: derive the expected
value from the reference manual, never from the emulator, and keep the built
image committed so the test runs without ``compiler/``.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from armbuild import available, build  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "tests" / "boards" / "bluepill"

SOURCE = r"""
#define RCC_BASE      0x40021000UL
#define RCC_AHBENR    REG32(RCC_BASE + 0x14)
#define RCC_APB2ENR   REG32(RCC_BASE + 0x18)
#define RCC_APB1ENR   REG32(RCC_BASE + 0x1c)
#define RCC_BDCR      REG32(RCC_BASE + 0x20)

/* -------------------------------------------------------------------------
 * ADC. The F1 block is the one with a calibration sequence, and both of its
 * control bits are self-clearing -- `while (CR2 & RSTCAL)` is in every driver
 * ST ever shipped for this part, so storing them is an unconditional hang.
 * ---------------------------------------------------------------------- */
#define ADC1_BASE     0x40012400UL
#define ADC_SR        REG32(ADC1_BASE + 0x00)
#define ADC_CR2       REG32(ADC1_BASE + 0x08)
#define ADC_SQR3      REG32(ADC1_BASE + 0x34)
#define ADC_DR        REG32(ADC1_BASE + 0x4c)

#define ADC_ADON      (1u << 0)
#define ADC_CONT      (1u << 1)
#define ADC_CAL       (1u << 2)
#define ADC_RSTCAL    (1u << 3)
#define ADC_EOC       (1u << 1)

static uint32_t adc_convert(uint32_t channel)
{
    ADC_SQR3 = channel;               /* one-conversion sequence: SQ1 */
    ADC_CR2 |= ADC_ADON;              /* ADON again: on F1 that converts */
    while (!(ADC_SR & ADC_EOC))
        ;
    return ADC_DR;
}

static void test_adc(void)
{
    puts("ADC");
    RCC_APB2ENR |= (1u << 9) | (1u << 2);   /* ADC1EN, IOPAEN */

    ADC_CR2 = ADC_ADON;               /* first write only powers it up */
    check("power-up is not a start", (ADC_SR & ADC_EOC) ? 1 : 0, 0);

    ADC_CR2 |= ADC_RSTCAL;
    while (ADC_CR2 & ADC_RSTCAL)      /* hangs against a stored bit */
        ;
    check("reset calibration done", (ADC_CR2 >> 3) & 1, 0);

    ADC_CR2 |= ADC_CAL;
    while (ADC_CR2 & ADC_CAL)
        ;
    check("calibration done", (ADC_CR2 >> 2) & 1, 0);
    check("calibrating is no start", (ADC_SR & ADC_EOC) ? 1 : 0, 0);

    /* Two channels wired to different things, per the board file. One ADC
       serving several nets is the normal arrangement on these boards. */
    check("channel 12 reading", adc_convert(12), 2547);
    check("channel 11 reading", adc_convert(11), 400);
    check("unlisted channel", adc_convert(3), 0x800);

    /* Continuous mode: EOC comes back by itself, because the next conversion
       has already started. Firmware polls it in a loop and never restarts. */
    ADC_SQR3 = 12;
    ADC_CR2 = ADC_ADON | ADC_CONT;
    ADC_CR2 |= ADC_ADON;
    uint32_t sum = 0;
    for (int i = 0; i < 4; i++) {
        while (!(ADC_SR & ADC_EOC))
            ;
        sum += ADC_DR;
    }
    check("four continuous samples", sum, 4 * 2547);
    ADC_CR2 = 0;
}

/* -------------------------------------------------------------------------
 * GPIO. F1 configures pins with two 4-bit-per-pin registers rather than F4's
 * MODER/OTYPER/PUPDR, and has a separate BRR alongside BSRR.
 * ---------------------------------------------------------------------- */
#define GPIOA_BASE    0x40010800UL
#define GPIOA_CRL     REG32(GPIOA_BASE + 0x00)
#define GPIOA_CRH     REG32(GPIOA_BASE + 0x04)
#define GPIOA_IDR     REG32(GPIOA_BASE + 0x08)
#define GPIOA_BSRR    REG32(GPIOA_BASE + 0x10)
#define GPIOA_BRR     REG32(GPIOA_BASE + 0x14)

#define GPIOB_BASE    0x40010c00UL
#define GPIOB_IDR     REG32(GPIOB_BASE + 0x08)

static void test_gpio(void)
{
    puts("GPIO");
    RCC_APB2ENR |= (1u << 2) | (1u << 3);   /* IOPAEN, IOPBEN */

    /* PA5: output, push-pull, 10 MHz. CRL holds pins 0..7, four bits each. */
    GPIOA_CRL = (GPIOA_CRL & ~(0xFu << 20)) | (0x1u << 20);
    GPIOA_BSRR = (1u << 5);
    check("PA5 set via BSRR", (GPIOA_IDR >> 5) & 1, 1);
    GPIOA_BRR = (1u << 5);
    check("PA5 cleared via BRR", (GPIOA_IDR >> 5) & 1, 0);

    /* PA9 lives in CRH, which is the same fields eight pins up. Getting that
       shift wrong leaves the pin an input and the write goes nowhere. */
    GPIOA_CRH = (GPIOA_CRH & ~(0xFu << 4)) | (0x1u << 4);
    GPIOA_BSRR = (1u << 9);
    check("PA9 set (CRH half)", (GPIOA_IDR >> 9) & 1, 1);
    GPIOA_BSRR = (1u << (9 + 16));    /* BSRR's top half resets */
    check("PA9 reset via BSRR", (GPIOA_IDR >> 9) & 1, 0);

    /* An input pin follows the level the board file pins it to. */
    check("PB0 reads its pinned level", GPIOB_IDR & 1, 1);
}

/* -------------------------------------------------------------------------
 * EXTI through the NVIC, with the vector table relocated into RAM -- which is
 * what a bootloaded application does, and the only way to install a handler
 * at run time from C. Exception entry and return is the emulator's most
 * intricate path and nothing in the C images had exercised it.
 * ---------------------------------------------------------------------- */
#define AFIO_BASE     0x40010000UL
#define AFIO_EXTICR1  REG32(AFIO_BASE + 0x08)

#define EXTI_BASE     0x40010400UL
#define EXTI_IMR      REG32(EXTI_BASE + 0x00)
#define EXTI_RTSR     REG32(EXTI_BASE + 0x08)
#define EXTI_SWIER    REG32(EXTI_BASE + 0x10)
#define EXTI_PR       REG32(EXTI_BASE + 0x14)

#define NVIC_ISER0    REG32(0xE000E100UL)
#define SCB_VTOR      REG32(0xE000ED08UL)
#define SCB_ICSR      REG32(0xE000ED04UL)

#define EXTI0_IRQ     6

static volatile uint32_t exti_hits;
static volatile uint32_t exti_vectactive;
static uint32_t vectors[64] __attribute__((aligned(512)));

void exti0_handler(void)
{
    /* IPSR via ICSR.VECTACTIVE: an exception number of 16 + IRQ proves we
       arrived as an interrupt and not by some other route. */
    exti_vectactive = SCB_ICSR & 0x1FF;
    EXTI_PR = 1u;                     /* write 1 to clear */
    exti_hits++;
}

static void test_exti(void)
{
    puts("EXTI/NVIC");
    RCC_APB2ENR |= 1u;                /* AFIOEN */

    memcpy(vectors, (const void *)0x08000000UL, 16 * sizeof(uint32_t));
    vectors[16 + EXTI0_IRQ] = (uint32_t)(uintptr_t)&exti0_handler;
    SCB_VTOR = (uint32_t)(uintptr_t)vectors;
    check("VTOR reads back", SCB_VTOR, (uint32_t)(uintptr_t)vectors);

    AFIO_EXTICR1 = 0;                 /* EXTI0 <- port A */
    EXTI_IMR |= 1u;
    EXTI_RTSR |= 1u;
    NVIC_ISER0 = (1u << EXTI0_IRQ);

    EXTI_SWIER = 1u;                  /* software-trigger the line */
    while (!exti_hits)                /* delivered at the next chunk boundary */
        ;
    check("handler ran once", exti_hits, 1);
    check("entered as IRQ 6", exti_vectactive, 16 + EXTI0_IRQ);
    check("pending flag cleared", EXTI_PR & 1u, 0);

    /* And again, which is what proves the exception *return* left the stack
       and the NVIC in a state that can take the next one. */
    EXTI_SWIER = 1u;
    while (exti_hits < 2)
        ;
    check("handler ran again", exti_hits, 2);
}

/* -------------------------------------------------------------------------
 * RTC. A 32-bit second counter, and firmware waits on it as often as it reads
 * it: `t0 = counter; while (counter - t0 < n);` is how a timeout is written.
 * The board file runs this rig at 8 MHz so a virtual second is 8 million
 * instructions rather than 72 million.
 * ---------------------------------------------------------------------- */
#define PWR_BASE      0x40007000UL
#define PWR_CR        REG32(PWR_BASE + 0x00)

#define RTC_BASE      0x40002800UL
#define RTC_CRL       REG32(RTC_BASE + 0x04)
#define RTC_PRLL      REG32(RTC_BASE + 0x0c)
#define RTC_CNTH      REG32(RTC_BASE + 0x18)
#define RTC_CNTL      REG32(RTC_BASE + 0x1c)

#define RTC_RTOFF     (1u << 5)
#define RTC_CNF       (1u << 4)

static uint32_t rtc_counter(void)
{
    return (RTC_CNTH << 16) | (RTC_CNTL & 0xFFFF);
}

static void test_rtc(void)
{
    puts("RTC");
    RCC_APB1ENR |= (1u << 28) | (1u << 27);   /* PWREN, BKPEN */
    PWR_CR |= (1u << 8);                      /* DBP: backup domain writable */
    RCC_BDCR |= (1u << 15);                   /* RTCEN */

    while (!(RTC_CRL & RTC_RTOFF))            /* no write in progress */
        ;
    check("RTOFF reads set", (RTC_CRL >> 5) & 1, 1);

    RTC_CRL |= RTC_CNF;                       /* enter configuration mode */
    RTC_PRLL = 32767;                         /* 32.768 kHz -> 1 Hz */
    RTC_CNTH = 0;
    RTC_CNTL = 1000;
    RTC_CRL &= ~RTC_CNF;
    while (!(RTC_CRL & RTC_RTOFF))
        ;
    check("counter reads what was set", rtc_counter(), 1000);

    uint32_t t0 = rtc_counter();
    while (rtc_counter() == t0)               /* hangs against a frozen count */
        ;
    check("counter advanced", rtc_counter() > t0, 1);
}

/* -------------------------------------------------------------------------
 * DMA. F1 has seven channels on a 0x14 stride; F4 has eight streams on 0x18.
 * ---------------------------------------------------------------------- */
#define DMA1_BASE     0x40020000UL
#define DMA_ISR       REG32(DMA1_BASE + 0x00)
#define DMA_IFCR      REG32(DMA1_BASE + 0x04)
#define DMA_CCR1      REG32(DMA1_BASE + 0x08)
#define DMA_CNDTR1    REG32(DMA1_BASE + 0x0c)
#define DMA_CPAR1     REG32(DMA1_BASE + 0x10)
#define DMA_CMAR1     REG32(DMA1_BASE + 0x14)

static uint32_t dma_src[8], dma_dst[8];

static void test_dma(void)
{
    puts("DMA");
    RCC_AHBENR |= 1u;                 /* DMA1EN */
    for (int i = 0; i < 8; i++) {
        dma_src[i] = 0x5A5A0000u + i;
        dma_dst[i] = 0;
    }

    DMA_IFCR = 0xFu;                  /* clear channel 1's flags */
    DMA_CCR1 = 0;
    DMA_CPAR1 = (uint32_t)(uintptr_t)dma_src;
    DMA_CMAR1 = (uint32_t)(uintptr_t)dma_dst;
    DMA_CNDTR1 = 8;
    /* memory-to-memory, 32-bit both sides, both pointers incrementing */
    DMA_CCR1 = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6);
    DMA_CCR1 |= 1u;                   /* EN */

    while (!(DMA_ISR & (1u << 1)))    /* TCIF1 */
        ;
    check("transfer complete flag", (DMA_ISR >> 1) & 1, 1);

    int same = 1;
    for (int i = 0; i < 8; i++)
        if (dma_dst[i] != dma_src[i])
            same = 0;
    check("8 words copied", same, 1);
    check("count reached zero", DMA_CNDTR1, 0);
}

/* -------------------------------------------------------------------------
 * Flash controller. CR's bits are somewhere else entirely on F4: STRT at 16
 * and LOCK at 31 rather than 6 and 7.
 * ---------------------------------------------------------------------- */
#define FLASH_BASE    0x40022000UL
#define FLASH_KEYR    REG32(FLASH_BASE + 0x04)
#define FLASH_SR      REG32(FLASH_BASE + 0x0c)
#define FLASH_CR      REG32(FLASH_BASE + 0x10)

#define FLASH_LOCK    (1u << 7)
#define FLASH_STRT    (1u << 6)
#define FLASH_PER     (1u << 1)
#define FLASH_BSY     (1u << 0)
#define FLASH_EOP     (1u << 5)

static void test_flash(void)
{
    puts("FLASH");
    check("locked out of reset", (FLASH_CR & FLASH_LOCK) ? 1 : 0, 1);
    FLASH_KEYR = 0x45670123u;
    FLASH_KEYR = 0xCDEF89ABu;
    check("key sequence unlocks", (FLASH_CR & FLASH_LOCK) ? 1 : 0, 0);

    FLASH_CR |= FLASH_PER;
    FLASH_CR |= FLASH_STRT;
    while (FLASH_SR & FLASH_BSY)      /* never busy: operations are instant */
        ;
    check("operation reports EOP", (FLASH_SR & FLASH_EOP) ? 1 : 0, 1);
    FLASH_SR = FLASH_EOP;             /* rc_w1 */
    FLASH_CR = FLASH_LOCK;
    check("re-locks", (FLASH_CR & FLASH_LOCK) ? 1 : 0, 1);
}

/* -------------------------------------------------------------------------
 * Narrow stores, the way CMSIS writes them. F1's device header declares the
 * USART, SPI and I2C registers `uint16_t`, so `USART1->DR = c` is a STRH, and
 * NVIC_DisableIRQ on some toolchains a STRB. The emulator used to merge every
 * narrow store by *reading* the register first -- which on DR pops a
 * received byte. Every other image here uses REG32 and could not see it.
 * The board file stages "AB" on USART1's receive side before the run.
 * ---------------------------------------------------------------------- */
#define REG16(a)      (*(volatile uint16_t *)(a))
#define REG8(a)       (*(volatile uint8_t *)(a))

#define USART1_BASE   0x40013800UL
#define USART1_SR     REG16(USART1_BASE + 0x00)
#define USART1_DR     REG16(USART1_BASE + 0x04)
#define USART1_CR1    REG16(USART1_BASE + 0x0c)
#define NVIC_ICER0_B0 REG8(0xE000E180UL)
#define EXTI_PR_B0    REG8(EXTI_BASE + 0x14)

static void test_narrow(void)
{
    puts("narrow stores");
    RCC_APB2ENR |= (1u << 14);        /* USART1EN */
    USART1_CR1 = (1u << 13) | (1u << 3) | (1u << 2);   /* UE, TE, RE */

    USART1_DR = 'x';                  /* STRH: transmit, with "AB" waiting */
    USART1_DR = 'y';
    check("RXNE survives two strh", USART1_SR & (1u << 5) ? 1 : 0, 1);
    check("first byte received", USART1_DR & 0xFF, 'A');
    check("second byte received", USART1_DR & 0xFF, 'B');

    /* STRB to ICER byte 0 clears only IRQs 0-7 -- not the word around it. */
    NVIC_ISER0 = 0x0000FF00u;         /* IRQs 8-15 enabled, none of 0-7 */
    NVIC_ICER0_B0 = 0x01u;
    check("ICER strb left IRQs 8-15", NVIC_ISER0 & 0x0000FF00u, 0x0000FF00u);
    REG32(0xE000E180UL) = 0x0000FF00u;

    /* STRB to EXTI_PR clears the lines written, not the byte's neighbours. */
    EXTI_IMR |= (1u << 1) | (1u << 9);
    EXTI_SWIER = (1u << 1) | (1u << 9);
    EXTI_PR_B0 = (1u << 1);           /* clear line 1 only */
    check("PR strb kept line 9", (EXTI_PR >> 9) & 1u, 1);
    check("PR strb cleared line 1", (EXTI_PR >> 1) & 1u, 0);
    EXTI_PR = (1u << 9);
    EXTI_IMR &= ~((1u << 1) | (1u << 9));
}

int main(void)
{
    initialise_monitor_handles();
    puts("stm32emu F1 peripheral self-test");

    test_adc();
    test_gpio();
    test_exti();
    test_rtc();
    test_dma();
    test_flash();
    test_narrow();

    printf("%d failure(s)\n", failures);
    return failures;
}
"""


def main() -> int:
    if not available():
        print("error: no arm-none-eabi toolchain in compiler/bin", file=sys.stderr)
        return 1
    elf, binary = build(
        SOURCE, OUT_DIR, "selftest_f1", cpu="cortex-m3", flash="64K", ram="20K"
    )
    for path in (elf, binary):
        print(f"wrote {path} ({path.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

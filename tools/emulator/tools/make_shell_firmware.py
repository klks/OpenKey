#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a firmware that talks back: a command shell on USART1.

    uv run python tools/make_shell_firmware.py

Writes ``tests/boards/bluepill/shell.{elf,bin}``, run by
``tests/boards/bluepill/shell.yaml``.

Why this exists. The panel's serial console -- click the port, type, and the
bytes reach the firmware through ``Usart.push_rx`` -- shipped tested against
synthetic input only: a test would post a key event and assert the byte
appeared in ``DR``. That proves the *plumbing*, and nothing else. Not one
board in the tree offers a prompt, so the half that matters had never been
demonstrated: type a command, and the machine does something.

The two self-test images check registers against the manuals. This one checks
a *conversation*, which is a different property and needs different firmware:

* it blocks in ``while (!(SR & RXNE))``, so input has to arrive while the run
  loop is pumping rather than being staged up front the way a board file's
  ``input:`` string is;
* it **echoes** every character, so what you type appears in the console --
  the console renders what crossed the wire, not what you pressed, so without
  an echo a firmware that ignored input would look identical to one that
  accepted it;
* ``led`` moves a real pin, which is the assertion worth having. A test that
  only checks for text in the transcript would pass against a firmware that
  parroted its input; ``target.pin("PC13")`` changing proves the command was
  understood and acted on.

Deliberately no ``printf``. The self-test images write over semihosting, which
does not go near a UART -- a shell built on them would leave the console
empty. Real firmware has a hand-written ``uart_putc``, so this does too, and
that also keeps the image small enough to read.

F1 rather than F4 because the USART is identical on both (see
``peripherals/usart.py``) while the pin setup is not: this drives PA9/PA10
through ``CRH``'s 4-bit fields, which is the fiddlier half of the split.
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from armbuild import available, build  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "tests" / "boards" / "bluepill"

SOURCE = r"""
#include <stdint.h>

extern void initialise_monitor_handles(void);

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* -------------------------------------------------------------------------
 * Clocks. Everything here hangs off APB2 on an F103.
 * ---------------------------------------------------------------------- */
#define RCC_BASE        0x40021000UL
#define RCC_APB2ENR     REG32(RCC_BASE + 0x18)
#define RCC_IOPAEN      (1u << 2)
#define RCC_IOPCEN      (1u << 4)
#define RCC_USART1EN    (1u << 14)

/* -------------------------------------------------------------------------
 * GPIO, F1 style: two 32-bit registers of 4-bit fields, low pins in CRL and
 * high pins in CRH. The F4 parts use MODER/OTYPER/AFRL instead, which is why
 * this image is worth having on an F103 specifically.
 * ---------------------------------------------------------------------- */
#define GPIOA_BASE      0x40010800UL
#define GPIOC_BASE      0x40011000UL
#define GPIO_CRH(base)  REG32((base) + 0x04)
#define GPIO_ODR(base)  REG32((base) + 0x0c)
#define GPIO_BSRR(base) REG32((base) + 0x10)
#define GPIO_BRR(base)  REG32((base) + 0x14)

#define CNF_AF_PP       0xbu   /* alternate function push-pull, 50 MHz */
#define CNF_IN_FLOAT    0x4u   /* floating input                       */
#define CNF_OUT_PP      0x2u   /* general purpose push-pull, 2 MHz     */

static void gpio_config_high(uint32_t base, int pin, uint32_t mode)
{
    uint32_t shift = (uint32_t)(pin - 8) * 4u;
    GPIO_CRH(base) = (GPIO_CRH(base) & ~(0xfu << shift)) | (mode << shift);
}

/* -------------------------------------------------------------------------
 * USART1 on PA9/PA10. The register layout is the same on F1 and F4.
 * ---------------------------------------------------------------------- */
#define USART1_BASE     0x40013800UL
#define USART_SR        REG32(USART1_BASE + 0x00)
#define USART_DR        REG32(USART1_BASE + 0x04)
#define USART_BRR       REG32(USART1_BASE + 0x08)
#define USART_CR1       REG32(USART1_BASE + 0x0c)

#define SR_RXNE         (1u << 5)
#define SR_TXE          (1u << 7)
#define CR1_RE          (1u << 2)
#define CR1_TE          (1u << 3)
#define CR1_UE          (1u << 13)

/* 115200 baud from the 8 MHz HSI the board file declares:
 *   8e6 / (16 * 115200) = 4.34  ->  mantissa 4, fraction round(0.34*16) = 5 */
#define BRR_115200_AT_8MHZ  ((4u << 4) | 5u)

/* -------------------------------------------------------------------------
 * DWT, for `uptime`. CYCCNT follows the virtual clock here, so the number is
 * evidence the answer was computed at the moment it was asked rather than
 * being a canned string.
 * ---------------------------------------------------------------------- */
#define DEMCR           REG32(0xE000EDFCUL)
#define DEMCR_TRCENA    (1u << 24)
#define DWT_CTRL        REG32(0xE0001000UL)
#define DWT_CYCCNTENA   (1u << 0)
#define DWT_CYCCNT      REG32(0xE0001004UL)

/* -------------------------------------------------------------------------
 * Output
 * ---------------------------------------------------------------------- */

static void uart_putc(char c)
{
    while (!(USART_SR & SR_TXE))
        ;
    USART_DR = (uint32_t)(unsigned char)c;
}

static void uart_puts(const char *s)
{
    while (*s)
        uart_putc(*s++);
}

static void uart_crlf(void)
{
    uart_putc('\r');
    uart_putc('\n');
}

static void uart_putdec(long value)
{
    char digits[12];
    int n = 0;
    unsigned long magnitude;

    if (value < 0) {
        uart_putc('-');
        magnitude = (unsigned long)(-value);
    } else {
        magnitude = (unsigned long)value;
    }
    do {
        digits[n++] = (char)('0' + (magnitude % 10u));
        magnitude /= 10u;
    } while (magnitude != 0u);
    while (n-- > 0)
        uart_putc(digits[n]);
}

/* -------------------------------------------------------------------------
 * Input. The blocking poll is the point: the byte has to arrive while the
 * emulator is running, which is what a canned `input:` string cannot test.
 * ---------------------------------------------------------------------- */

static int uart_getc(void)
{
    while (!(USART_SR & SR_RXNE))
        ;
    return (int)(USART_DR & 0xffu);
}

#define LINE_MAX 64

static void read_line(char *line)
{
    int n = 0;

    for (;;) {
        int c = uart_getc();

        if (c == '\r' || c == '\n') {
            uart_crlf();
            line[n] = '\0';
            return;
        }
        if (c == 8 || c == 127) {          /* backspace, or DEL */
            if (n > 0) {
                n--;
                uart_puts("\b \b");        /* rub the character out */
            }
            continue;
        }
        if (c < 32 || c > 126)
            continue;
        if (n < LINE_MAX - 1) {
            line[n++] = (char)c;
            uart_putc((char)c);            /* echo: see the module docstring */
        }
    }
}

/* -------------------------------------------------------------------------
 * A very small amount of parsing
 * ---------------------------------------------------------------------- */

static const char *skip_spaces(const char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

/* Compare `line` against `word`, and on a match return what follows it. */
static const char *match(const char *line, const char *word)
{
    while (*word) {
        if (*line != *word)
            return 0;
        line++;
        word++;
    }
    if (*line != '\0' && *line != ' ' && *line != '\t')
        return 0;                          /* `ledx` is not `led` */
    return skip_spaces(line);
}

static int parse_long(const char **s, long *out)
{
    const char *p = skip_spaces(*s);
    int negative = 0;
    long value = 0;
    int digits = 0;

    if (*p == '-') {
        negative = 1;
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (!digits)
        return 0;
    *s = p;
    *out = negative ? -value : value;
    return 1;
}

/* -------------------------------------------------------------------------
 * Commands
 * ---------------------------------------------------------------------- */

#define LED_PIN 13                          /* PC13, and active low */

static void led(int on)
{
    /* The bluepill's LED sits between 3V3 and PC13, so driving the pin LOW
       lights it. `target.pin("PC13")` therefore reads False for `led on`,
       which is worth knowing before writing an assertion about it. */
    if (on)
        GPIO_BRR(GPIOC_BASE) = 1u << LED_PIN;
    else
        GPIO_BSRR(GPIOC_BASE) = 1u << LED_PIN;
}

static int led_is_on(void)
{
    return (GPIO_ODR(GPIOC_BASE) & (1u << LED_PIN)) == 0u;
}

static void cmd_help(void)
{
    uart_puts("commands:"); uart_crlf();
    uart_puts("  help            this list"); uart_crlf();
    uart_puts("  echo <text>     send it back"); uart_crlf();
    uart_puts("  add <a> <b>     sum of two integers"); uart_crlf();
    uart_puts("  led on|off      PC13, active low"); uart_crlf();
    uart_puts("  uptime          DWT cycle counter"); uart_crlf();
    uart_puts("  quit            exit the emulator"); uart_crlf();
}

/* Returns 0 when the shell should stop. */
static int run_command(const char *line)
{
    const char *rest;

    if (*line == '\0')
        return 1;

    if ((rest = match(line, "help")) != 0) {
        (void)rest;
        cmd_help();
    } else if ((rest = match(line, "echo")) != 0) {
        uart_puts(rest);
        uart_crlf();
    } else if ((rest = match(line, "add")) != 0) {
        long a, b;
        if (parse_long(&rest, &a) && parse_long(&rest, &b)) {
            uart_putdec(a + b);
            uart_crlf();
        } else {
            uart_puts("add wants two integers"); uart_crlf();
        }
    } else if ((rest = match(line, "led")) != 0) {
        if (match(rest, "on"))
            led(1);
        else if (match(rest, "off"))
            led(0);
        uart_puts(led_is_on() ? "led on" : "led off");
        uart_crlf();
    } else if ((rest = match(line, "uptime")) != 0) {
        (void)rest;
        uart_putdec((long)DWT_CYCCNT);
        uart_puts(" cycles");
        uart_crlf();
    } else if ((rest = match(line, "quit")) != 0) {
        (void)rest;
        uart_puts("bye");
        uart_crlf();
        return 0;
    } else {
        uart_puts("? ");
        uart_puts(line);
        uart_crlf();
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Bring-up
 * ---------------------------------------------------------------------- */

static void board_init(void)
{
    RCC_APB2ENR |= RCC_IOPAEN | RCC_IOPCEN | RCC_USART1EN;

    gpio_config_high(GPIOA_BASE, 9, CNF_AF_PP);      /* USART1_TX */
    gpio_config_high(GPIOA_BASE, 10, CNF_IN_FLOAT);  /* USART1_RX */
    gpio_config_high(GPIOC_BASE, LED_PIN, CNF_OUT_PP);
    led(0);

    USART_BRR = BRR_115200_AT_8MHZ;
    USART_CR1 = CR1_UE | CR1_TE | CR1_RE;

    DEMCR |= DEMCR_TRCENA;
    DWT_CTRL |= DWT_CYCCNTENA;
}

int main(void)
{
    char line[LINE_MAX];

    initialise_monitor_handles();
    board_init();

    uart_crlf();
    uart_puts("stm32emu shell on USART1, 115200 8N1");
    uart_crlf();
    uart_puts("type 'help'");
    uart_crlf();

    for (;;) {
        uart_puts("> ");
        read_line(line);
        if (!run_command(line))
            break;
    }
    return 0;
}
"""


def main() -> int:
    if not available():
        print("no arm-none-eabi toolchain in compiler/bin", file=sys.stderr)
        return 1

    elf, binary = build(
        SOURCE, OUT_DIR, "shell", cpu="cortex-m3", flash="64K", ram="20K",
        prelude=False,
    )
    print(f"built {binary.relative_to(ROOT)} ({binary.stat().st_size} bytes)")
    print(f"      {elf.relative_to(ROOT)}")
    print()
    print("  uv run stm32emu run tests/boards/bluepill/shell.yaml --gui")
    print("  (click the console panel, then type)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

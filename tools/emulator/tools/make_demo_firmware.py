# SPDX-License-Identifier: GPL-3.0-or-later
"""Assemble the small demo firmwares used by the example boards and tests.

    uv run python tools/make_demo_firmware.py

Produces ``tests/boards/bluepill/demo.bin`` and ``tests/boards/f4discovery/demo.bin``:
firmware that
enables peripheral clocks, drives an LED pin, prints over USART1 and takes
SysTick interrupts -- enough to exercise the interesting parts of the emulator.

Each routine is assembled independently at a fixed slot address and the vector
table is built in Python, so no cross-routine symbols or literal pools are
needed. Constants are materialised with ``movw``/``movt`` for the same reason.
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

from keystone import KS_ARCH_ARM, KS_MODE_THUMB, Ks

OUT_DIR = Path(__file__).resolve().parent.parent / "tests" / "boards"

MESSAGE = b"stm32emu demo: hello from firmware\r\n"

FLASH_BASE = 0x0800_0000

# Fixed layout inside the image.
VECTORS_OFF = 0x000
PUTS_OFF = 0x040
SYSTICK_OFF = 0x0C0
DEFAULT_OFF = 0x140
RESET_OFF = 0x160
MESSAGE_OFF = 0x300
IMAGE_SIZE = MESSAGE_OFF + 0x40

PROLOGUE = "    .syntax unified\n    .thumb\n"


def load_const(reg: str, value: int) -> str:
    return f"    movw {reg}, #{value & 0xFFFF}\n    movt {reg}, #{(value >> 16) & 0xFFFF}\n"


def assemble(ks: Ks, source: str, address: int) -> bytes:
    encoding, count = ks.asm(PROLOGUE + source, address)
    if encoding is None:
        raise RuntimeError(f"assembly failed at 0x{address:08x}:\n{source}")
    return bytes(encoding)


# --------------------------------------------------------------------------
# Routines
# --------------------------------------------------------------------------

PUTS = """
// r4 = pointer, r5 = length, r6 = USART base
puts_loop:
    cbz  r5, puts_done
    ldrb r0, [r4]
puts_wait:
    ldr  r1, [r6, #0]
    tst  r1, #0x80
    beq  puts_wait
    str  r0, [r6, #4]
    adds r4, r4, #1
    subs r5, r5, #1
    b    puts_loop
puts_done:
    bx   lr
"""

DEFAULT_HANDLER = """
default_loop:
    b    default_loop
"""


def systick_handler(counter_addr: int, gpio_base: int, odr_off: int, led_pin: int) -> str:
    return (
        "    push {r0, r1, r2, lr}\n"
        + load_const("r0", counter_addr)
        + "    ldr  r1, [r0]\n"
        "    adds r1, r1, #1\n"
        "    str  r1, [r0]\n"
        + load_const("r0", gpio_base)
        + f"    ldr  r2, [r0, #{odr_off}]\n"
        f"    eor  r2, r2, #{1 << led_pin}\n"
        f"    str  r2, [r0, #{odr_off}]\n"
        "    pop  {r0, r1, r2, pc}\n"
    )


def reset_routine(
    *,
    rcc_base: int,
    rcc_enable_off: int,
    rcc_enable_bits: int,
    gpio_led_setup: str,
    gpio_uart_setup: str,
    usart_base: int,
    counter_addr: int,
) -> str:
    puts_addr = (FLASH_BASE + PUTS_OFF) | 1
    return (
        "// enable peripheral clocks\n"
        + load_const("r0", rcc_base)
        + f"    ldr  r1, [r0, #{rcc_enable_off}]\n"
        + load_const("r2", rcc_enable_bits)
        + "    orrs r1, r1, r2\n"
        + f"    str  r1, [r0, #{rcc_enable_off}]\n"
        "\n// configure the LED pin as an output\n"
        + gpio_led_setup
        + "\n// configure the USART TX pin\n"
        + gpio_uart_setup
        + "\n// configure USART1\n"
        + load_const("r6", usart_base)
        + load_const("r1", 0x1D4C)
        + "    str  r1, [r6, #8]\n"
        + load_const("r1", 0x200C)      # UE | TE | RE
        + "    str  r1, [r6, #12]\n"
        "\n// zero the tick counter\n"
        + load_const("r0", counter_addr)
        + "    movs r1, #0\n"
        "    str  r1, [r0]\n"
        "\n// print the greeting\n"
        + load_const("r4", FLASH_BASE + MESSAGE_OFF)
        + f"    movs r5, #{len(MESSAGE)}\n"
        + load_const("r3", puts_addr)
        + "    blx  r3\n"
        "\n// start SysTick\n"
        + load_const("r0", 0xE000_E010)
        + load_const("r1", 0x1000)
        + "    str  r1, [r0, #4]\n"
        "    movs r1, #0\n"
        "    str  r1, [r0, #8]\n"
        "    movs r1, #7\n"
        "    str  r1, [r0, #0]\n"
        "\n// wait for four ticks, then halt\n"
        + load_const("r7", counter_addr)
        + "main_loop:\n"
        "    ldr  r0, [r7]\n"
        "    cmp  r0, #4\n"
        "    blt  main_loop\n"
        "done:\n"
        "    b    done\n"
    )


# --------------------------------------------------------------------------
# Image assembly
# --------------------------------------------------------------------------


def build_image(*, initial_sp: int, reset_kwargs: dict, systick_args: tuple) -> bytes:
    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    image = bytearray(b"\xff" * IMAGE_SIZE)

    def place(offset: int, code: bytes, name: str, limit: int) -> None:
        if len(code) > limit:
            raise RuntimeError(f"{name} is {len(code)} bytes, exceeds its {limit}-byte slot")
        image[offset : offset + len(code)] = code

    place(PUTS_OFF, assemble(ks, PUTS, FLASH_BASE + PUTS_OFF), "puts", SYSTICK_OFF - PUTS_OFF)
    place(
        SYSTICK_OFF,
        assemble(ks, systick_handler(*systick_args), FLASH_BASE + SYSTICK_OFF),
        "systick_handler",
        DEFAULT_OFF - SYSTICK_OFF,
    )
    place(
        DEFAULT_OFF,
        assemble(ks, DEFAULT_HANDLER, FLASH_BASE + DEFAULT_OFF),
        "default_handler",
        RESET_OFF - DEFAULT_OFF,
    )
    place(
        RESET_OFF,
        assemble(ks, reset_routine(**reset_kwargs), FLASH_BASE + RESET_OFF),
        "reset",
        MESSAGE_OFF - RESET_OFF,
    )

    vectors = [initial_sp, (FLASH_BASE + RESET_OFF) | 1]
    vectors += [(FLASH_BASE + DEFAULT_OFF) | 1] * 13   # exceptions 2..14
    vectors += [(FLASH_BASE + SYSTICK_OFF) | 1]        # exception 15 = SysTick
    image[0:64] = struct.pack("<16I", *vectors)

    image[MESSAGE_OFF : MESSAGE_OFF + len(MESSAGE)] = MESSAGE
    return bytes(image)


def f103_firmware() -> bytes:
    """Blue Pill: LED on PC13, USART1 TX on PA9."""
    gpio_c, gpio_a = 0x4001_1000, 0x4001_0800
    led_setup = (
        load_const("r0", gpio_c)
        + "    ldr  r1, [r0, #4]\n"
        + load_const("r2", 0x00F0_0000)
        + "    bics r1, r1, r2\n"
        + load_const("r2", 0x0030_0000)   # output 50 MHz push-pull
        + "    orrs r1, r1, r2\n"
        "    str  r1, [r0, #4]\n"
    )
    uart_setup = (
        load_const("r0", gpio_a)
        + "    ldr  r1, [r0, #4]\n"
        "    bic  r1, r1, #0xF0\n"
        "    orr  r1, r1, #0xB0\n"        # alternate function push-pull, 50 MHz
        "    str  r1, [r0, #4]\n"
    )
    return build_image(
        initial_sp=0x2000_5000,
        reset_kwargs=dict(
            rcc_base=0x4002_1000,
            rcc_enable_off=0x18,          # APB2ENR
            rcc_enable_bits=(1 << 0) | (1 << 2) | (1 << 4) | (1 << 14),
            gpio_led_setup=led_setup,
            gpio_uart_setup=uart_setup,
            usart_base=0x4001_3800,
            counter_addr=0x2000_0000,
        ),
        systick_args=(0x2000_0000, gpio_c, 0x0C, 13),
    )


def f407_firmware() -> bytes:
    """Discovery: LED on PD12, USART1 TX on PB6."""
    gpio_d, gpio_b = 0x4002_0C00, 0x4002_0400
    led_setup = (
        load_const("r0", gpio_d)
        + "    ldr  r1, [r0, #0]\n"
        + load_const("r2", 0x0300_0000)
        + "    bics r1, r1, r2\n"
        + load_const("r2", 0x0100_0000)   # MODER12 = 01 (output)
        + "    orrs r1, r1, r2\n"
        "    str  r1, [r0, #0]\n"
    )
    uart_setup = (
        load_const("r0", gpio_b)
        + "    ldr  r1, [r0, #0]\n"
        "    bic  r1, r1, #0x3000\n"
        "    orr  r1, r1, #0x2000\n"      # MODER6 = 10 (alternate)
        "    str  r1, [r0, #0]\n"
        "    ldr  r1, [r0, #0x20]\n"
        "    bic  r1, r1, #0x0F000000\n"
        "    orr  r1, r1, #0x07000000\n"  # AF7 = USART1
        "    str  r1, [r0, #0x20]\n"
    )
    return build_image(
        initial_sp=0x2002_0000,
        reset_kwargs=dict(
            rcc_base=0x4002_3800,
            rcc_enable_off=0x30,          # AHB1ENR
            rcc_enable_bits=(1 << 1) | (1 << 3),   # GPIOB, GPIOD
            gpio_led_setup=led_setup,
            gpio_uart_setup=uart_setup,
            usart_base=0x4001_1000,
            counter_addr=0x2000_0000,
        ),
        systick_args=(0x2000_0000, gpio_d, 0x14, 12),
    )


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for folder, builder in (("bluepill", f103_firmware), ("f4discovery", f407_firmware)):
        data = builder()
        path = OUT_DIR / folder / "demo.bin"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        print(f"wrote {path} ({len(data)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

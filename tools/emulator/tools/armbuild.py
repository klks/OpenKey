#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build C firmware with the arm-none-eabi toolchain in compiler/bin.

Shared by every tool that produces a real image, so the startup code and
linker script exist once. Both are load-bearing in ways that fail *silently*
if you get them wrong, which is why they are here rather than copied:

* The startup must copy ``.data`` and zero ``.bss`` before calling anything
  from newlib, which keeps its stdio and malloc state there.
* The linker script must define ``.init_array``/``.fini_array`` and keep
  ``.init``/``.fini``. Omitting them does not fail the link -- it makes
  ``__libc_init_array`` walk whatever follows and execute it.

Firmware built here links against hosted newlib (``--specs=rdimon.specs``), so
``printf`` and ``exit()`` reach the emulator over semihosting with no UART
configured. That is what makes a self-testing image possible: it computes a
known answer, prints what it found, and exits non-zero on mismatch, so a
pytest case is one ``run`` and one assertion on the exit status.

Why bother, when the emulator's own tests can poke registers directly: a test
snippet exercises the registers *we thought* firmware uses. Real C compiled
against the real register layout exercises the ones it actually uses, in the
order a driver uses them. Every time that distinction has been tested here it
has found something -- four bugs from real GDB, two from real newlib.
"""

from __future__ import annotations

import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

#: Reset handler and vector table. Deliberately minimal, and deliberately not
#: rdimon's own crt0 -- but note what that costs, below.
STARTUP = r"""
    .syntax unified
    .thumb

    .section .isr_vector, "a"
    .word   _stack_top
    .word   Reset_Handler + 1
    .rept   14
    .word   Default_Handler + 1
    .endr

    .text
    .thumb_func
    .global Reset_Handler
Reset_Handler:
    ldr   r0, =_stack_top
    mov   sp, r0

    /* .data from flash into RAM. newlib keeps its stdio and malloc state
       there, so skipping this leaves the library reading stale RAM. */
    ldr   r0, =_sidata
    ldr   r1, =_sdata
    ldr   r2, =_edata
1:  cmp   r1, r2
    bcs   2f
    ldr   r3, [r0], #4
    str   r3, [r1], #4
    b     1b

2:  ldr   r0, =_sbss
    ldr   r1, =_ebss
    movs  r2, #0
3:  cmp   r0, r1
    bcs   4f
    str   r2, [r0], #4
    b     3b

4:  bl    __libc_init_array
    bl    main
    bl    exit            /* main's return value becomes the exit status */
5:  b     5b

    .thumb_func
    .global Default_Handler
Default_Handler:
    b     .
"""

LINKER = r"""
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = %(flash)s
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = %(ram)s
}

_stack_top = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

    .text :
    {
        *(.text*)
        *(.rodata*)
        /* _init and _fini. Without these, __libc_init_array calls into
           whatever follows and executes it as code. */
        KEEP(*(.init))
        KEEP(*(.fini))
        . = ALIGN(4);
    } > FLASH

    .ARM.exidx : { *(.ARM.exidx*) } > FLASH

    /* The constructor tables __libc_init_array walks. */
    .preinit_array :
    {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > FLASH
    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > FLASH
    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > FLASH

    . = ALIGN(4);
    _sidata = LOADADDR(.data);
    .data : { . = ALIGN(4); _sdata = .; *(.data*) ; . = ALIGN(4); _edata = .; } > RAM AT> FLASH
    .bss  : { . = ALIGN(4); _sbss = .; *(.bss*) *(COMMON) ; . = ALIGN(4); _ebss = .; } > RAM

    /* newlib's _sbrk walks up from `end`. */
    . = ALIGN(8);
    end = .;
    PROVIDE(_end = .);
}
"""

#: Every self-testing image starts with this. `initialise_monitor_handles` is
#: the piece a hand-written startup must supply itself -- rdimon's own crt0
#: calls it, and without it newlib writes everything to handle 0, so stdout
#: and stderr become indistinguishable.
PRELUDE = r"""
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

extern void initialise_monitor_handles(void);

#define REG32(addr) (*(volatile uint32_t *)(addr))

static int failures;

static void check(const char *what, uint32_t got, uint32_t want)
{
    if (got == want) {
        printf("  ok   %-28s 0x%08lx\n", what, (unsigned long)got);
    } else {
        printf("  FAIL %-28s got 0x%08lx want 0x%08lx\n",
               what, (unsigned long)got, (unsigned long)want);
        failures++;
    }
}
"""


#: Keeps the builder's own directory out of the debug info in committed ELFs.
PATH_MAPS = (f"-ffile-prefix-map={ROOT}=.", f"-Wa,--debug-prefix-map={ROOT}=.")


def toolchain(name: str) -> Path | None:
    for suffix in (".exe", ""):
        path = ROOT / "compiler" / "bin" / f"arm-none-eabi-{name}{suffix}"
        if path.is_file():
            return path
    return None


def available() -> bool:
    return toolchain("gcc") is not None and toolchain("objcopy") is not None


def build(
    source: str,
    out_dir: Path,
    name: str,
    *,
    cpu: str = "cortex-m3",
    flash: str = "64K",
    ram: str = "20K",
    prelude: bool = True,
) -> tuple[Path, Path]:
    """Compile `source` into ``<out_dir>/<name>.elf`` and ``.bin``.

    Raises RuntimeError on a compile error, with the compiler's own output --
    a firmware that fails to build is a mistake in the test, and hiding gcc's
    diagnostics behind "compilation failed" wastes the one thing that would
    explain it.
    """
    gcc, objcopy = toolchain("gcc"), toolchain("objcopy")
    if gcc is None or objcopy is None:
        raise RuntimeError("no arm-none-eabi toolchain in compiler/bin")

    build_dir = out_dir / f"_{name}_build"
    build_dir.mkdir(parents=True, exist_ok=True)
    (build_dir / "main.c").write_text(
        (PRELUDE if prelude else "") + source, encoding="utf-8"
    )
    (build_dir / "startup.s").write_text(STARTUP, encoding="utf-8")
    (build_dir / "link.ld").write_text(
        LINKER % {"flash": flash, "ram": ram}, encoding="utf-8"
    )

    elf = out_dir / f"{name}.elf"
    binary = out_dir / f"{name}.bin"
    result = subprocess.run(
        [
            str(gcc),
            f"-mcpu={cpu}", "-mthumb",
            "-Og", "-g3", "-Wall", *PATH_MAPS,
            "-ffunction-sections", "-fdata-sections",
            "-T", str(build_dir / "link.ld"),
            "-Wl,--gc-sections",
            "--specs=rdimon.specs", "-lrdimon",
            "-o", str(elf),
            str(build_dir / "startup.s"), str(build_dir / "main.c"),
        ],
        capture_output=True, text=True, cwd=ROOT,
    )
    if result.returncode != 0:
        raise RuntimeError(
            f"compiling {name} failed:\n{result.stdout}{result.stderr}"
        )
    if result.stderr.strip():
        print(result.stderr.strip())

    subprocess.run(
        [str(objcopy), "-O", "binary", str(elf), str(binary)], check=True, cwd=ROOT
    )
    return elf, binary

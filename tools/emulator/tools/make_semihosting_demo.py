#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build a real C firmware that talks to the emulator through semihosting.

    uv run python tools/make_semihosting_demo.py

Writes ``tests/boards/bluepill/semihosting.bin`` (and the ``.elf`` beside it, for
``--symbols``). Unlike ``make_demo_firmware.py``, which assembles fixed slots
with keystone, this compiles ordinary C against newlib and links it with
``--specs=rdimon.specs``, so ``printf`` and ``exit`` go out over ``BKPT 0xAB``.

Why it exists: the semihosting implementation was written against hand-rolled
``bkpt 0xab`` snippets, which test the calls *we thought* firmware makes. A
real hosted newlib makes the calls it actually makes -- ``SYS_OPEN`` on
``:tt`` before anything else, ``SYS_HEAPINFO`` from ``_sbrk``, ``SYS_ISTTY``,
``SYS_WRITE`` with newlib's own buffering -- in newlib's own order. That is a
different test, and the difference is where bugs live.

    uv run stm32emu run tests/boards/bluepill/semihosting.yaml --no-window
"""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from armbuild import PATH_MAPS  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "tests" / "boards" / "bluepill"

SOURCE = r"""
/* A hosted newlib firmware: printf and exit go through BKPT 0xAB. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* rdimon's own crt0 calls this before main; ours does not, so we must. It
   opens ":tt" three times to get real stdin/stdout/stderr handles. Skip it
   and newlib writes everything to handle 0 -- output still appears, because
   the emulator treats any non-stderr handle as stdout, but stdout and stderr
   are then indistinguishable. */
extern void initialise_monitor_handles(void);

int main(void)
{
    initialise_monitor_handles();

    puts("semihosting: hello from newlib");
    printf("semihosting: printf %d %s 0x%04x\n", 42, "works", 0xbeef);

    /* Exercise the heap, which is what drags in SYS_HEAPINFO. */
    char *buf = malloc(64);
    if (!buf) {
        puts("semihosting: malloc failed");
        return 2;
    }
    strcpy(buf, "semihosting: heap ok");
    puts(buf);
    free(buf);

    /* stderr is a separate stream and a separate file handle. */
    fprintf(stderr, "semihosting: stderr works\n");
    fflush(NULL);

    /* The exit status reaches the emulator, and becomes the CLI's own -- but
       only because we answer the `:semihosting-features` probe newlib makes
       before deciding how to exit. Refuse that probe and newlib falls back to
       plain SYS_EXIT, which on a 32-bit target cannot carry a code, so this
       would silently arrive as 0. */
    exit(EXIT_CODE);
}
"""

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

    /* Copy .data from its load address in flash into RAM. newlib keeps its
       stdio and malloc state here, so skipping this leaves the library
       reading whatever RAM happened to contain. */
    ldr   r0, =_sidata
    ldr   r1, =_sdata
    ldr   r2, =_edata
1:  cmp   r1, r2
    bcs   2f
    ldr   r3, [r0], #4
    str   r3, [r1], #4
    b     1b

    /* Zero .bss, for the same reason. */
2:  ldr   r0, =_sbss
    ldr   r1, =_ebss
    movs  r2, #0
3:  cmp   r0, r1
    bcs   4f
    str   r2, [r0], #4
    b     3b

    /* Static constructors and newlib's own init. This walks .init_array,
       so the linker script has to define it -- an omitted section here does
       not fail the link, it just makes this walk garbage. */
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
    FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 64K
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 20K
}

_stack_top = ORIGIN(RAM) + LENGTH(RAM);

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

    .text :
    {
        *(.text*)
        *(.rodata*)
        /* _init and _fini live here. Without these, __libc_init_array calls
           into whatever follows and executes it as code. */
        KEEP(*(.init))
        KEEP(*(.fini))
        . = ALIGN(4);
    } > FLASH

    .ARM.exidx : { *(.ARM.exidx*) } > FLASH

    /* The constructor tables __libc_init_array walks. Omitting them does not
       fail the link -- the symbols just resolve to nothing sensible. */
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
    .data   : { . = ALIGN(4); _sdata = .; *(.data*) ; . = ALIGN(4); _edata = .; } > RAM AT> FLASH
    .bss    : { . = ALIGN(4); _sbss = .; *(.bss*) *(COMMON) ; . = ALIGN(4); _ebss = .; } > RAM

    /* newlib's _sbrk walks up from `end`. */
    . = ALIGN(8);
    end = .;
    PROVIDE(_end = .);
}
"""


def toolchain(name: str) -> Path | None:
    for suffix in (".exe", ""):
        path = ROOT / "compiler" / "bin" / f"arm-none-eabi-{name}{suffix}"
        if path.is_file():
            return path
    return None


def build_firmware(out_dir: Path, exit_code: int = 0) -> tuple[Path, Path] | None:
    """Compile the demo into `out_dir`. Returns (elf, bin), or None with no
    toolchain. `exit_code` is what the firmware passes to ``exit()``, which
    tests vary to prove the status actually survives the trip."""
    gcc, objcopy = toolchain("gcc"), toolchain("objcopy")
    if gcc is None or objcopy is None:
        return None

    build = out_dir / "_semihosting_build"
    build.mkdir(parents=True, exist_ok=True)
    (build / "main.c").write_text(
        SOURCE.replace("EXIT_CODE", str(exit_code)), encoding="utf-8"
    )
    (build / "startup.s").write_text(STARTUP, encoding="utf-8")
    (build / "link.ld").write_text(LINKER, encoding="utf-8")

    elf = out_dir / "semihosting.elf"
    binary = out_dir / "semihosting.bin"

    compile_cmd = [
        str(gcc),
        "-mcpu=cortex-m3", "-mthumb",
        "-Og", "-g3", *PATH_MAPS,
        "-ffunction-sections", "-fdata-sections",
        "-T", str(build / "link.ld"),
        "-Wl,--gc-sections",
        # The whole point: hosted newlib, with I/O over semihosting.
        "--specs=rdimon.specs", "-lrdimon",
        "-o", str(elf),
        str(build / "startup.s"), str(build / "main.c"),
    ]
    result = subprocess.run(compile_cmd, capture_output=True, text=True, cwd=ROOT)
    if result.returncode != 0:
        raise RuntimeError("compilation failed:\n" + result.stdout + result.stderr)

    subprocess.run(
        [str(objcopy), "-O", "binary", str(elf), str(binary)], check=True, cwd=ROOT
    )
    return elf, binary


def main() -> int:
    built = build_firmware(OUT_DIR)
    if built is None:
        print("error: no arm-none-eabi toolchain in compiler/bin", file=sys.stderr)
        return 1
    for path in built:
        print(f"wrote {path} ({path.stat().st_size:,} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

/* SPDX-License-Identifier: MIT */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx) : ORIGIN = 0x08008000, LENGTH = 480K
    RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 96K
}

_estack = 0x20018000;
_stack_reserve = 8K;
PROVIDE(end = _ebss);

SECTIONS
{
    .text : {
        KEEP(*(.isr_vector))
        . = 0x200;                 /* image header, filled in by image.py */
        KEEP(*(.ok_header))
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
    } > FLASH
    .ARM.exidx : { *(.ARM.exidx*) } > FLASH

    _sidata = LOADADDR(.data);
    .data : {
        . = ALIGN(4);
        _sdata = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _sbss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(8);
        _ebss = .;
    } > RAM

    /* T("..."): in the asset pack, not in the image; reads of these addresses fault (text.h) */
    .ok_texts 0x91000000 (INFO) : { *(.ok_texts) }
}

ASSERT(ADDR(.text) == 0x08008000, "app must start at 0x08008000")
ASSERT(ADDR(.ok_texts) == 0x91000000, "texts must start at TEXT_BASE")
ASSERT(_ebss + _stack_reserve <= _estack, "no room for the stack")

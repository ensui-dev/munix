/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Output sections of the first stage (soc/rknanod/first): only the boot vector table lies at 0x03004000, where the
 * boot loader wants it and the main image's data follows; everything else is in one piece in the CODE region.
 */
SECTIONS
{
    .text : {
        __text_start = .;
        KEEP(*(.text.vectors))
        *(.text.reset)
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(4);
        __text_end = .;
    } > CODE

    .data : {
        KEEP(*(.vectors))
        . = ALIGN(4);
    } > DATA

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > CODE

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}

/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/* A confined app (container type 4, sdk/tools/confine.py): the code alone at 0, everything it reads as data behind the first
   256 bytes of its data window, whose place is only known by its lower 16 bits here. Link with --emit-relocs. */
ENTRY(_start)
SECTIONS
{
    .text 0x00000000 : { KEEP(*(.text.start)) *(.text .text.*) } =0xDEDEDEDE
    .data 0x40000100 : { *(.rodata .rodata.*) *(.data .data.*) . = ALIGN(4); }
    .bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) . = ALIGN(4); }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) }
}

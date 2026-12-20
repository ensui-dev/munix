/* SPDX-License-Identifier: MIT */
/* Copyright (c) the MUNIX contributors */
/*
 * MUNIX app link script (munix/mapp.h): code + read-only data linked at 0, data + bss linked at MAPP_DATA_LINK
 * (0x40000000), so sdk/tools/mkapp.py can tell from each R_ARM_ABS32 relocation which image a pointer refers to.
 * The loader places both images in the app's arena. Link with --emit-relocs (-q) so the relocations stay in the ELF.
 */
ENTRY(_start)
MEMORY
{
    CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 0x40000
    DATA (rw)  : ORIGIN = 0x40000000, LENGTH = 0x40000
}
SECTIONS
{
    .text : {
        KEEP(*(.text.start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > CODE

    .data : {
        *(.data .data.*)
        . = ALIGN(4);
    } > DATA

    .bss (NOLOAD) : {
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
    } > DATA

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}

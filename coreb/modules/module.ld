/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B codec module (include/munix/coreb_module.h): code + rodata linked at 0,
 * data + bss linked at MMOD_DATA_LINK (0x40000000), so tools/mkmod.py can tell
 * from each R_ARM_ABS32 relocation which image a pointer refers to. The loader
 * places the two images in a HIGHRAM0 code slot and a HIGHRAM1 data slot.
 * Link with --emit-relocs (-q) so the relocations stay in the ELF.
 */
ENTRY(coreb_module_entry)
MEMORY
{
    CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 0xE000
    DATA (rw)  : ORIGIN = 0x40000000, LENGTH = 0xC000
}
SECTIONS
{
    .text : {
        KEEP(*(.module_entry))      /* struct coreb_module (first, so mkmod finds it by symbol anyway) */
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(8);
        __code_end = .;             /* the rest of the code slot is the module's own: __code_extra bytes used there */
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

    PROVIDE(__code_extra = 0);
    ASSERT(__code_end + __code_extra <= 0xD000 || __code_extra == 0, "the buffer behind the code leaves the smaller code slot")

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}

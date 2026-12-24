/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B DSP stage (include/munix/coreb_module.h struct coreb_dsp): linked as a codec module is (code + rodata at 0,
 * data + bss at MMOD_DATA_LINK, --emit-relocs), with the DSP areas' sizes as the limits. Core A packs the stages into
 * the DSP code area (HIGHRAM0) and the DSP data area (HIGHRAM1).
 */
ENTRY(coreb_dsp_entry)
MEMORY
{
    CODE (rx)  : ORIGIN = 0x00000000, LENGTH = 0x3000
    DATA (rw)  : ORIGIN = 0x40000000, LENGTH = 0x3C00
}
SECTIONS
{
    .text : {
        KEEP(*(.module_entry))      /* struct coreb_dsp */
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

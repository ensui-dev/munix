/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core-B executive: one 8 KiB slot at the start of HIGHRAM0 (core B also sees
 * it at 0, where its reset vector table must be). Code, constants and data are
 * one block that core A copies in; bss follows and is zeroed by the executive.
 * The stack (0x01021000-0x01022000) and the control block (0x01020000) are in
 * HIGHRAM1, outside this slot.
 */
ENTRY(exec_reset)
MEMORY
{
    EXEC (rwx) : ORIGIN = 0x01000000, LENGTH = 0x2000
}
SECTIONS
{
    .text : {
        KEEP(*(.vectors))           /* must be first: core B's reset table */
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(4);
    } > EXEC

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > EXEC

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}
ASSERT(ADDR(.text) == 0x01000000, "vector table must start the slot")

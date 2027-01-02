/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* A piece (munix/piece.h): code and constants at 0, which tools/mkpiece.py packs. It has no variables. */
SECTIONS
{
    .text 0 : { *(.text .text.* .rodata .rodata.*) . = ALIGN(4); }
    .data : { *(.data .data.* .got .got.* .igot.* .init_array*) }
    .bss : { *(.bss .bss.* COMMON) }
    /DISCARD/ : { *(.ARM.exidx* .ARM.extab*) }
}

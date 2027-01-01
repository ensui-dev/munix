/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Output sections of an RKNanoD image (included by the generated script,
 * which defines the CODE and DATA memory regions and the stack symbols).
 * LMA = VMA everywhere: the IDB loader copies section 0 code and data to
 * their run addresses and zeroes bss; mkimage turns the ELF into stage3.
 */
SECTIONS
{
    .text : {
        __text_start = .;
        KEEP(*(.text.vectors))      /* must be first: the code's base */
        *(.text.reset)
        /* Next, what runs once, at the start. A core's store watch covers whole powers of two, so it can't cover the
           first part of the code when the code doesn't begin on such a boundary: nothing used later may lie there */
        *(.text.firmware_start .text.board_early_init .text.rk_dmac1_init .text.rk_kport_time_init .text.k_init .text.kg_start
          .text.part_start)
        __text_once_end = ABSOLUTE(.);
        /* too little of it in a small selection: a gap up to the watched part, which begins on a 4 KiB boundary */
        . = (DEFINED(guard_watch_base) ? __text_once_end < guard_watch_base : 0) ? ALIGN(0x1000) : .;
        __text_often = .;
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __parts_start = .;          /* the parts that start themselves (munix/hooks.h SVC_PART) */
        KEEP(*(SORT_BY_NAME(.munix_part.*)))
        __parts_end = .;
        __text_end = .;             /* code and read-only data: never written after boot (kernel/guard checks it) */
    } > CODE

    .data : {
        KEEP(*(.vectors))           /* must be first: 0x03004000 */
        *(.data .data.*)
        . = ALIGN(4);
    } > DATA

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > DATA

    ASSERT(__text_often >= (DEFINED(guard_watch_base) ? guard_watch_base : __text_often), "code used after the start lies below what the guard watches")

    /DISCARD/ : {
        *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*)
    }
}

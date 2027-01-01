/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Core B's own small program for the late faults (docs/t38.md): core A copies it to 0x01000000, where core B starts. Seven
 * accesses, each followed by instructions of a known length; the handlers note where the processor was when the fault or
 * the watchpoint arrived. Results at 0x01021000, eight words per access: faults, pc, CFSR, BFAR, watchpoints, pc, DFSR, done.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .rodata.t38_coreb, "a", %progbits
    .balign 4
    .set BASE, 0x01000000
    .set RES,  0x01021000
    .set NONE, 0x02000000                   /* nothing there */
    .set WORD, 0x01021800                   /* a word of core B's memory */
    .global t38_coreb, t38_coreb_end
t38_coreb:
    .word   0x01022000
    .word   BASE + 1 + (b_reset - t38_coreb)
    .rept 10
    .word   BASE + 1 + (b_fault - t38_coreb)
    .endr
    .word   BASE + 1 + (b_mon - t38_coreb)
    .rept 51
    .word   BASE + 1 + (b_fault - t38_coreb)
    .endr
    /* where each access lies, for core A */
    .global t38_coreb_at
t38_coreb_at:
    .irp n, 0, 1, 2, 3, 4, 5, 6
    .word   BASE + (acc\n - t38_coreb)
    .endr

    /* r4 = the access's results, r5 = the address of an access to step over */
    .macro NEXT n
    dsb
    isb
    movs    r0, #1
    str     r0, [r4, #28]                   /* done */
    dsb
    ldr     r4, =RES + 32 * (\n)
    .endm
    .macro ADDS32
    .rept 32
    adds    r2, r2, #1
    .endr
    .endm
    .macro SDIV16
    .rept 16
    sdiv    r12, r2, r3
    .endr
    .endm

    .thumb_func
b_reset:
    ldr     r4, =RES
    ldr     r6, =NONE
    ldr     r7, =WORD
    movs    r1, #0
    mvn     r2, #0x80000000
    movs    r3, #3
    ldr     r8, =0xE000E008                 /* ACTLR */
    ldr     r0, =0xE000EDFC                 /* DEMCR: the DWT on, its exception on */
    ldr     r5, [r0]
    orr     r5, r5, #0x01000000
    orr     r5, r5, #0x00010000
    str     r5, [r0]
    ldr     r0, =RES + 32 * 7               /* what core B has: ACTLR, DWT_CTRL, CPUID */
    ldr     r5, [r8]
    str     r5, [r0]
    ldr     r5, =0xE0001000
    ldr     r5, [r5]
    str     r5, [r0, #4]
    ldr     r5, =0xE000ED00
    ldr     r5, [r5]
    str     r5, [r0, #8]
    /* 0: no write buffer, a store to nowhere: must fault at once */
    ldr     r0, [r8]
    orr     r0, r0, #2
    str     r0, [r8]
    dsb
    isb
acc0:
    str.n   r1, [r6]
    ADDS32
    NEXT    1
    /* 1, 2: the write buffer on */
    ldr     r0, [r8]
    bic     r0, r0, #2
    str     r0, [r8]
    dsb
    isb
acc1:
    str.n   r1, [r6]
    ADDS32
    NEXT    2
    mvn     r2, #0x80000000
    dsb
acc2:
    str.n   r1, [r6]
    SDIV16
    NEXT    3
acc3:
    ldr.n   r0, [r6]
    ADDS32
    NEXT    4
    /* 4, 5: a watchpoint on a word of memory */
    ldr     r9, =0xE0001020
    str     r7, [r9]                        /* COMP0 */
    str     r1, [r9, #4]                    /* MASK0 */
    movs    r0, #6
    str     r0, [r9, #8]                    /* FUNCTION0: a store */
    dsb
    isb
acc4:
    str.n   r1, [r7]
    ADDS32
    NEXT    5
    mvn     r2, #0x80000000
    movs    r0, #6
    str     r0, [r9, #8]
    dsb
    isb
acc5:
    str.n   r1, [r7]
    SDIV16
    NEXT    6
    str     r1, [r9, #8]
    dsb
    isb
    /* 6: the same store, nothing watched: must be quiet */
acc6:
    str.n   r1, [r7]
    ADDS32
    NEXT    7
    ldr     r0, =0x600D600D
    str     r0, [r4, #12]
    dsb
1:  wfi
    b       1b

    .thumb_func
b_fault:
    ldr     r0, [sp, #24]
    ldr     r1, [r4]
    adds    r1, r1, #1
    str     r1, [r4]
    ldr     r2, =0xE000ED28
    ldr     r3, [r2]
    cmp     r1, #1
    bne     2f
    str     r0, [r4, #4]
    str     r3, [r4, #8]
    ldr     r12, [r2, #16]                  /* BFAR */
    str     r12, [r4, #12]
2:  str     r3, [r2]                        /* write 1 to clear */
    ldr     r12, [r2, #4]
    str     r12, [r2, #4]                   /* HFSR */
    cmp     r1, #8
3:  bhi     3b                              /* too many: stop here, core A sees it */
    tst     r3, #0x200                      /* precise: the access itself would be tried again */
    itt     ne
    addne   r0, r0, #2
    strne   r0, [sp, #24]
    dsb
    bx      lr

    .thumb_func
b_mon:
    ldr     r0, [sp, #24]
    ldr     r1, [r4, #16]
    adds    r1, r1, #1
    str     r1, [r4, #16]
    str     r0, [r4, #20]
    ldr     r2, =0xE000ED30
    ldr     r3, [r2]
    str     r3, [r4, #24]
    str     r3, [r2]
    ldr     r2, =0xE0001028
    movs    r1, #0
    str     r1, [r2]                        /* once is enough */
    dsb
    bx      lr
    .balign 4
    .ltorg
    .balign 4
t38_coreb_end:

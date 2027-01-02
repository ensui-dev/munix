/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T46's timed loops (docs/t46.md), T22's shape: f(addr, iters, timer, value) runs iters x 8 copies of a body with the
 * interrupts masked and returns the ticks of TIMER ch1 (24 MHz, counts down at `timer`). r0 = addr, r6 = addr, r7 = value.
 */
    .syntax unified
    .thumb
    .text

    .macro T8 name, op
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7, r8, lr}
    mov     r6, r0
    mov     r7, r3
    mrs     r8, primask
    cpsid   i
    ldr     r4, [r2]
    str     r4, [sp, #-8]!
    .balign 4
1:
    .rept 8
    \op
    .endr
    subs    r1, r1, #1
    bne.w   1b
    dsb
    ldr     r5, [r2]
    msr     primask, r8
    ldr     r4, [sp], #8
    subs    r0, r4, r5
    pop     {r4, r5, r6, r7, r8, pc}
    .ltorg
    .size \name, . - \name
    .endm

    T8 t46_nop, "nop.n"
    T8 t46_r00, "ldr.w r5, [r0]; ldr.w r4, [r0]"   /* LDR.W X2, ADD.W X0 */
    T8 t46_r01, "ldr.w r5, [r0]; ldr.w r4, [r0] ; add.w r12, r12, #1"   /* LDR.W X2, ADD.W X1 */
    T8 t46_r02, "ldr.w r5, [r0]; ldr.w r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1"   /* LDR.W X2, ADD.W X2 */
    T8 t46_r03, "ldr.w r5, [r0]; ldr.w r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1 ; add.w r12, r12, #1"   /* LDR.W X2, ADD.W X3 */
    T8 t46_r04, "ldr.w r5, [r0]; ldr.w r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1 ; add.w r12, r12, #1 ; add.w r3, r3, #1"   /* LDR.W X2, ADD.W X4 */
    T8 t46_r05, "ldr.n r5, [r0]; ldr.n r4, [r0]"   /* LDR X2, ADD.W X0 */
    T8 t46_r06, "ldr.n r5, [r0]; ldr.n r4, [r0] ; add.w r12, r12, #1"   /* LDR X2, ADD.W X1 */
    T8 t46_r07, "ldr.n r5, [r0]; ldr.n r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1"   /* LDR X2, ADD.W X2 */
    T8 t46_r08, "ldr.n r5, [r0]; ldr.n r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1 ; add.w r12, r12, #1"   /* LDR X2, ADD.W X3 */
    T8 t46_r09, "ldr.n r5, [r0]; ldr.n r4, [r0] ; add.w r12, r12, #1 ; add.w r3, r3, #1 ; add.w r12, r12, #1 ; add.w r3, r3, #1"   /* LDR X2, ADD.W X4 */
    T8 t46_r10, "ldr.w r5, [r0]; add.w r12, r12, #1"   /* LDR.W, ADD.W */
    T8 t46_r11, "str.n r7, [r0]"   /* STR */
    T8 t46_r12, "str.n r7, [r0]; b.n 2f; 2:"   /* STR, B NEXT */
    T8 t46_r13, "ldr.n r5, [r0]; str.n r7, [r0]"   /* LDR, STR */
    T8 t46_r14, "str.n r7, [r0]; nop.n"   /* STR, NOP */
    T8 t46_r15, "str.n r7, [r0]; nop.n; nop.n"   /* STR, NOP X2 */
    T8 t46_r16, "str.n r7, [r0]; nop.n; nop.n; nop.n; nop.n"   /* STR, NOP X4 */
    T8 t46_r17, "str.n r7, [r0]"   /* STR BANK 1 */
    T8 t46_r18, "str.n r7, [r0]; b.n 2f; 2:"   /* STR, B NEXT BANK 1 */
    T8 t46_r19, "ldr.n r5, [r0]; str.n r7, [r0]"   /* LDR, STR BANK 1 */
    T8 t46_r20, "str.n r7, [r0]; nop.n"   /* STR, NOP BANK 1 */
    T8 t46_r21, "str.n r7, [r0]; nop.n; nop.n"   /* STR, NOP X2 BANK 1 */
    T8 t46_r22, "str.n r7, [r0]; nop.n; nop.n; nop.n; nop.n"   /* STR, NOP X4 BANK 1 */
    T8 t46_r23, "ldr.w r5, =0x12345678"   /* LIT */
    T8 t46_r24, "ldr.w r5, =0x12345678; adds r3, #1"   /* LIT, ADDS X1 */
    T8 t46_r25, "ldr.w r5, =0x12345678; adds r3, #1; adds r3, #1"   /* LIT, ADDS X2 */
    T8 t46_r26, "ldr.w r5, =0x12345678; adds r3, #1; adds r3, #1; adds r3, #1"   /* LIT, ADDS X3 */
    T8 t46_r27, "ldr.w r5, =t46_word; ldr.w r4, [r5]"   /* LIT, LDR.W USING IT */
    T8 t46_r28, "ldr.w r5, =0x12345678; ldr.w r4, [r0]"   /* LIT, LDR.W OTHER */
    T8 t46_r29, "ldr.w r5, =0x12345678; b.n 2f; 2:"   /* LIT, B NEXT */
    T8 t46_r30, "ldr.w r5, =0x12345678; ldr.w r4, =0x87654321; adds r3, #1; adds r3, #1"   /* LIT X2, ADDS X2 */

    /* a loop of its own: a store, a count and a branch back, f as above with one copy per round */
    .macro LOOP name, op
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7, lr}
    mov     r7, r3
    mrs     r12, primask
    cpsid   i
    ldr     r6, [r2]
    nop.n
    .balign 4
1:
    \op
    subs    r1, r1, #1
    bne.n   1b
    dsb
    ldr     r5, [r2]
    msr     primask, r12
    subs    r0, r6, r5
    pop     {r4, r5, r6, r7, pc}
    .size \name, . - \name
    .endm
    LOOP t46_l0, ""
    LOOP t46_l1, "str.n r7, [r0]"
    LOOP t46_l2, "ldr.n r5, [r0]; str.n r7, [r0]"

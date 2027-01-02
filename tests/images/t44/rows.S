/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T44's timed loops (docs/t44.md), T22's shape: f(addr, iters, timer, value) runs iters x 8 copies of a body with the
 * interrupts masked and returns the ticks of TIMER ch1 (24 MHz, counts down at `timer`). r0 = addr, r6 = addr, r7 = value.
 * The name of a branch row: how many halfwords it jumps over, the target's halfword in its word, the target's width, and
 * how many NOPs of the body run besides (they keep every copy at the same place in a word).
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

    .balign 4
    .type t44_ret, %function
t44_ret:
    bx      lr
    .size t44_ret, . - t44_ret

    T8 t44_nop, "nop.n"
    T8 t44_r00, "ldr.w r5, [r0]; add.w r12, r12, #1"            /* LDR.W ADD.W */
    T8 t44_r01, "ldr.w r5, [r0]; ldr.w r4, [r0]; add.w r12, r12, #1; add.w r3, r3, #1"            /* LDR.W X2 ADD.W X2 */
    T8 t44_r02, "str.w r7, [r0]; add.w r12, r12, #1"            /* STR.W ADD.W */
    T8 t44_r03, "ldr.w r5, [r0]; adds r3, #1"            /* LDR.W ADDS */
    T8 t44_r04, "mul.w r5, r6, r7; add.w r12, r12, #1"            /* MUL.W ADD.W */
    T8 t44_r05, "mul.w r5, r6, r7; adds r3, #1"            /* MUL.W ADDS */
    T8 t44_r06, "mla r5, r6, r7, r5"            /* MLA */
    T8 t44_r07, "ldr.w r5, [r0]; mul.w r4, r5, r7"            /* LDR.W MUL.W USED */
    T8 t44_r08, "ldr.w r5, =0x12345678"            /* LDR PC */
    T8 t44_r09, "b.n 2f; 2:"            /* B TO THE NEXT */
    T8 t44_r10, "bl t44_ret"            /* BL AND BX LR */
    T8 t44_r11, "cmp r6, r6; beq.n 2f; nop.n; nop.n; 2: nop.n; nop.n"            /* CMP BEQ +2 H0 16 N1 */
    T8 t44_r12, "cmp r6, r6; beq.n 2f; nop.n; nop.n; 2: nop.w"            /* CMP BEQ +2 H0 32 N0 */
    T8 t44_r13, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; 2: nop.n"            /* CMP BEQ +2 H2 16 N1 */
    T8 t44_r14, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; 2: nop.w; nop.n"            /* CMP BEQ +2 H2 32 N2 */
    T8 t44_r15, "cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.n; nop.n"            /* CMP BEQ +4 H0 16 N1 */
    T8 t44_r16, "cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.w"            /* CMP BEQ +4 H0 32 N0 */
    T8 t44_r17, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.n"            /* CMP BEQ +4 H2 16 N1 */
    T8 t44_r18, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.w; nop.n"            /* CMP BEQ +4 H2 32 N2 */
    T8 t44_r19, "cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.n; nop.n"            /* CMP BEQ +6 H0 16 N1 */
    T8 t44_r20, "cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.w"            /* CMP BEQ +6 H0 32 N0 */
    T8 t44_r21, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.n"            /* CMP BEQ +6 H2 16 N1 */
    T8 t44_r22, "nop.n; cmp r6, r6; beq.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.w; nop.n"            /* CMP BEQ +6 H2 32 N2 */
    T8 t44_r23, "nop.n; b.n 2f; nop.n; nop.n; 2: nop.n; nop.n"            /* B +2 H0 16 N2 */
    T8 t44_r24, "nop.n; b.n 2f; nop.n; nop.n; 2: nop.w"            /* B +2 H0 32 N1 */
    T8 t44_r25, "b.n 2f; nop.n; nop.n; 2: nop.n"            /* B +2 H2 16 N0 */
    T8 t44_r26, "b.n 2f; nop.n; nop.n; 2: nop.w; nop.n"            /* B +2 H2 32 N1 */
    T8 t44_r27, "nop.n; b.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.n; nop.n"            /* B +4 H0 16 N2 */
    T8 t44_r28, "nop.n; b.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.w"            /* B +4 H0 32 N1 */
    T8 t44_r29, "b.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.n"            /* B +4 H2 16 N0 */
    T8 t44_r30, "b.n 2f; nop.n; nop.n; nop.n; nop.n; 2: nop.w; nop.n"            /* B +4 H2 32 N1 */
    T8 t44_r31, "nop.n; b.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.n; nop.n"            /* B +6 H0 16 N2 */
    T8 t44_r32, "nop.n; b.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.w"            /* B +6 H0 32 N1 */
    T8 t44_r33, "b.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.n"            /* B +6 H2 16 N0 */
    T8 t44_r34, "b.n 2f; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; 2: nop.w; nop.n"            /* B +6 H2 32 N1 */
    T8 t44_r35, "cmp r6, r6; bne.n 2f; 2:"            /* CMP BNE NOT TAKEN */
    T8 t44_r36, "nop.n; cmp r6, r6; bne.n 2f; 2: nop.n"            /* NOP CMP BNE NOP */

    /* the idle loop of T14, four ways. Each counts a word in memory and never ends, until its end is written over with a NOP
       (t44_endN). r0 = the word's address, for the form that has it in a register */
    .macro SPIN n, load, last, br=b.n
    .global t44_spin\n, t44_end\n
    .type t44_spin\n, %function
    .balign 4
t44_spin\n:
    push    {r4, lr}
    movs    r2, #0
    nop.n
    .balign 4
1:
    \load
    ldr     r4, [r3]
    adds    r4, #1
    str     r4, [r3]
    \last
t44_end\n:
    \br     1b
    pop     {r4, pc}
    .ltorg
    .size t44_spin\n, . - t44_spin\n
    .endm
    SPIN 0, "ldr.n r3, =t44_word", ""
    SPIN 1, "ldr.n r3, =__buf_t44_s1", ""
    SPIN 2, "mov r3, r0", ""

    /* the first one, counted and with the interrupts masked, to tell what the interrupts take from the others */
    .global t44_counted
    .type t44_counted, %function
    .balign 4
t44_counted:
    push    {r4, r5, r6, lr}
    mrs     r12, primask
    cpsid   i
    ldr     r6, [r2]
    nop.n
    .balign 4
1:
    ldr.n   r3, =t44_word
    ldr     r4, [r3]
    adds    r4, #1
    str     r4, [r3]
    subs    r1, r1, #1
    bne.n   1b
    dsb
    ldr     r5, [r2]
    msr     primask, r12
    subs    r0, r6, r5
    pop     {r4, r5, r6, pc}
    .ltorg
    .size t44_counted, . - t44_counted

    SPIN 3, "ldr.n r3, =t44_word", "subs r2, r2, #1", bne.n

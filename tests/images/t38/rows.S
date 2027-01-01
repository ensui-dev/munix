/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * uint32_t f(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value): T22's loop shape (tests/images/t22/timing.S).
 * 8 times the body per round; the time in ticks of the 24 MHz down-counter at `timer`. r0 = r6 = addr, r3 = r7 = value.
 */
    .syntax unified
    .thumb
    .text
    .macro T8 name, op
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7}
    mov     r6, r0
    mov     r7, r3
    mrs     r12, primask
    cpsid   i
    ldr     r4, [r2]
    .balign 4
1:
    .rept 8
    \op
    .endr
    subs    r1, r1, #1
    bne     1b
    dsb
    ldr     r5, [r2]
    msr     primask, r12
    subs    r0, r4, r5
    pop     {r4, r5, r6, r7}
    bx      lr
    .size \name, . - \name
    .endm
    T8 t38_nop, "nop"
    T8 t38_n1, "ldr r5, [r0]; adds r7, #1"
    T8 t38_n2, "ldr r5, [r0]; adds r5, #1"
    T8 t38_n3, "ldr r5, [r0]; nop; adds r7, #1"
    T8 t38_n4, "adds r6, #0; ldr r5, [r6]"
    T8 t38_n5, "adds r7, #1; ldr r5, [r6]"
    T8 t38_n6, "mov r6, r0; ldr r5, [r6]"
    T8 t38_n7, "add.w r6, r0, #0; ldr r5, [r6]"
    T8 t38_n8, "adds r6, #0; str r3, [r6]"

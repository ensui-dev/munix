/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T22 timed loops on core A (docs/t22.md parts 2 and 8). T10's loop shape: every function
 *     uint32_t f(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value)
 * runs iters x 8 operations and returns the TIMER ch1 ticks (24 MHz down-counter at `timer`) the loop took; t22_nop
 * is the baseline, so one operation costs (ticks - nop ticks) / operations + 1 NOP cycle. An "operation" is the whole
 * body a row repeats 8 times (an instruction, a pair, a store and its NOPs).
 *
 * r0 = addr and r3 = value reach the body; r6 = addr and r7 = value too (the divide rows: dividend, divisor).
 * Interrupts are masked (PRIMASK) except in the pend rows, whose caller raises the two lines above BASEPRI.
 */
    .syntax unified
    .thumb
    .text

    .macro HEAD name, mask
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7}
    mov     r6, r0
    mov     r7, r3
    .if \mask
    mrs     r12, primask
    cpsid   i
    .endif
    ldr     r4, [r2]
    .endm

    .macro TAIL name, mask
    subs    r1, r1, #1
    bne     1b
    dsb
    ldr     r5, [r2]
    .if \mask
    msr     primask, r12
    .endif
    subs    r0, r4, r5
    pop     {r4, r5, r6, r7}
    bx      lr
    .size \name, . - \name
    .endm

    /* 8 x one body (';' separates the instructions of a body) */
    .macro T8 name, op, mask=1
    HEAD \name, \mask
    .balign 4
1:
    .rept 8
    \op
    .endr
    TAIL \name, \mask
    .endm

    T8 t22_nop, "nop"                                           /* the baseline */

    /* part 2: the K rows (target in r0: SYSRAM1, the code bank, or SYSRAM0) */
    T8 t22_k1, "ldr r5, [r0]; nop"
    T8 t22_k2, "ldr.w r5, [r0]"
    T8 t22_k3, "ldr r5, [r0]; nop; nop; nop"
    T8 t22_k4, "str.w r3, [r0]"
    T8 t22_k5, "str r3, [r0]; nop"
    T8 t22_k6, "str r3, [r0]; nop; nop; nop"

    /* 8.1: interrupt entry, the line pended by a store to NVIC_ISPR (r0; r3 = the line bits, 0 = the baseline) */
    T8 t22_p_nobar, "str r3, [r0]; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n", 0
    T8 t22_p_dsb, "str r3, [r0]; dsb; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n", 0
    T8 t22_p_dsbisb, "str r3, [r0]; dsb; isb; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n", 0
    T8 t22_p_isb, "str r3, [r0]; isb; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n", 0

    /* 8.2: divides, the operands moved in before the loop (r6 / r7) */
    T8 t22_udiv, "udiv r5, r6, r7"
    T8 t22_sdiv, "sdiv r5, r6, r7"

    /* 8.3: 32-bit instructions in mixed code */
    T8 t22_mix1, "add.w r5, r5, r6; adds r7, #1"
    T8 t22_mix2, "adds r7, #1; add.w r5, r5, r6; add.w r5, r5, r6; adds r7, #1"
    T8 t22_mix3, "add.w r5, r5, r6, lsl #3"

    /* 8.4: stores spaced by 1, 3 or 7 NOPs (r0 = VOP DATA, or a RAM word as the twin) */
    T8 t22_st1, "str r3, [r0]; nop.n"
    T8 t22_st3, "str r3, [r0]; nop.n; nop.n; nop.n"
    T8 t22_st7, "str r3, [r0]; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n; nop.n"

    /* the 8.1 handlers: BX LR at halfword 0 of a word (line 13) and at halfword 2 (line 14) */
    .balign 4
    .global rk_irq13_handler
    .type rk_irq13_handler, %function
    .thumb_func
rk_irq13_handler:
    bx      lr
    .size rk_irq13_handler, . - rk_irq13_handler

    .balign 4
    nop.n
    .global rk_irq14_handler
    .type rk_irq14_handler, %function
    .thumb_func
rk_irq14_handler:
    bx      lr
    .size rk_irq14_handler, . - rk_irq14_handler

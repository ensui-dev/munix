/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Timed access loops for COREB_R_TIME (test images, specs test_images.md § T10 item g).
 * uint32_t tl_X(uint32_t addr, uint32_t iters, uint32_t timer): iters x 8 accesses with interrupts masked; returns
 * the TIMER ch1 ticks (24 MHz down-counter) the loop took. All three share one loop shape (8 accesses, SUBS, BNE),
 * so tl_nop gives the baseline: an access costs (ticks - nop ticks) / accesses + 1 NOP cycle.
 */
    .syntax unified
    .thumb
    .text

    .macro TL name, op
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5}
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
    pop     {r4, r5}
    bx      lr
    .size \name, . - \name
    .endm

    TL tl_ldr, "ldr r3, [r0]"
    TL tl_str, "str r3, [r0]"
    TL tl_nop, "nop"

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The accesses under test. Each is one 2-byte instruction with a label, so that the fault handler can tell it by its
 * address and go on behind it. r0 = address, r1 = value.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .text.poke, "ax", %progbits

    .macro POKE name, insn:vararg
    .global \name
    .global \name\()_i
    .type \name, %function
    .thumb_func
\name:
    dsb
\name\()_i:
    \insn
    dsb
    isb
    bx      lr
    .size \name, . - \name
    .endm

    POKE poke_w, str.n  r1, [r0]
    POKE poke_h, strh.n r1, [r0]
    POKE poke_b, strb.n r1, [r0]
    POKE poke_r, ldr.n  r0, [r0]

/* a store with ordinary instructions behind it, as in any program: a late fault shows how late */
    .global poke_run
    .global poke_run_i
    .global poke_run_end
    .type poke_run, %function
    .thumb_func
poke_run:
    dsb
poke_run_i:
    str.n   r1, [r0]
    .rept 32
    adds    r2, r2, #1
    .endr
    dsb
    isb
poke_run_end:
    bx      lr
    .size poke_run, . - poke_run

/* the same with slow instructions behind it: is a late fault late by instructions or by cycles? */
    .global poke_div
    .global poke_div_i
    .global poke_div_end
    .type poke_div, %function
    .thumb_func
poke_div:
    mvn     r2, #0x80000000
    movs    r3, #3
    dsb
poke_div_i:
    str.n   r1, [r0]
    .rept 16
    sdiv    r12, r2, r3
    .endr
    dsb
    isb
poke_div_end:
    bx      lr
    .size poke_div, . - poke_div

/*
 * A store without the privilege, as from an app. Then a store that must fault for want of privilege: its handler gives
 * the privilege back. r0 = address, r1 = value, r2 = NVIC_ICER(7).
 */
    .global poke_np
    .global poke_np_i
    .global poke_np_back
    .type poke_np, %function
    .thumb_func
poke_np:
    mrs     r12, control
    orr     r3, r12, #1
    msr     control, r3
    isb
    dsb
poke_np_i:
    str.n   r1, [r0]
    dsb
    isb
poke_np_back:
    str.n   r1, [r2]
    dsb
    isb
    msr     control, r12
    isb
    bx      lr
    .size poke_np, . - poke_np

/* 1000 stores to RAM, for their time */
    .global poke_loop
    .type poke_loop, %function
    .thumb_func
    .balign 8
poke_loop:
    mov     r2, #1000
1:  str.n   r1, [r0]
    subs    r2, r2, #1
    bne     1b
    dsb
    bx      lr
    .size poke_loop, . - poke_loop

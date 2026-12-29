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

/* a store without the privilege for it: the handler gives the privilege back */
    .global poke_np
    .global poke_np_i
    .type poke_np, %function
    .thumb_func
poke_np:
    mrs     r2, control
    orr     r3, r2, #1
    msr     control, r3
    isb
poke_np_i:
    str.n   r1, [r0]
    dsb
    isb
    msr     control, r2
    isb
    bx      lr
    .size poke_np, . - poke_np

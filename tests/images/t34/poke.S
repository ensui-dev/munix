/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * The accesses under test, each one instruction with a label, so that the fault handler can tell it by its address and go
 * on behind it. np_*: without privilege, as from an app; then a store that must fault for want of privilege, whose handler
 * gives the privilege back. r0 = address, r1 = value, r2 = an NVIC register that a 0 does nothing to.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .text.poke, "ax", %progbits

    .macro FN name
    .global \name
    .type \name, %function
    .thumb_func
\name:
    .endm

    FN pv_r
    dsb
    .global pv_r_i
pv_r_i:
    ldr.n   r0, [r0]
    dsb
    isb
    bx      lr

    .macro NP name, insn:vararg
    FN \name
    push    {r4, lr}
    mrs     r3, control
    orr     r3, r3, #1
    dsb
    msr     control, r3
    isb
    .global \name\()_i
\name\()_i:
    \insn
    dsb
    isb
    movs    r3, #0
    .global \name\()_back
\name\()_back:
    str.n   r3, [r2]
    dsb
    isb
    pop     {r4, pc}
    .endm

    NP np_r, ldr.n r0, [r0]
    NP np_w, str.n r1, [r0]
    NP np_x, blx r0

/* a buffered store that must fail, n instructions, then a system call: which of the two exceptions comes first? r1 = where
   in the row of NOPs to start (a Thumb address) */
    FN late
    push    {r4, lr}
    dsb
    .global late_i
late_i:
    str.n   r1, [r0]
    bx      r1
    .global late_nops
late_nops:
    .rept 16
    nop
    .endr
    svc     #0
    dsb
    isb
    .global late_end
late_end:
    pop     {r4, pc}

    FN SVC_Handler
    .rept 48
    nop
    .endr
    dsb
    bx      lr

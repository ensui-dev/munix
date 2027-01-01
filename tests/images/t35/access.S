/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The access under test: one instruction with a label, so that the fault handler knows it and goes on behind it. */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .text.access, "ax", %progbits

    .global t35_read
    .type t35_read, %function
    .thumb_func
t35_read:                               /* (address) -> the word */
    dsb
    .global t35_read_i
t35_read_i:
    ldr.n   r0, [r0]
    dsb
    isb
    bx      lr
    .size t35_read, . - t35_read

    .global t35_write
    .type t35_write, %function
    .thumb_func
t35_write:                              /* (address, value) */
    dsb
    .global t35_write_i
t35_write_i:
    str.n   r1, [r0]
    dsb
    isb
    bx      lr
    .size t35_write, . - t35_write

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Work for core B, the same all the time: loads, multiplications, a store. Core A copies it to 0x01000000, where core B starts. */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .rodata.t51_coreb, "a", %progbits
    .balign 4
    .set BASE, 0x01000000
    .global t51_coreb, t51_coreb_end
t51_coreb:
    .word   0x01022000
    .rept 63
    .word   BASE + 1 + (b_reset - t51_coreb)
    .endr
    .thumb_func
b_reset:
    cpsid   i
    movw    r4, #0x1000                     /* 0x01021000 */
    movt    r4, #0x0102
1:  ldr     r0, [r4]
    ldr     r1, [r4, #4]
    mla     r2, r0, r1, r2
    smull   r0, r3, r2, r1
    adds    r2, r2, r3
    str     r2, [r4, #8]
    b       1b
    .balign 4
t51_coreb_end:

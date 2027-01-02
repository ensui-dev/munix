/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T45: core B's program, copied to 0x01000000. It takes the time, runs one of five loops and takes the time again.
 * Words at 0x01001000: 0 the time, 4 the rounds (loop 4 writes both), 8 which loop, 12 rounds to do, 16/20 a word to read and to write,
 * 24 start, 28 end, 32 done.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb
    .section .rodata.t45_b, "a"
    .balign 4
    .global t45_b_start
t45_b_start:
    .word 0x01001800
    .rept 15
    .word 0x01000041
    .endr
    ldr   r0, 20f
    ldr   r1, 21f
    ldr   r2, [r1, #12]
    ldr   r4, [r1, #8]
    movs  r6, #0
    ldr   r5, [r0]
    cmp   r4, #1
    beq   1f
    cmp   r4, #2
    beq   2f
    cmp   r4, #3
    beq   3f
    cmp   r4, #4
    beq   4f
    .balign 4
10: subs  r2, r2, #1
    bne   10b
    b     9f
    .balign 4
1:  ldr   r3, [r1, #16]
    subs  r2, r2, #1
    bne   1b
    b     9f
    .balign 4
2:  str   r3, [r1, #20]
    subs  r2, r2, #1
    bne   2b
    b     9f
    .balign 4
3:  ldr   r3, [r0]
    subs  r2, r2, #1
    bne   3b
    b     9f
    .balign 4
4:  ldr   r3, [r0]
    str   r3, [r1]
    adds  r6, r6, #1
    str   r6, [r1, #4]
    subs  r2, r2, #1
    bne   4b
9:  dsb
    ldr   r3, [r0]
    str   r5, [r1, #24]
    str   r3, [r1, #28]
    movs  r3, #1
    str   r3, [r1, #32]
    dsb
8:  wfi
    b     8b
    .balign 4
20: .word 0x400E0028
21: .word 0x01001000
    .global t45_b_end
t45_b_end:

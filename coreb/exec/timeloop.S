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

/* T22 part 8.6: uint32_t tb_X(uint32_t a, uint32_t iters, uint32_t timer, uint32_t b), the same loop shape;
   r6 = r10 = a, r7 = r11 = b. Each in its own section: only an executive built with the option time_rows calls
   them (exec.c), and the link's --gc-sections drops them from every other */
    .macro TB name, op
    .section .text.\name, "ax", %progbits
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7, r8, r9, r10, r11}
    mov     r6, r0
    mov     r7, r3
    mov     r10, r0
    mov     r11, r3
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
    pop     {r4, r5, r6, r7, r8, r9, r10, r11}
    bx      lr
    .size \name, . - \name
    .endm

    TB tb_nop, "nop"
    TB tb_smull, "smull r8, r9, r6, r7"
    TB tb_smlal, "smlal r8, r9, r6, r7"
    TB tb_addw_lsl, "add.w r8, r5, r6, lsl #4"
    TB tb_addw, "add.w r8, r5, r6"
    TB tb_wb_ldr, "ldr r5, [r10, #4]!; ldr r3, [r11]"
    TB tb_ldr_wb, "ldr r3, [r11]; ldr r5, [r10, #4]!"
    TB tb_wb_nop, "ldr r5, [r10, #4]!; nop"
    TB tb_adds_dep, "adds r6, #4; ldr r5, [r6]"
    TB tb_adds_ind, "adds r7, #4; ldr r5, [r6]"

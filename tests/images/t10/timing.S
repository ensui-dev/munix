/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T10 timed loops on core A (specs test_images.md § T10). Every function:
 *     uint32_t f(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value)
 * runs iters x 8 operations and returns the TIMER ch1 ticks (24 MHz down-counter at `timer`) the loop took. They
 * share one loop shape (8 operations, SUBS, BNE), so t10_nop is the baseline: one operation costs
 * (ticks - nop ticks) / operations + 1 NOP cycle.
 *
 * Interrupts are masked (PRIMASK) except in t10_svc and t10_pend, which take exceptions: their caller raises the
 * SVC / IRQ priorities above BASEPRI instead.
 */
    .syntax unified
    .thumb
    .text

    .macro HEAD name, mask
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5}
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
    pop     {r4, r5}
    bx      lr
    .size \name, . - \name
    .endm

    /* 8 x one instruction */
    .macro T8 name, op, mask=1
    HEAD \name, \mask
    .balign 4
1:
    .rept 8
    \op
    .endr
    TAIL \name, \mask
    .endm

    T8 t10_ldr, "ldr r5, [r0]"              /* (a) APB, (b) SYSRAM0 / SYSRAM1, (f) HIGHRAM loads */
    T8 t10_str, "str r3, [r0]"              /* (b) SYSRAM0, (f) HIGHRAM stores (a DSB ends the loop) */
    T8 t10_ldrb, "ldrb r5, [r0]"            /* page 6: bytes */
    T8 t10_strb, "strb r3, [r0]"
    T8 t10_nop, "nop"                       /* the baseline */
    T8 t10_svc, "svc #0", 0                 /* (c) SVC entry + return (handler: BX LR) */

    /* (c) / (d) one or two IRQ lines pended by a store to NVIC_ISPR (value = the line bits; 0 = the baseline),
       DSB + ISB so the exception is taken before the next store */
    HEAD t10_pend, 0
    .balign 4
1:
    .rept 8
    str     r3, [r0]
    dsb
    isb
    .endr
    TAIL t10_pend, 0

    /* (e) 8 taken branches per pass: 16-bit B.N or 32-bit B.W, targets word-aligned or 2 bytes past a word
       boundary. The padding between a branch and its target never executes. */
    .macro BSTEP br, mis, to
    \br     \to\()f
    .balign 4
    .if \mis
    nop.n
    .endif
\to\():
    .endm

    .macro TB name, br, mis
    HEAD \name, 1
    .balign 4
1:
    BSTEP \br, \mis, 2
    BSTEP \br, \mis, 3
    BSTEP \br, \mis, 4
    BSTEP \br, \mis, 5
    BSTEP \br, \mis, 6
    BSTEP \br, \mis, 7
    BSTEP \br, \mis, 8
    BSTEP \br, \mis, 9
    TAIL \name, 1
    .endm

    TB t10_bn_al, b.n, 0
    TB t10_bn_un, b.n, 1
    TB t10_bw_al, b.w, 0
    TB t10_bw_un, b.w, 1

    /* page 5 (H, for ap30emu's load / store / barrier model): r3 = value, r0 = address, r1 the pass counter */
    T8 t10_addw, "add.w r5, r5, #1"         /* H1: a 32-bit ALU instruction */
    T8 t10_chase, "ldr r0, [r0]"            /* H2: dependent loads (the word holds its own address) */
    T8 t10_strreg, "str r3, [r0, r3]"       /* H3: register-offset store (r3 = 0: the same word) */
    T8 t10_strldr, "str r3, [r0]; ldr r5, [r0, #4]"   /* H4: store + load pairs */
    T8 t10_dsb, "dsb"                       /* H5 */
    T8 t10_isb, "isb"
    T8 t10_dmb, "dmb"
    T8 t10_msrbp, "msr basepri, r3"         /* H6: r3 = 0 (no masking) */
    T8 t10_mrsbp, "mrs r3, basepri"
    T8 t10_cpsie, "cpsid i; cpsie i"        /* H6: pairs (interrupts on between them; best of 3) */
    T8 t10_pushpop, "push {r4-r11}; pop {r4-r11}"     /* H9 */
    T8 t10_spin, "ldr r5, [r0]; adds r5, #1; str r5, [r0]"   /* H10: T13's FREE loop body */

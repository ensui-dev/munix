/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T49's timed loops (docs/t49.md), T22's shape: f(addr, iters, timer, value) runs iters x 8 copies of a body with the
 * interrupts masked and returns the ticks of TIMER ch1 (24 MHz, counts down at `timer`). r0 = addr, r5 = 0, r7 = value.
 * 9: is never reached. pre: once in every round of the loop. st = 1: the stack is at addr + 128 meanwhile.
 */
    .syntax unified
    .thumb
    .text

    .macro T8 name, op, pre="", tail="", st=0
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7, r8, lr}
    mov     r7, r3
    mrs     r8, primask
    cpsid   i
    ldr     r4, [r2]
    str     r4, [sp, #-8]!
    movs    r5, #0
    .if \st
    mov     r12, sp
    add.w   r6, r0, #128
    mov     sp, r6
    .endif
    .balign 4
1:
    \pre
    .rept 8
    \op
    .endr
    subs    r1, r1, #1
    bne.w   1b
    dsb
    ldr     r5, [r2]
    .if \st
    mov     sp, r12
    .endif
    msr     primask, r8
    ldr     r4, [sp], #8
    subs    r0, r4, r5
    pop     {r4, r5, r6, r7, r8, pc}
9:  b       9b
    .balign 4
8:  \tail
    .size \name, . - \name
    .endm

    T8 t49_nop, "nop.n"
    .balign 4
    .global t49_nop_end
t49_nop_end:
    T8 t49_r00, "cmp.n r7, r7"   /* CMP */
    T8 t49_r01, "cmp.w r7, r7"   /* CMP.W */
    T8 t49_r02, "cmp.n r7, r7; bne.n 9f"   /* CMP, BNE NOT */
    T8 t49_r03, "cmp.n r7, r7; bne.w 9f"   /* CMP, BNE.W NOT */
    T8 t49_r04, "cmp.n r7, r7; bne.w 9f; bne.w 9f"   /* CMP, BNE.W NOT X2 */
    T8 t49_r05, "cmp.n r7, r7; bne.w 9f; bne.w 9f; bne.w 9f"   /* CMP, BNE.W NOT X3 */
    T8 t49_r06, "nop.n; cmp.n r7, r7; bne.w 9f"   /* NOP CMP BNE.W NOT */
    T8 t49_r07, "cmp.w r7, r7; bhi.w 9f"   /* CMP.W, BHI.W NOT */
    T8 t49_r08, "b.n 2f; 2:"   /* B NEXT */
    T8 t49_r09, "b.w 2f; 2:"   /* B.W NEXT */
    T8 t49_r10, "cmp.n r7, r7; beq.n 2f; 2:"   /* CMP, BEQ NEXT */
    T8 t49_r11, "cmp.n r7, r7; beq.w 2f; 2:"   /* CMP, BEQ.W NEXT */
    T8 t49_r12, "tbb [pc, r5]; 3: .byte (2f - 3b) / 2, 0; 2:"   /* TBB */
    T8 t49_r13, "tbh [pc, r5, lsl #1]; 3: .short (2f - 3b) / 2; 2:"   /* TBH */
    T8 t49_r14, "tbh [pc, r5, lsl #1]; 3: .short (2f - 3b) / 2, 0; 2:"   /* TBH, WORD ALIGNED */
    T8 t49_r15, "adds r5, #1", pre="movs r5, #0"   /* ADDS */

    /* ADDS, LDR PC: every copy jumps to the next one, by a table */
    .global t49_r16
    .type t49_r16, %function
    .balign 4
t49_r16:
    push    {r4, r5, r6, r7, r8, lr}
    mrs     r8, primask
    cpsid   i
    ldr     r4, [r2]
    nop.n
    .balign 4
1:  movs    r5, #0
    .irp k, 1, 2, 3, 4, 5, 6, 7, 8
    adds    r5, #1
    ldr.w   pc, [r0, r5, lsl #2]
.Lt\k:
    .endr
    subs    r1, r1, #1
    bne.w   1b
    dsb
    ldr     r5, [r2]
    msr     primask, r8
    subs    r0, r4, r5
    pop     {r4, r5, r6, r7, r8, pc}
    .size t49_r16, . - t49_r16
    .balign 4
    .global t49_table
t49_table:
    .word   0
    .irp k, 1, 2, 3, 4, 5, 6, 7, 8
    .word   .Lt\k + 1
    .endr
    .global t49_r17
    .thumb_set t49_r17, t49_r16   /* SAME, TABLE BANK 0 */
    T8 t49_r18, "bl 8f", tail="bx lr"   /* BL, BX LR */
    T8 t49_r19, "bl 8f", tail="push {r4, lr}; pop {r4, pc}"   /* BL, PUSH2, POP2 PC */
    T8 t49_r20, "bl 8f", tail="push {r4, r5, r6, lr}; pop {r4, r5, r6, pc}"   /* BL, PUSH4, POP4 PC */
    T8 t49_r21, "bl 8f", tail="push {r4, lr}; pop.w {r4, lr}; bx lr"   /* BL PUSH2 POP2 BX LR */
    T8 t49_r22, "push {r4, r5}; pop {r4, r5}"   /* PUSH2, POP2 */
    T8 t49_r23, "push {r4, r5}; pop {r4, r5}", st=1   /* SAME, STACK BANK 1 */

    /* iters calls of fib(12), T47's recursion as the compiler wrote it. Runs wherever it is copied */
    .global t49_fib
    .type t49_fib, %function
    .balign 4
t49_fib:
    push    {r4, r5, r6, r7, r8, r9, r10, lr}
    mov     r7, r1
    mov     r9, r2
    mrs     r8, primask
    cpsid   i
    ldr.w   r10, [r9]
1:  movs    r0, #12
    bl      7f
    subs    r7, r7, #1
    bne.n   1b
    dsb
    ldr.w   r5, [r9]
    msr     primask, r8
    sub.w   r0, r10, r5
    pop     {r4, r5, r6, r7, r8, r9, r10, pc}
    .balign 4
7:  cmp     r0, #1
    beq.n   6f
    push    {r4, r5, r6, lr}
    mov     r5, r0
    mov     r4, r0
    movs    r6, #0
5:  subs    r0, r4, #1
    bl      7b
    subs    r4, #2
    cmp     r4, #1
    add     r6, r0
    bhi.n   5b
    and.w   r0, r5, #1
    add     r0, r6
    pop     {r4, r5, r6, pc}
6:  bx      lr
    .balign 4
    .global t49_fib_end
t49_fib_end:

    /* the virtual machine's way to an instruction (apps/wasmvm/wasm.c run(), as compiled): iters times to the same one, whose code
       is the byte at addr (0x41). Runs wherever it is copied */
    .global t49_vm
    .type t49_vm, %function
    .balign 4
t49_vm:
    push    {r4, r5, r6, r7, r8, r10, r11, lr}
    mov     r10, r1
    mov     r11, r2
    mov     r5, r0
    add.w   r8, r0, #16
    mrs     r12, primask
    cpsid   i
    ldr.w   r6, [r11]
    nop.n
    .balign 4
1:  subs.w  r10, r10, #1
    bne.n   2f
    b.w     9f
2:  cmp     r5, r8
    bcs.w   9f
    ldrb    r4, [r5, #0]
    cmp     r4, #196
    bhi.w   9f
    cmp     r4, #53
    add.w   r7, r5, #1
    bls.w   9f
    sub.w   r3, r4, #54
    cmp     r3, #142
    bhi.w   9f
    tbh     [pc, r3, lsl #1]
3:  .rept   12
    .short  (4f - 3b) / 2
    .endr
4:  b.w     1b
9:  dsb
    ldr.w   r5, [r11]
    msr     primask, r12
    subs    r0, r6, r5
    pop     {r4, r5, r6, r7, r8, r10, r11, pc}
    .balign 4
    .global t49_vm_end
t49_vm_end:

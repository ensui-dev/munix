/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T50's timed loops (docs/t50.md). f(addr, iters, timer, value) runs with the interrupts masked and returns the ticks of TIMER ch1
 * (24 MHz, counts down at `timer`). T8: iters x 8 copies of a body, r0 = addr, r5 = 0, r7 = value; 9: is never reached; pre: once in
 * every round; st = 1: the stack is at addr meanwhile.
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
    mov     sp, r0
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

    /* A: T49's t49_vm, cut after each step; r5 = the byte's address. nop: one more halfword before LDRB. nar: the three B<c> 16-bit */
    .macro VM name, step, nop, nar
    .global \name
    .type \name, %function
    .balign 4
\name:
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
2:
    .if \step >= 1
    cmp     r5, r8
    .if \nar
    bcs.n   9f
    .else
    bcs.w   9f
    .endif
    .endif
    .if \step >= 2
    .if \nop
    nop.n
    .endif
    ldrb    r4, [r5, #0]
    .endif
    .if \step >= 3
    cmp     r4, #196
    .if \nar
    bhi.n   9f
    .else
    bhi.w   9f
    .endif
    .endif
    .if \step >= 4
    cmp     r4, #53
    add.w   r7, r5, #1
    .if \nar
    bls.n   9f
    .else
    bls.w   9f
    .endif
    .endif
    .if \step >= 5
    sub.w   r3, r4, #54
    cmp     r3, #142
    .if \nar
    bhi.n   9f
    .else
    bhi.w   9f
    .endif
    .endif
    .if \step >= 6
    tbh     [pc, r3, lsl #1]
3:  .rept   12
    .short  (4f - 3b) / 2
    .endr
    .endif
4:  b.w     1b
9:  dsb
    ldr.w   r5, [r11]
    msr     primask, r12
    subs    r0, r6, r5
    pop     {r4, r5, r6, r7, r8, r10, r11, pc}
    .size \name, . - \name
    .endm

    /* D: eight jumps, each to the next copy. The addresses lie in a table that the stack pointer walks through (pairs: 0, address);
       r0 = where the copy of the table is, and the routine fills it itself before it starts the clock */
    .macro RET name, load, jump, head="nop.n"
    .global \name
    .type \name, %function
    .balign 4
\name:
    push    {r4, r5, r6, r7, r8, lr}
    adr.w   r3, 5f
    movs    r5, #16
6:  ldr     r4, [r3], #4
    str     r4, [r0], #4
    subs    r5, r5, #1
    bne.n   6b
    sub.w   r0, r0, #64
    mov     r12, sp
    mrs     r8, primask
    cpsid   i
    ldr     r4, [r2]
    mov     r7, r4
    .balign 4
1:  mov     sp, r0
    \head
    .irp k, 1, 2, 3, 4, 5, 6, 7, 8
    \load
    \jump
.L\name\()_\k:
    .endr
    subs    r1, r1, #1
    bne.w   1b
    dsb
    ldr     r5, [r2]
    mov     sp, r12
    msr     primask, r8
    subs    r0, r7, r5
    pop     {r4, r5, r6, r7, r8, pc}
    .balign 4
5:  .irp k, 1, 2, 3, 4, 5, 6, 7, 8
    .word   0, .L\name\()_\k + 1
    .endr
    .size \name, . - \name
    .endm

    T8 t50_nop, "nop.n"
    .balign 4
    .global t50_nop_end
t50_nop_end:
    VM t50_r00, 0, 0, 0   /* A0 HEAD */
    VM t50_r01, 1, 0, 0   /* A1 +CMP BCS */
    VM t50_r02, 2, 0, 0   /* A2 +LDRB */
    VM t50_r03, 3, 0, 0   /* A3 +CMP BHI */
    VM t50_r04, 4, 0, 0   /* A4 +CMP ADD BLS */
    VM t50_r05, 5, 0, 0   /* A5 +SUB CMP BHI */
    VM t50_r06, 6, 0, 0   /* A6 +TBH */
    VM t50_r07, 2, 1, 0   /* A2 NOP +LDRB */
    VM t50_r08, 3, 1, 0   /* A3 NOP +CMP BHI */
    VM t50_r09, 6, 1, 0   /* A6 NOP +TBH */
    VM t50_r10, 6, 0, 1   /* A6 SHORT BRANCHES */
    T8 t50_r11, "ldrb.n r3, [r0]", pre="cmp.w r7, r7"   /* B0 LDRB */
    T8 t50_r12, "bne.w 9f; ldrb.n r3, [r0]", pre="cmp.w r7, r7"   /* B1 BNE.W LDRB */
    T8 t50_r13, "ldrb.n r3, [r0]; cmp.n r3, #65; bne.w 9f", pre="cmp.w r7, r7"   /* B3 LDRB CMP BNE.W */
    T8 t50_r14, "bne.n 9f; ldrb.n r3, [r0]", pre="cmp.w r7, r7"   /* B4 BNE.N LDRB */
    T8 t50_r15, "tbh [r0, r5, lsl #1]; nop.n; 2:"   /* B5 TBH, TABLE IN */
    T8 t50_r16, "str.n r7, [r0]"   /* C0 STR */
    T8 t50_r17, "b.n 2f; 2: str.n r7, [r0]"   /* C1 B STR */
    T8 t50_r18, "b.n 2f; 2: nop.n; str.n r7, [r0]"   /* C2 B NOP STR */
    T8 t50_r19, "b.n 2f; 2: str.n r7, [r0]; str.n r7, [r0, #4]"   /* C3 B STR STR */
    T8 t50_r20, "b.n 2f; 2: strb.n r7, [r0]"   /* C4 B STRB */
    T8 t50_r21, "bl 8f", tail="push {r4, lr}; pop {r4, pc}", st=1   /* C5 BL PUSH2 POP2PC */
    RET t50_r22, "pop.w {r4, lr}", "bx lr"   /* D1 POP LR BX LR */
    RET t50_r23, "add sp, #8; ldr.n r3, [sp, #4]", "bx r3", "sub sp, #8"   /* D2 LDR BX */
    RET t50_r24, "add sp, #8; ldr.n r3, [sp, #4]", "blx r3", "sub sp, #8"   /* D3 LDR BLX */
    RET t50_r25, "pop.w {r4, lr}; nop.n", "bx lr"   /* D4 POP LR NOP BX */
    RET t50_r26, "ldr.n r3, [sp, #4]; add sp, #8", "bx r3"   /* D2 LDR ADD BX */
    RET t50_r27, "ldr.n r3, [sp, #4]; add sp, #8", "blx r3"   /* D3 LDR ADD BLX */

    /* E: a small interpreter: three opcodes in turn, 24 of them from the bytes at addr, iters times. Runs wherever it is copied */
    .global t50_three
    .type t50_three, %function
    .balign 4
t50_three:
    push    {r4, r5, r6, r7, r8, lr}
    mov     r7, r3
    mrs     r8, primask
    cpsid   i
    ldr     r12, [r2]
1:  mov     r5, r0
2:  ldrb    r4, [r5], #1
    cmp     r4, #3
    bhi.n   9f
    tbb     [pc, r4]
3:  .byte   (4f - 3b) / 2, (5f - 3b) / 2, (6f - 3b) / 2, (7f - 3b) / 2
4:  adds    r7, #5
    b.n     2b
5:  eor.w   r7, r7, r7, lsl #3
    b.n     2b
6:  str     r7, [r0, #32]
    b.n     2b
7:  subs    r1, r1, #1
    bne.n   1b
9:  dsb
    ldr     r5, [r2]
    msr     primask, r8
    sub.w   r0, r12, r5
    pop     {r4, r5, r6, r7, r8, pc}
    .balign 4
    .global t50_three_end
t50_three_end:

    /* iters calls of fib(12), T47's recursion as the compiler wrote it. Runs wherever it is copied */
    .global t50_fib
    .type t50_fib, %function
    .balign 4
t50_fib:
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
    .global t50_fib_end
t50_fib_end:

    /* the virtual machine's way to an instruction (apps/wasmvm/wasm.c run(), as compiled): iters times to the same one, whose code
       is the byte at addr (0x41). Runs wherever it is copied */
    .global t50_vm
    .type t50_vm, %function
    .balign 4
t50_vm:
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
    .global t50_vm_end
t50_vm_end:

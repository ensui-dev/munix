/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T52's timed loops (docs/t52.md). f(addr, iters, timer, value) runs with the interrupts masked and returns the ticks of TIMER ch1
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

    /* Eight jumps, each to the next copy. The addresses lie in a table that the stack pointer walks through (pairs: 0, address);
       r0 = where the copy of the table is, and the routine fills it itself before it starts the clock. own = 1: each copy makes
       its jump's address from the last one in r3 */
    .macro RET name, load, jump, head="nop.n", own=0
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
    .if \own
    adr.w   r3, 1f
    add.w   r3, r3, #(4f - 1f) + 65
    .endif
    .balign 4
1:  mov     sp, r0
    \head
4:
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

    T8 t52_nop, "nop.n"
    T8 t52_nop_odd, "nop.n", pre="nop.n"
    T8 t52_r00, "b.n 2f; 2: str.n r7, [r0]"   /* B STR 0 */
    T8 t52_r01, "b.n 2f; 2: str.n r7, [r0]", pre="nop.n"   /* B STR 1 */
    T8 t52_r02, "b.n 2f; 2: nop.n; str.n r7, [r0]; nop.n"   /* B NOP STR NOP 0 */
    T8 t52_r03, "b.n 2f; 2: nop.n; str.n r7, [r0]; nop.n", pre="nop.n"   /* B NOP STR NOP 1 */
    T8 t52_r04, "b.n 2f; 2: nop.n; nop.n; str.n r7, [r0]"   /* B NOP2 STR 0 */
    T8 t52_r05, "b.n 2f; 2: nop.n; nop.n; str.n r7, [r0]", pre="nop.n"   /* B NOP2 STR 1 */
    T8 t52_r06, "b.n 2f; 2: nop.n; nop.n; nop.n; str.n r7, [r0]; nop.n"   /* B NOP3 STR NOP 0 */
    T8 t52_r07, "b.n 2f; 2: nop.n; nop.n; nop.n; str.n r7, [r0]; nop.n", pre="nop.n"   /* B NOP3 STR NOP 1 */
    T8 t52_r08, "b.n 2f; 2: str.n r7, [r0]; nop.n; str.n r7, [r0, #4]"   /* B STR NOP STR 0 */
    T8 t52_r09, "b.n 2f; 2: str.n r7, [r0]; nop.n; str.n r7, [r0, #4]", pre="nop.n"   /* B STR NOP STR 1 */
    T8 t52_r10, "b.n 2f; 2: str.n r7, [r0]; str.n r7, [r0, #4]; nop.n"   /* B STR STR NOP 0 */
    T8 t52_r11, "b.n 2f; 2: str.n r7, [r0]; str.n r7, [r0, #4]; nop.n", pre="nop.n"   /* B STR STR NOP 1 */
    T8 t52_r12, "str.n r7, [r0]; nop.n"   /* STR NOP 0 */
    T8 t52_r13, "str.n r7, [r0]; nop.n", pre="nop.n"   /* STR NOP 1 */
    T8 t52_r14, "str.n r7, [r0]; nop.n; nop.n; nop.n"   /* STR NOP3 0 */
    T8 t52_r15, "str.n r7, [r0]; nop.n; nop.n; nop.n", pre="nop.n"   /* STR NOP3 1 */
    T8 t52_r16, "str.n r7, [r0]; str.n r7, [r0, #4]; nop.n; nop.n"   /* STR STR NOP2 0 */
    T8 t52_r17, "str.n r7, [r0]; str.n r7, [r0, #4]; nop.n; nop.n", pre="nop.n"   /* STR STR NOP2 1 */
    T8 t52_r18, "str.w r7, [r0]"   /* STR.W 0 */
    T8 t52_r19, "str.w r7, [r0]", pre="nop.n"   /* STR.W 1 */
    T8 t52_r20, "b.n 2f; 2: str.w r7, [r0]; nop.n"   /* B STR.W NOP 0 */
    T8 t52_r21, "b.n 2f; 2: str.w r7, [r0]; nop.n", pre="nop.n"   /* B STR.W NOP 1 */
    T8 t52_r22, "str.n r7, [r0]; ldr.n r3, [r0, #8]"   /* STR LDR 0 */
    T8 t52_r23, "str.n r7, [r0]; ldr.n r3, [r0, #8]", pre="nop.n"   /* STR LDR 1 */
    T8 t52_r24, "ldr.n r3, [r0, #8]; str.n r7, [r0]"   /* LDR STR 0 */
    T8 t52_r25, "ldr.n r3, [r0, #8]; str.n r7, [r0]", pre="nop.n"   /* LDR STR 1 */
    T8 t52_r26, "b.n 2f; 2: ldr.n r3, [r0]"   /* B LDR 0 */
    T8 t52_r27, "b.n 2f; 2: ldr.n r3, [r0]", pre="nop.n"   /* B LDR 1 */
    T8 t52_r28, "bl 7f", tail="7: push {r4, lr}; pop {r4, pc}", st=1   /* BL PUSH2 F0 0 */
    T8 t52_r29, "bl 7f", pre="nop.n", tail="7: push {r4, lr}; pop {r4, pc}", st=1   /* BL PUSH2 F0 1 */
    T8 t52_r30, "bl 7f", tail="nop.n; 7: push {r4, lr}; pop {r4, pc}", st=1   /* BL PUSH2 F1 0 */
    T8 t52_r31, "bl 7f", pre="nop.n", tail="nop.n; 7: push {r4, lr}; pop {r4, pc}", st=1   /* BL PUSH2 F1 1 */
    T8 t52_r32, "bl 7f", tail="7: push {r4, r5, r6, lr}; pop {r4, r5, r6, pc}", st=1   /* BL PUSH4 F0 0 */
    T8 t52_r33, "bl 7f", pre="nop.n", tail="7: push {r4, r5, r6, lr}; pop {r4, r5, r6, pc}", st=1   /* BL PUSH4 F0 1 */
    T8 t52_r34, "bl 7f", tail="nop.n; 7: push {r4, r5, r6, lr}; pop {r4, r5, r6, pc}", st=1   /* BL PUSH4 F1 0 */
    T8 t52_r35, "bl 7f", pre="nop.n", tail="nop.n; 7: push {r4, r5, r6, lr}; pop {r4, r5, r6, pc}", st=1   /* BL PUSH4 F1 1 */
    RET t52_r36, "add sp, #8; ldr.n r3, [sp, #4]", "bx r3; nop.n", "sub sp, #8"   /* LDR BX 0 */
    RET t52_r37, "add sp, #8; ldr.n r3, [sp, #4]", "bx r3; nop.n", "sub sp, #8; nop.n"   /* LDR BX 1 */
    RET t52_r38, "add sp, #8; ldr.n r3, [sp, #4]; nop.n", "bx r3", "sub sp, #8"   /* LDR NOP BX 0 */
    RET t52_r39, "add sp, #8; ldr.n r3, [sp, #4]; nop.n", "bx r3", "sub sp, #8; nop.n"   /* LDR NOP BX 1 */
    RET t52_r40, "add sp, #8; ldr.n r3, [sp, #4]; nop.n; nop.n", "bx r3; nop.n", "sub sp, #8"   /* LDR NOP2 BX 0 */
    RET t52_r41, "add sp, #8; ldr.n r3, [sp, #4]; nop.n; nop.n", "bx r3; nop.n", "sub sp, #8; nop.n"   /* LDR NOP2 BX 1 */
    RET t52_r42, "add sp, #8; ldr.n r3, [sp, #4]; nop.n; nop.n; nop.n", "bx r3", "sub sp, #8"   /* LDR NOP3 BX 0 */
    RET t52_r43, "add sp, #8; ldr.n r3, [sp, #4]; nop.n; nop.n; nop.n", "bx r3", "sub sp, #8; nop.n"   /* LDR NOP3 BX 1 */
    RET t52_r44, "adds r3, #8; ldr.n r4, [sp, #4]", "bx r3; nop.n", "sub.w r3, r3, #64", own=1   /* LDR R4 BX R3 0 */
    RET t52_r45, "adds r3, #8; ldr.n r4, [sp, #4]", "bx r3; nop.n", "sub.w r3, r3, #64; nop.n", own=1   /* LDR R4 BX R3 1 */
    RET t52_r46, "adds r3, #8; nop.n", "bx r3; nop.n", "sub.w r3, r3, #64", own=1   /* NOP BX R3 0 */
    RET t52_r47, "adds r3, #8; nop.n", "bx r3; nop.n", "sub.w r3, r3, #64; nop.n", own=1   /* NOP BX R3 1 */

    /* iters x 512 bytes copied 16 at a time with LDM and STM, from addr + 512 to addr */
    .global t52_copy
    .type t52_copy, %function
    .balign 4
t52_copy:
    push    {r4, r5, r6, r7, r8, r9, r10, lr}
    mov     r12, r2
    mov     r8, r1
    mrs     r9, primask
    cpsid   i
    ldr.w   r10, [r12]
1:  mov     r1, r0
    add.w   r2, r0, #512
    add.w   lr, r0, #512
2:  ldmia   r2!, {r3, r4, r5, r6}
    stmia   r1!, {r3, r4, r5, r6}
    cmp     r1, lr
    bne.n   2b
    subs.w  r8, r8, #1
    bne.n   1b
    dsb
    ldr.w   r5, [r12]
    msr     primask, r9
    sub.w   r0, r10, r5
    pop     {r4, r5, r6, r7, r8, r9, r10, pc}
    .size t52_copy, . - t52_copy

    /* iters calls of fib(12), the stack at addr unless that is 0; T47's recursion as the compiler wrote it. Runs wherever it is copied */
    .global t52_fib
    .type t52_fib, %function
    .balign 4
t52_fib:
    push    {r4, r5, r6, r7, r8, r9, r10, lr}
    mov     r7, r1
    mov     r9, r2
    mrs     r8, primask
    cpsid   i
    mov     r12, sp
    cbz     r0, 2f
    mov     sp, r0
2:  ldr.w   r10, [r9]
1:  movs    r0, #12
    bl      7f
    subs    r7, r7, #1
    bne.n   1b
    dsb
    mov     sp, r12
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
    .global t52_fib_end
t52_fib_end:

    /* the virtual machine's way to an instruction (apps/wasmvm/wasm.c run(), as compiled): iters times to the same one, whose code
       is the byte at addr (0x41). Runs wherever it is copied */
    .global t52_vm
    .type t52_vm, %function
    .balign 4
t52_vm:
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
    .global t52_vm_end
t52_vm_end:

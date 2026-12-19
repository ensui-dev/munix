/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Syscall entry for user tasks (ARMv7-M; specs architecture.md § 5.3).
 *
 *   SVC #0 (from a user task, unprivileged): port_svc() makes the thread privileged, remembers the return address
 *          and resumes the thread at port_sys_tramp instead, with the task's r0-r3 and r12 untouched.
 *   port_sys_tramp (thread mode, privileged, on the task's own stack): calls k_syscall(r0, r1, r2, r3, r12) like
 *          any function, so the kernel may block in it; then SVC #1 with the results in r0 / r1.
 *   SVC #1 (from the trampoline): port_svc() drops the privilege and resumes the task after its SVC #0.
 * Anything else ends the task (a user task) or is a kernel bug (a fault).
 */
    .syntax unified
    .cpu cortex-m3
    .thumb

    .section .text.SVC_Handler, "ax", %progbits
    .global SVC_Handler
    .type SVC_Handler, %function
    .thumb_func
SVC_Handler:
    tst     lr, #4
    beq     1f                      /* from handler mode or on MSP: never a task's call */
    mrs     r0, psp
    ldr     r1, [r0, #24]           /* stacked PC: the instruction after the SVC */
    ldrb    r1, [r1, #-2]           /* the SVC's immediate */
    b       port_svc                /* returns through EXC_RETURN in lr */
1:  udf     #0                      /* escalates to HardFault: the image's fault handler */
    .size SVC_Handler, . - SVC_Handler

    .section .text.port_sys_tramp, "ax", %progbits
    .global port_sys_tramp
    .type port_sys_tramp, %function
    .thumb_func
port_sys_tramp:
    push    {r4, r5, r6, lr}        /* lr = the task's own lr, given back below */
    mov     r4, sp
    mov     r5, r12                 /* the syscall number: the 5th argument */
    sub     r6, r4, #8
    bic     r6, r6, #7              /* 8-byte aligned for the call (the task's sp may not be) */
    mov     sp, r6
    str     r5, [sp]
    bl      k_syscall               /* r0 / r1 = results */
    mov     sp, r4
    pop     {r4, r5, r6, lr}
    svc     #1
    b       .                       /* not reached */
    .size port_sys_tramp, . - port_sys_tramp

    .section .text.port_dead_stub, "ax", %progbits
    .global port_dead_stub
    .type port_dead_stub, %function
    .thumb_func
port_dead_stub:                     /* where an ended task would resume; the scheduler never runs it again */
    b       .
    .size port_dead_stub, . - port_dead_stub

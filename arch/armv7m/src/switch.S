/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * PendSV: the context switch (ARMv7-M, no FPU). Runs at the lowest priority,
 * so it only ever interrupts thread code. On entry the hardware has stacked
 * R0-R3, R12, LR, PC, xPSR on the task's PSP; this saves R4-R11 below them,
 * asks the kernel for the next task (k_switch, with the kernel-aware band
 * masked) and restores that task's R4-R11 and PSP. All tasks run in thread
 * mode on PSP, so the return always uses EXC_RETURN 0xFFFFFFFD (the very first
 * switch comes from thread mode on MSP, which is abandoned).
 *
 * The DSB comes first: a store of the task that is leaving may still be on its way, and if it faults, it does so here, while
 * that task is still the current one (fault_user_hook knows the place: up to port_switch_own).
 *
 * struct k_task has the saved SP as its first member and its privilege state (the CONTROL value: nPRIV for a
 * user task, which is privileged only inside a syscall) as its second.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb

    .section .text.PendSV_Handler, "ax", %progbits
    .global PendSV_Handler
    .type PendSV_Handler, %function
    .thumb_func
PendSV_Handler:
    dsb
    ldr     r2, =k_cur
    .global port_switch_own
port_switch_own:
    ldr     r1, [r2]                /* r1 = current task (NULL at start) */
    cbz     r1, 1f
    mrs     r0, psp
    stmdb   r0!, {r4-r11}
    str     r0, [r1]                /* cur->sp */
    mrs     r3, control
    str     r3, [r1, #4]            /* cur->ctrl: nPRIV (a user task may be inside a syscall, privileged) */
1:  ldr     r3, =port_basepri_kernel
    ldr     r3, [r3]
    msr     basepri, r3
    mov     r0, r1
    bl      k_switch                /* r0 = next task (k_cur updated) */
    movs    r3, #0
    msr     basepri, r3
    ldr     r3, [r0, #4]            /* next->ctrl: in handler mode only nPRIV is written */
    msr     control, r3
    isb
    ldr     r1, [r0]                /* next->sp */
    ldmia   r1!, {r4-r11}
    msr     psp, r1
    ldr     r3, =port_exc_return
    ldr     lr, [r3]
    bx      lr
    .size PendSV_Handler, . - PendSV_Handler

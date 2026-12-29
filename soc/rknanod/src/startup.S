/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD core-A entry, written from the MUNIX specs (platform.md, Behaviour 1)
 * and the ARMv7-M exception model.
 *
 * The IDB loader copies stage3 sections 0-2, zeroes their bss, sets VTOR to
 * the table at 0x03004000 and jumps through it in privileged thread mode on
 * MSP. We capture the mask registers as found, mask interrupts, zero bss again
 * (cheap; do not trust the loader for anything else) and call
 * munix_entry(&state). The state block lives on the stack.
 */
    .syntax unified
    .cpu cortex-m3
    .thumb

    .section .text.reset, "ax", %progbits
    .global Reset_Handler
    .type Reset_Handler, %function
    .thumb_func
Reset_Handler:
    mrs     r0, primask
    mrs     r1, faultmask
    mrs     r2, basepri
    mrs     r3, control
    cpsid   i
    mov     r12, sp
    push    {r0-r3}             /* state: primask, faultmask, basepri, control */
    mov     r0, r12
    push    {r0}                /* state: msp at entry (pushed last = lowest) */
    /* zero .bss: [__bss_start, __bss_end) */
    ldr     r0, =__bss_start
    ldr     r1, =__bss_end
    movs    r2, #0
1:  cmp     r0, r1
    bhs     2f
    str     r2, [r0], #4
    b       1b
2:  mov     r0, sp              /* struct rk_entry_state * */
    bl      munix_entry
3:  b       3b
    .size Reset_Handler, . - Reset_Handler

/*
 * uint32_t probe_read(uint32_t addr)
 * A single narrow load. If it faults, the fault handler recognises the PC
 * (probe_read_insn), returns RK_PROBE_FAULT in r0 and skips the 2-byte insn.
 */
    .section .text.probe, "ax", %progbits
    .global probe_read
    .global probe_read_insn
    .type probe_read, %function
    .thumb_func
probe_read:
probe_read_insn:
    ldr.n   r0, [r0]
    bx      lr
    .size probe_read, . - probe_read

/*
 * void call_on_stack(void (*fn)(void), uint32_t sp_top)
 * Runs fn on another stack, then restores the original SP. Used by tests that
 * must not touch the normal stack RAM.
 */
    .global call_on_stack
    .type call_on_stack, %function
    .thumb_func
call_on_stack:
    push    {r4, lr}
    mov     r4, sp
    mov     sp, r1
    blx     r0
    mov     sp, r4
    pop     {r4, pc}
    .size call_on_stack, . - call_on_stack

/* Common fault entry: r0 = exception frame, r1 = EXC_RETURN, r2 = IPSR */
    .weak   fault_user_hook
    .global Fault_Handler
    .type Fault_Handler, %function
    .thumb_func
Fault_Handler:
    push    {r4, lr}
    ldr     r3, =fault_user_hook    /* weak: present only with user tasks (arch/armv7m/user) */
    cbz     r3, 1f
    tst     lr, #4
    itte    eq
    mrseq   r0, msp
    addeq   r0, r0, #8              /* behind the two words pushed above */
    mrsne   r0, psp
    mov     r1, lr
    blx     r3
    cbnz    r0, 2f                  /* a user task's fault: that task has been ended, resume scheduling */
1:  ldr     r1, [sp, #4]            /* EXC_RETURN */
    tst     r1, #4
    itte    eq
    mrseq   r0, msp
    addeq   r0, r0, #8
    mrsne   r0, psp
    mrs     r2, ipsr
    bl      fault_handler_c
2:  pop     {r4, pc}            /* returns only for recoverable probe faults and ended user tasks */
    .size Fault_Handler, . - Fault_Handler

    .global Default_IRQ_Handler
    .type Default_IRQ_Handler, %function
    .thumb_func
Default_IRQ_Handler:
    mrs     r0, ipsr
    push    {r4, lr}
    bl      irq_unexpected
    pop     {r4, pc}
    .size Default_IRQ_Handler, . - Default_IRQ_Handler

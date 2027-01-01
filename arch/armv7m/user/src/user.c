/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * User tasks on ARMv7-M (M10; specs architecture.md § 4.6 layer 1, § 5.3, § 5.5). Without an MPU an unprivileged
 * task can still read and write most memory; what it cannot do is mask interrupts, touch the NVIC, SysTick or the
 * SCB, or survive a fault: the fault ends that task only, and the rest of the system keeps running.
 */
#include <stdint.h>
#include "armv7m.h"
#include "munix/kernel.h"
#include "munix/ksys.h"
#include "munix/port_user.h"

#define XPSR_THUMB      (1u << 24)
#define XPSR_IT_MASK    0x0600FC00u
#define XPSR_PADDED     (1u << 9)               /* of the frame it lies in: a word was left out to align it */
#define SCB_CCR         0xE000ED14u
#define CCR_DIV_0_TRP   (1u << 4)
#define SCB_CFSR_ADDR   0xE000ED28u
#define SCB_HFSR_ADDR   0xE000ED2Cu

void port_sys_tramp(void);
void port_dead_stub(void);
void port_svc(uint32_t *frame, unsigned imm);

static inline uint32_t get_control(void)
{
    uint32_t v;
    __asm volatile("mrs %0, control" : "=r"(v));
    return v;
}
static inline void set_control(uint32_t v)
{
    __asm volatile("msr control, %0\n isb" :: "r"(v) : "memory");
}

void port_user_init(void)
{
    REG32(SCB_CCR) |= CCR_DIV_0_TRP;
    cpu_dsb();
}

/* End the running user task: a fresh frame at the top of its own stack (its sp may be garbage) that would resume
 * in port_dead_stub; the switch the kernel requested runs before any thread code does. */
static void end_current(struct k_task *t, uint8_t why, uint32_t pc, uint32_t info)
{
    k_task_end(t, why, pc, info);
    uint32_t *sp = (uint32_t *)((uintptr_t)(t->stack_base + t->stack_words) & ~7u) - 8;
    for (int i = 0; i < 8; i++)
        sp[i] = 0;
    sp[6] = (uint32_t)(uintptr_t)port_dead_stub & ~1u;
    sp[7] = XPSR_THUMB;
    __asm volatile("msr psp, %0" :: "r"(sp) : "memory");
    t->in_sys = 0;
}

void port_svc(uint32_t *f, unsigned imm)
{
    struct k_task *t = k_current();
    uint32_t ctrl = get_control();
    int user = t && (t->flags & K_TASK_USER);
    /* the stack pointer (the frame just stacked) so low that the call has no room above the canary: the task has overrun its
       stack; past the stack's end, a word left out to align the frame counted too (M-121): it isn't its stack, and the call
       would run privileged on whatever lies there (M-113). Checked at each
       call: a task that only yields when no other is ready never reaches k_switch()'s canary check */
    uint32_t *sp = f + 8 + (f[7] / XPSR_PADDED & 1u);           /* the task's, before the frame */
    if (user && (f < t->stack_base + K_CALL_WORDS || sp > t->stack_base + t->stack_words)) {
        end_current(t, K_DEATH_STACK, 0, 0);
        set_control(ctrl | 1u);
        return;
    }
    if (user && imm == 0u && !t->in_sys && (ctrl & 1u)) {
        t->usr_pc = f[6];
        t->usr_psr = f[7];
        t->usr_sp = (uintptr_t)sp;
        t->in_sys = 1;
        f[6] = (uint32_t)(uintptr_t)port_sys_tramp & ~1u;
        f[7] = (f[7] & ~XPSR_IT_MASK) | XPSR_THUMB;
        set_control(ctrl & ~1u);
        return;
    }
    if (user && imm == 1u && t->in_sys && !(ctrl & 1u)) {
        f[6] = t->usr_pc;
        f[7] = (f[7] & XPSR_PADDED) | (t->usr_psr & ~XPSR_PADDED);    /* a call in an IT block: the rest of it goes on as begun */
        t->in_sys = 0;
        set_control(ctrl | 1u);
        return;
    }
    if (user) {
        end_current(t, K_DEATH_SYSCALL, f[6], imm);
        set_control(ctrl | 1u);
        return;
    }
    __builtin_trap();                           /* a kernel task used SVC: a bug, the fault handler decides */
}

void PendSV_Handler(void);
void port_switch_own(void);                     /* (labels in switch.S) */

int fault_user_hook(uint32_t *frame, uint32_t exc_return)
{
    struct k_task *t = k_current();
    /* a store of the task that faulted only once the switch away from it had begun */
    int late = !(exc_return & 4u) && (frame[7] & 0x1FFu) == 14u &&
               frame[6] - ((uint32_t)(uintptr_t)PendSV_Handler & ~1u) <= ((uint32_t)(uintptr_t)port_switch_own & ~1u) - ((uint32_t)(uintptr_t)PendSV_Handler & ~1u);
    if (!((exc_return & 4u) || late) || !t || !(t->flags & K_TASK_USER) || t->in_sys || !(get_control() & 1u))
        return 0;                               /* the kernel's own fault (also inside a syscall) */
    uint32_t cfsr = REG32(SCB_CFSR_ADDR);
    REG32(SCB_CFSR_ADDR) = cfsr;                /* write 1 to clear */
    uint32_t dfsr = REG32(SCB_DFSR);
    REG32(SCB_DFSR) = dfsr;
    if (dfsr & DFSR_DWTTRAP) {                  /* no fault but a watched store (munix/port_watch.h) */
        for (unsigned n = 1; n < REG32(DWT_CTRL) >> 28; n++)
            if (REG32(DWT_FUNCTION(n)) & DWT_FN_MATCHED)        /* into the system itself: it can't go on with that */
                k_corrupt(K_CORRUPT_REGION, REG32(DWT_COMP(n)));
        cfsr |= PORT_FAULT_WATCH;
    }
    /* a late one can overtake the SVC behind the store: that call must not run for the task that is gone */
    REG32(SCB_SHCSR) &= ~SHCSR_SVCALLPENDED;
    REG32(SCB_HFSR_ADDR) = REG32(SCB_HFSR_ADDR);
    uint32_t pc = 0;
    uintptr_t f = (uintptr_t)frame;             /* the stacked PC, only when the frame lies in its stack */
    if (f >= (uintptr_t)t->stack_base && f + 32u <= (uintptr_t)(t->stack_base + t->stack_words))
        pc = frame[6];
    end_current(t, K_DEATH_FAULT, pc, cfsr);
    return 1;
}

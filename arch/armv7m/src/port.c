/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * ARMv7-M CPU port of the kernel core: critical sections on BASEPRI, context
 * switch on PendSV (switch.S), first-task start. Written from the ARMv7-M
 * Architecture Reference Manual (exception model, B1.5; BASEPRI, B1.4.3).
 *
 * Priorities (5 implemented bits, values in steps of 8; specs architecture.md
 * § 2.4): kernel-unaware ISRs 0x00-0x38, kernel-aware ISRs 0x40-0xB8 (masked by
 * BASEPRI = 0x40 in critical sections), SVCall 0x80, PendSV 0xF8 (lowest).
 * PRIGROUP 0: every implemented bit is a pre-emption bit.
 */
#include "armv7m.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/port_watch.h"

#define PORT_BASEPRI_KERNEL 0x40u
#define PRIO_SVCALL         0x80u
#define PRIO_PENDSV         0xF8u
#define ICSR_PENDSVSET      (1u << 28)
#define XPSR_THUMB          (1u << 24)
#define EXC_RETURN_THREAD_PSP 0xFFFFFFFDu

uint32_t port_crit_enter(void)
{
    uint32_t old = cpu_get_basepri();
    uint32_t v = PORT_BASEPRI_KERNEL;
    __asm volatile("msr basepri_max, %0" :: "r"(v) : "memory");   /* only ever raises */
    return old;
}

/* The ISB makes the lowered mask take effect before the next instruction, so a
 * context switch pended inside the critical section is taken right here: a task
 * that just blocked never runs past its blocking call (ARMv7-M ARM, B5.2.3). */
void port_crit_exit(uint32_t old)
{
    __asm volatile("msr basepri, %0\n isb" :: "r"(old) : "memory");
}

void port_switch_request(void)
{
    REG32(SCB_ICSR) = ICSR_PENDSVSET;
    cpu_dsb();
    cpu_isb();
}

static void task_return(void)
{
    k_exit();                                   /* a task function returned */
}

void port_task_init(struct k_task *t, void (*entry)(void *), void *arg)
{
    uint32_t *sp = (uint32_t *)((uintptr_t)(t->stack_base + t->stack_words) & ~7u);
    /* hardware frame, popped on exception return */
    *--sp = XPSR_THUMB;                         /* xPSR */
    *--sp = (uint32_t)(uintptr_t)entry & ~1u;   /* PC (halfword address) */
    *--sp = t->flags & K_TASK_USER ? 0u : (uint32_t)(uintptr_t)task_return;     /* LR. 0: an app that returns faults, by itself */
    *--sp = 0;                                  /* R12 */
    *--sp = 0;                                  /* R3 */
    *--sp = 0;                                  /* R2 */
    *--sp = 0;                                  /* R1 */
    *--sp = (uint32_t)(uintptr_t)arg;           /* R0 */
    /* software frame: R4-R11, restored by switch.S */
    for (int i = 0; i < 8; i++)
        *--sp = 0;
    t->sp = sp;
    cpu_dsb();                                   /* the task's code may have been put into RAM just now: written, then */
    cpu_isb();                                   /* fetched anew (DDI 0403E A3.7.3) */
}

void port_task_regs(struct k_task *t, const uint32_t *r)
{
    for (unsigned i = 0; i < 3u; i++) t->sp[5u + i] = r[i];     /* R4-R11, R4 lowest */
}

void port_start(struct k_task *first)
{
    (void)first;                                /* k_switch() picks it again */
    /* PRIGROUP 0, keep the rest of AIRCR */
    uint32_t aircr = REG32(SCB_AIRCR) & ~(0xFFFFu << 16) & ~AIRCR_PRIGROUP_MASK;
    REG32(SCB_AIRCR) = AIRCR_VECTKEY | aircr;
    REG32(SCB_SHPR2) = (REG32(SCB_SHPR2) & 0x00FFFFFFu) | (PRIO_SVCALL << 24);
    REG32(SCB_SHPR3) = (REG32(SCB_SHPR3) & 0x0000FFFFu) | (PRIO_PENDSV << 16) | (PRIO_PENDSV << 24);
    __asm volatile("msr psp, %0" :: "r"(0u));
    port_crit_exit(0);
    port_switch_request();                      /* first PendSV: nothing to save */
    __asm volatile("cpsie i" ::: "memory");     /* the entry code left PRIMASK set */
    for (;;)
        __asm volatile("wfi");                  /* not reached: PendSV switches away */
}

void port_idle_wait(void)
{
    __asm volatile("dsb\n wfi" ::: "memory");
}

int port_watch_stores(unsigned n, uint32_t base, unsigned bits)
{
    REG32(SCB_DEMCR) = REG32(SCB_DEMCR) | DEMCR_TRCENA;
    cpu_dsb();
    if (!(REG32(SCB_DEMCR) & DEMCR_TRCENA) || n >= REG32(DWT_CTRL) >> 28)
        return -1;                              /* without the unit the bit doesn't stick (its registers may fault) */
    REG32(DWT_FUNCTION(n)) = DWT_FN_OFF;
    REG32(DWT_MASK(n)) = bits;
    if (REG32(DWT_MASK(n)) != bits)
        return -1;
    REG32(DWT_COMP(n)) = base;
    REG8(SCB_SHPR3) = 0;                        /* DebugMonitor: also inside critical sections and interrupts */
    REG32(DWT_FUNCTION(n)) = DWT_FN_WRITE;
    REG32(SCB_DEMCR) = (REG32(SCB_DEMCR) & ~DEMCR_MON_PEND) | DEMCR_MON_EN;
    cpu_dsb();
    cpu_isb();
    return 0;
}

/* used by switch.S */
const uint32_t port_basepri_kernel = PORT_BASEPRI_KERNEL;
const uint32_t port_exc_return = EXC_RETURN_THREAD_PSP;

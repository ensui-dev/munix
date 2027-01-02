/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * RKNanoD time and watchdog for the kernel port (specs architecture.md § 2.6,
 * platform.md § TIMER / WDT; RKNanoD TRM V1.0 ch3.7, ch18, ch20).
 *
 *  - TIMER ch1: global monotonic clock. Free-running 64-bit down-counter on the
 *    24 MHz crystal, loaded with all ones; time = ~counter.
 *  - TIMER ch0: the single deadline (IRQ 19). Loaded with the distance to the
 *    deadline and stopped again in its interrupt handler, so it works whether
 *    the mode bit means one-shot or periodic (the TRM contradicts itself).
 *  - WDT: interrupt-first mode; kicked only by the idle task (k_wd_all_ok()).
 *    It counts pclk_logic, so the period is in pclk cycles.
 */
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/timer.h"
#include "rknanod/wdt.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"

#define CH0 TIMER_CH(0)
#define CH1 TIMER_CH(1)
#define IRQ_TIMER0 19u
#define PRIO_TIMER 0x80u                         /* kernel-aware band */

void rk_kport_time_init(void)
{
    cru_gate(CLK_PCLK_TIMER, 0);
    cru_gate(CLK_TIMER0, 0);
    cru_gate(CLK_TIMER1, 0);
    cru_reset(RST_TIMER0, 0);
    cru_reset(RST_TIMER1, 0);
    /* both channels from the 24 MHz crystal, divider 1 (TRM CRU_CLKSEL2_CON:
     * timer0 bit 7 + bits 4:0, timer1 bit 15 + bits 12:8) */
    CRU_REG(CRU_CLKSEL_CON(2)) = RK_MASKED(0x9F9Fu, 0u);
    cpu_dsb();
    REG32(CH1 + TIMER_CTRL) = 0;
    REG32(CH1 + TIMER_LOAD0) = 0xFFFFFFFFu;
    REG32(CH1 + TIMER_LOAD1) = 0xFFFFFFFFu;
    REG32(CH1 + TIMER_CTRL) = TIMER_CTRL_EN;     /* free-running, interrupt masked */
    REG32(CH0 + TIMER_CTRL) = 0;
    REG32(CH0 + TIMER_INTSTATUS) = 1u;
    REG8(NVIC_IPR_BYTE(IRQ_TIMER0)) = PRIO_TIMER;
    REG32(NVIC_ICPR(IRQ_TIMER0 / 32u)) = 1u << (IRQ_TIMER0 % 32u);
    REG32(NVIC_ISER(IRQ_TIMER0 / 32u)) = 1u << (IRQ_TIMER0 % 32u);
}

/* The counter runs on its own clock: accept a reading only when the high word
 * is stable and two low-word reads are close together. */
k_time_t port_now(void)
{
    for (int i = 0; i < 8; i++) {
        uint32_t h1 = REG32(CH1 + TIMER_CUR1);
        uint32_t l1 = REG32(CH1 + TIMER_CUR0);
        uint32_t l2 = REG32(CH1 + TIMER_CUR0);
        uint32_t h2 = REG32(CH1 + TIMER_CUR1);
        if (h1 == h2 && l1 - l2 < 4096u)         /* down-counter: l1 >= l2 */
            return ~(((k_time_t)h2 << 32) | l2);
    }
    return ~(((k_time_t)REG32(CH1 + TIMER_CUR1) << 32) | REG32(CH1 + TIMER_CUR0));
}

void port_deadline(k_time_t when, k_time_t now)
{
    REG32(CH0 + TIMER_CTRL) = 0;
    REG32(CH0 + TIMER_INTSTATUS) = 1u;
    if (when == K_TIME_NEVER)
        return;
    k_time_t d = when > now ? when - now : 1u;
    REG32(CH0 + TIMER_LOAD0) = (uint32_t)d;
    REG32(CH0 + TIMER_LOAD1) = (uint32_t)(d >> 32);
    REG32(CH0 + TIMER_CTRL) = TIMER_CTRL_EN | TIMER_CTRL_INT_UNMASK;
}

void rk_irq19_handler(void)
{
    REG32(CH0 + TIMER_CTRL) = 0;                 /* one deadline at a time */
    REG32(CH0 + TIMER_INTSTATUS) = 1u;
    k_timer_isr();                               /* runs due timers, sets the next deadline */
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
}

/* ---- watchdog ------------------------------------------------------------- */

void rk_kport_wd_start(unsigned torr)
{
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    REG32(RK_WDT_BASE + WDT_TORR) = torr & 15u;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    (void)REG32(RK_WDT_BASE + WDT_EOI);          /* a warning from before a restart: SYSRESETREQ leaves the watchdog as it was (T39) */
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(7u) | WDT_CR_RMOD_IRQ | WDT_CR_EN;
}

static void (*volatile wd_back)(void);
void rk_kport_wd_warned(void (*back)(void)) { wd_back = back; }

void port_wd_kick(void)
{
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    void (*back)(void) = wd_back;
    if (!back) return;
    wd_back = 0;
    (void)REG32(RK_WDT_BASE + WDT_EOI);          /* the warning is taken back: a read clears it */
    cpu_dsb();
    back();
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Time base: TIMER channel 1, 24 MHz crystal, free-running down-counter loaded
 * with all ones. Independent of the (unknown) core clock at handoff, which is
 * why the spec asks for it instead of SysTick (test_images.md § Common design).
 * Register facts: TRM ch18; gate/reset ids: specs platform.md.
 */
#include "t0.h"

#define CH1 TIMER_CH(1)

void tb_init(void)
{
    cru_gate(CLK_PCLK_TIMER, 0);
    cru_gate(CLK_TIMER1, 0);
    cru_reset(RST_TIMER1, 0);
    /* timer1: source 24 MHz (bit 15 = 0), divider 0 (bits 12:8) */
    CRU_REG(CRU_CLKSEL_CON(2)) = RK_MASKED(0x9F00u, 0u);
    cpu_dsb();
    REG32(CH1 + TIMER_CTRL) = 0;                /* disable before reprogramming */
    REG32(CH1 + TIMER_LOAD0) = 0xFFFFFFFFu;
    REG32(CH1 + TIMER_LOAD1) = 0xFFFFFFFFu;
    REG32(CH1 + TIMER_CTRL) = 0;                /* free-running, interrupt masked */
    REG32(CH1 + TIMER_CTRL) = TIMER_CTRL_EN;
}

/* The counter runs on its own clock, asynchronous to the bus: accept a read
 * only when two consecutive reads are close together. */
uint32_t tb_now(void)
{
    for (int i = 0; i < 8; i++) {
        uint32_t a = REG32(CH1 + TIMER_CUR0);
        uint32_t b = REG32(CH1 + TIMER_CUR0);
        if (a - b < 4096u)                      /* down-counter: a >= b */
            return ~b;
    }
    return ~REG32(CH1 + TIMER_CUR0);
}

void tb_delay_us(uint32_t us)
{
    uint32_t t0 = tb_now();
    uint32_t n = us * TICKS_PER_US;
    while (tb_now() - t0 < n)
        ;
}

static uint32_t up_last, up_acc_ms, up_rem;

uint32_t tb_uptime_ms(void)
{
    uint32_t now = tb_now();
    uint32_t d = now - up_last + up_rem;
    up_last = now;
    up_acc_ms += d / TICKS_PER_MS;
    up_rem = d % TICKS_PER_MS;
    return up_acc_ms;
}

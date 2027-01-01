/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * SAR-ADC, single-sample mode (RKNanoD TRM V1.0 ch17.3-17.4; MUNIX specs
 * platform.md § SAR-ADC). CTRL: channel 2:0, power-up 3, start 4 (cleared by
 * the hardware once the conversion has started), IRQ enable 5, end-of-
 * conversion flag 6 (write 0 to clear). The interrupt enable is set, as in
 * the stock use. By default the NVIC line (20) stays disabled and the flag is
 * polled; after rk_adc_sleep_waits(1) a task's read sleeps through the
 * conversion (k_park) and the end-of-conversion interrupt wakes it.
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/saradc.h"
#include "munix/port.h"
#include "munix/kernel.h"
#include "munix/rk_adc.h"

#define ADC(off) REG32(RK_SARADC_BASE + (off))
#define TICKS_PER_US 24u                         /* port_now(): 24 MHz */
#define ADC_IRQ 20u
#define PRIO_ADC 0xC0u                           /* (the stock value) below the DMA's 0xA0, above the timers' 0xF8 */

static uint32_t s_flag_misses;

void rk_adc_init(void)
{
    cru_gate(CLK_PCLK_SARADC, 0);
    cru_gate(CLK_SARADC, 0);
    cru_reset(RST_SARADC, 1);                    /* also for one that stopped answering */
    for (k_time_t t0 = port_now(); port_now() - t0 < 2u * TICKS_PER_US;) { }
    cru_reset(RST_SARADC, 0);
    /* CRU_CLKSEL6_CON bits 7:0 saradc_div_con: clk = 24 MHz / (div + 1) */
    CRU_REG(CRU_CLKSEL_CON(6)) = RK_MASKED(0x00FFu, 23u);
    ADC(SARADC_CTRL) = SARADC_CTRL_POWER | SARADC_CTRL_INT_EN;
    cpu_dsb();
}

/* design review I3: a conversion takes about 13 us at the 1 MHz ADC clock. Polled, the input service spun through
 * one or two of them every 10 ms tick, ~15 % of core A's busy time while music played. With sleep_waits the reading
 * task parks instead: the interrupt takes the code and clears the flag (a level interrupt), and wakes the task. */
static volatile uint8_t sleep_waits, irq_done;
static volatile uint16_t irq_code;
static struct k_task *volatile waiter;

void rk_irq20_handler(void)
{
    uint32_t c = ADC(SARADC_CTRL);
    if (!(c & SARADC_CTRL_INT_ST))
        return;
    irq_code = (uint16_t)(ADC(SARADC_DATA) & RK_ADC_MAX);
    ADC(SARADC_CTRL) = c & ~(SARADC_CTRL_INT_ST | SARADC_CTRL_START);   /* clear the flag */
    irq_done = 1;
    struct k_task *t = waiter;
    if (t)
        k_unpark(t);
    cpu_dsb();                                   /* (r2p0, erratum 838469: no store on its way at the return) */
}

void rk_adc_sleep_waits(int on)
{
    uint32_t c = port_crit_enter();
    sleep_waits = on ? 1u : 0u;
    if (on) {
        REG8(NVIC_IPR_BYTE(ADC_IRQ)) = PRIO_ADC;
        REG32(NVIC_ICPR(0)) = 1u << ADC_IRQ;
        REG32(NVIC_ISER(0)) = 1u << ADC_IRQ;
    } else {
        REG32(NVIC_ICER(0)) = 1u << ADC_IRQ;
    }
    port_crit_exit(c);
}

static int read_parked(uint32_t ctrl)
{
    irq_done = 0;
    waiter = k_self();
    ADC(SARADC_CTRL) = ctrl;                     /* select, clear the flag */
    ADC(SARADC_CTRL) = ctrl | SARADC_CTRL_START;
    /* a wake from an earlier read may be kept (k_park): it returns at once and the loop parks again. Each park is
       1 ms, 75 conversions' worth, so a lost interrupt costs up to 4 ms */
    for (int i = 0; i < 4 && !irq_done; i++)
        (void)k_park(K_TICKS_PER_MS);
    waiter = 0;
    if (irq_done)
        return irq_code;
    if (!(ADC(SARADC_STAS) & 1u)) {              /* idle but no flag (no interrupt): the code, as the polled read */
        s_flag_misses++;
        return (int)(ADC(SARADC_DATA) & RK_ADC_MAX);
    }
    return RK_ADC_TIMEOUT;
}

int rk_adc_read(unsigned ch)
{
    uint32_t ctrl = SARADC_CTRL_CH(ch) | SARADC_CTRL_POWER | SARADC_CTRL_INT_EN;
    if (sleep_waits && k_self())
        return read_parked(ctrl);
    ADC(SARADC_CTRL) = ctrl;                     /* select, clear the flag */
    ADC(SARADC_CTRL) = ctrl | SARADC_CTRL_START;
    k_time_t t0 = port_now();
    for (;;) {
        if (ADC(SARADC_CTRL) & SARADC_CTRL_INT_ST)
            break;
        k_time_t dt = port_now() - t0;
        if (dt > 40u * TICKS_PER_US && !(ADC(SARADC_STAS) & 1u)) {
            s_flag_misses++;                     /* idle but no flag */
            break;
        }
        if (dt > 200u * TICKS_PER_US)
            return RK_ADC_TIMEOUT;
    }
    int v = (int)(ADC(SARADC_DATA) & RK_ADC_MAX);
    ADC(SARADC_CTRL) = ctrl;                     /* clear the flag */
    return v;
}

uint32_t rk_adc_flag_misses(void) { return s_flag_misses; }

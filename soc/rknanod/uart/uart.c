/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* UART1 on route A: munix/rk_uart.h. RKNanoD TRM V1.0 UART chapter; CRU_CLKSEL9_CON for the clock. */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/uart.h"
#include "munix/port.h"
#include "munix/kernel.h"
#include "munix/rk_uart.h"

#define U(off) REG32(RK_UART1_BASE + (off))
#define UART_IRQ 25u
#define PRIO_UART 0xC0u                          /* a FIFO holds more than 1 ms at 115200 */
#define CLK_HZ 24000000u
#define TICKS_PER_US 24u                         /* port_now(): 24 MHz */
#define RING 256u                                /* a power of two; 22 ms at 115200 */

static uint8_t ring[RING];
static volatile uint32_t head, last;             /* the interrupt's: bytes put, the time of the last (low word) */
static volatile uint32_t tail;                   /* the task's */
static struct k_task *task;
static uint32_t task_bit;
static struct rk_uart_stats st;
static uint32_t divisor;

void rk_irq25_handler(void)
{
    uint32_t h = head, s;
    (void)U(UART_USR);                           /* clears a "busy detect", which nothing else would */
    while ((s = U(UART_LSR)) & (UART_LSR_DR | UART_LSR_ERRS)) {
        if (s & UART_LSR_ERRS) st.errors++;      /* (the read cleared them) */
        if (!(s & UART_LSR_DR)) continue;
        uint8_t b = (uint8_t)U(UART_RBR);
        st.bytes++;
        if (h - tail == RING) { st.lost++; continue; }
        ring[h++ % RING] = b;
    }
    last = (uint32_t)port_now();
    head = h;
    k_signal(task, task_bit);
}

/* the UART's reset, format and rate */
static void setup(void)
{
    cru_reset(RST_UART1, 1);
    for (k_time_t t0 = port_now(); port_now() - t0 < 2u * TICKS_PER_US;) { }
    cru_reset(RST_UART1, 0);
    U(UART_IER) = 0;
    U(UART_LCR) = 0x83u;
    U(UART_DLL) = divisor & 0xFFu;
    U(UART_DLH) = (divisor >> 8) & 0xFFu;
    U(UART_LCR) = 0x03u;
    U(UART_FCR) = 0x47u;                         /* FIFOs on and empty, the interrupt at 1/4 or after a pause */
}
static void listen(void)
{
    REG8(NVIC_IPR_BYTE(UART_IRQ)) = PRIO_UART;
    REG32(NVIC_ICPR(0)) = 1u << UART_IRQ;
    REG32(NVIC_ISER(0)) = 1u << UART_IRQ;
    U(UART_IER) = 1u;                            /* data available, character timeout */
}

uint32_t rk_uart1_on(uint32_t baud, struct k_task *t, uint32_t bit)
{
    uint32_t div = (CLK_HZ + 8u * baud) / (16u * baud);
    if (!div) div = 1u;
    task = t;
    task_bit = bit;
    head = tail = 0;
    st = (struct rk_uart_stats){ 0 };
    divisor = div;
    CRU_REG(CRU_CLKSEL_CON(9)) = RK_MASKED(0x00FFu, 0x0040u);      /* uart1: the 24 MHz source, / 1 */
    cru_gate(CLK_PCLK_UART1, 0);
    cru_gate(CLK_UART1, 0);
    setup();
    GRF_REG(GRF_IOMUX_CON) = RK_MASKED(1u << 9, 0u);               /* uart1_sel: route A */
    GRF_REG(GRF_IOMUX(2, 2)) = RK_MASKED(0x000Fu, 0x0005u);        /* GPIO2_16 / 17 = uart1a tx / rx */
    listen();
    return CLK_HZ / (16u * div);
}

/* set up afresh, the pins as they are; what it said before is kept for a look */
void rk_uart1_again(void)
{
    REG32(NVIC_ICER(0)) = 1u << UART_IRQ;
    cpu_dsb();
    st.again++;
    st.ier = (uint8_t)U(UART_IER);
    st.iir = (uint8_t)U(UART_IIR);
    st.lsr = (uint8_t)U(UART_LSR);
    st.usr = (uint8_t)U(UART_USR);
    st.waiting = (uint8_t)(head - tail);
    setup();
    listen();
}

void rk_uart1_off(void)
{
    REG32(NVIC_ICER(0)) = 1u << UART_IRQ;
    cpu_dsb();
    GRF_REG(GRF_IOMUX(2, 2)) = RK_MASKED(0x000Fu, 0u);
    cru_gate(CLK_PCLK_UART1, 0);                 /* (off() without an on(): its registers need the clock) */
    U(UART_IER) = 0;
    cpu_dsb();
    cru_gate(CLK_UART1, 1);
    cru_gate(CLK_PCLK_UART1, 1);
    head = tail = 0;
}

int rk_uart1_pending(void) { return head != tail; }

uint32_t rk_uart1_burst(uint8_t *b, uint32_t max, uint32_t gap_us)
{
    uint32_t n = 0, have = head - tail;
    if (!have) return 0;
    /* bytes in the FIFO have not been told yet: the interrupt comes with the 8th or 4 characters after the last, up to
       0.95 ms late at 115200, so the line isn't quiet (found in ap30emu with a slow sender) */
    /* (in this order: an interrupt between the two empties the FIFO, but then `last` is new) */
    if (have < max && ((U(UART_USR) & UART_USR_RFNE) || (uint32_t)port_now() - last < gap_us * TICKS_PER_US)) return 0;
    while (n < have && n < max) { b[n] = ring[(tail + n) % RING]; n++; }
    tail += n;
    return n;
}

int rk_uart1_send(const uint8_t *b, uint32_t n)
{
    for (; n; n--, b++) {
        for (k_time_t t0 = port_now(); !(U(UART_USR) & UART_USR_TFNF);)
            if (port_now() - t0 > 2000u * TICKS_PER_US) return -1;
        U(UART_THR) = *b;
    }
    return 0;
}

const struct rk_uart_stats *rk_uart1_stats(void) { return &st; }

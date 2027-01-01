/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* UART1, route A (GPIO2_16 TX, GPIO2_17 RX), 8N1. One user task. */
#ifndef MUNIX_RK_UART_H
#define MUNIX_RK_UART_H

#include <stdint.h>

struct k_task;
struct rk_uart_stats {
    uint32_t bytes, lost, errors;                /* lost: the ring was full; errors: framing, parity, overrun, break */
    uint8_t again, ier, iir, lsr, usr, waiting;  /* rk_uart1_again(): how often, the registers and the ring just before */
};

/* Clock (24 MHz), reset, rate, the pins to the UART (TX idles high), the receive interrupt: t gets bit when bytes
   came. Returns the rate actually set. */
uint32_t rk_uart1_on(uint32_t baud, struct k_task *t, uint32_t bit);
/* The UART reset and set up as before, the pins untouched: for a line that has gone silent. */
void rk_uart1_again(void);
/* The interrupt and the clocks off, the pins GPIOs again: what they then carry is the caller's (set it before). */
void rk_uart1_off(void);
/* What came, once the line has been quiet for gap_us (or max bytes are there); 0 while nothing or still coming. */
uint32_t rk_uart1_burst(uint8_t *b, uint32_t max, uint32_t gap_us);
int rk_uart1_pending(void);                      /* bytes wait: ask rk_uart1_burst() again soon */
/* n bytes into the transmit FIFO; waits for room, at most about 2 ms a byte. 0, or -1 (the rest is dropped) */
int rk_uart1_send(const uint8_t *b, uint32_t n);
const struct rk_uart_stats *rk_uart1_stats(void);

#endif

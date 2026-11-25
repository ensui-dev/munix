/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Report channel 1: UART1A TX (GPIO2_16), 115200 8N1 exactly as the IDB loader
 * leaves it (clock, divisor and pin mux are not touched): poll USR bit 1
 * (transmit FIFO not full), write THR (specs peripherals.md § 5).
 * Normal output goes through a ring drained from the main loop, so streaming
 * the dump never blocks key polling. Fault paths use the raw blocking writer.
 */
#include "t0.h"

#define UART1 RK_UART1_BASE
#define RING_SIZE 8192u

static char ring[RING_SIZE];
static uint32_t head, tail;
static int enabled;
static unsigned lines;
static uint32_t stall_since;

static int uart_clocked(void)
{
    return !cru_gated(CLK_PCLK_UART1) && !cru_gated(CLK_UART1) && !cru_in_reset(RST_UART1);
}

void con_init(void)
{
    enabled = uart_clocked();
}

int con_enabled(void) { return enabled; }
int con_ring_empty(void) { return head == tail; }
unsigned con_lines(void) { return lines; }
void con_reset_lines(void) { lines = 0; }

void con_poll(void)
{
    if (!enabled) {
        tail = head;
        return;
    }
    while (head != tail) {
        if (!(REG32(UART1 + UART_USR) & UART_USR_TFNF)) {
            /* FIFO full; give up on the console after 500 ms without progress */
            if (stall_since == 0)
                stall_since = tb_now() | 1u;
            else if (tb_now() - stall_since > 500u * TICKS_PER_MS)
                enabled = 0;
            return;
        }
        stall_since = 0;
        REG32(UART1 + UART_THR) = (uint8_t)ring[tail];
        tail = (tail + 1u) & (RING_SIZE - 1u);
    }
}

void con_flush(uint32_t timeout_ms)
{
    uint32_t t0 = tb_now();
    while (enabled && (head != tail || !(REG32(UART1 + UART_USR) & UART_USR_TFE))) {
        con_poll();
        if (tb_now() - t0 > timeout_ms * TICKS_PER_MS)
            break;
    }
}

static void put(char c)
{
    uint32_t next = (head + 1u) & (RING_SIZE - 1u);
    while (next == tail) {          /* ring full: drain (bounded by the stall rule) */
        con_poll();
        if (!enabled)
            return;
    }
    ring[head] = c;
    head = next;
}

static void puts_ring(const char *s)
{
    while (*s)
        put(*s++);
}

static void hex32(char *buf, uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    for (int i = 7; i >= 0; i--) {
        buf[i] = digits[v & 15u];
        v >>= 4;
    }
    buf[8] = 0;
}

void con_line(const char *s)
{
    puts_ring(s);
    put('\n');
    lines++;
}

void con_kv(const char *key, uint32_t val)
{
    char h[9];
    hex32(h, val);
    puts_ring("T0 ");
    puts_ring(key);
    puts_ring("=0x");
    puts_ring(h);
    put('\n');
    lines++;
}

void con_kv_idx(const char *key, unsigned idx, uint32_t val)
{
    char k[40];
    unsigned i = 0;
    while (key[i] && i < sizeof k - 4) {
        k[i] = key[i];
        i++;
    }
    if (idx >= 10)
        k[i++] = (char)('0' + idx / 10u % 10u);
    k[i++] = (char)('0' + idx % 10u);
    k[i] = 0;
    con_kv(k, val);
}

void con_kv_str(const char *key, const char *val)
{
    puts_ring("T0 ");
    puts_ring(key);
    put('=');
    puts_ring(val);
    put('\n');
    lines++;
}

/* ---- raw writer: no globals, bounded waits; safe in fault handlers -------- */
static void raw_putc(char c)
{
    uint32_t t0 = tb_now();
    while (!(REG32(UART1 + UART_USR) & UART_USR_TFNF))
        if (tb_now() - t0 > TICKS_PER_MS)
            return;
    REG32(UART1 + UART_THR) = (uint8_t)c;
}

void uart_raw_puts(const char *s)
{
    if (!uart_clocked())
        return;
    while (*s)
        raw_putc(*s++);
}

void uart_raw_hex(const char *key, uint32_t val)
{
    char h[9];
    hex32(h, val);
    uart_raw_puts("T0 ");
    uart_raw_puts(key);
    uart_raw_puts("=0x");
    uart_raw_puts(h);
    uart_raw_puts("\n");
}

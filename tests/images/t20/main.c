/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T20: the Bluetooth module, listen only (specs peripherals.md § 3; asked for ap30emu's module model). The JieLi
 * module is powered as the stock firmware does it (§ 3.1): GPIO2_7 / 16 / 17 low for 100 ms, then UART1A (route A,
 * GPIO2_16 TX idle high, GPIO2_17 RX) at the rate, then GPIO2_7 high. For 10 s every received byte is recorded with
 * its time since GPIO2_7 rose; then the module is powered off (all three pins low) for 1 s, and the next rate:
 * 115200, 9600, 57600, then the nearest to 921600 the 24 MHz UART clock allows (750000; the screen shows the rates
 * actually set). NOTHING IS EVER SENT TO THE MODULE (no byte is written to UART1's THR). About 45 s in all.
 * Then the results, one page per rate: the byte count, framing / overrun errors, and the bytes as hex rows (16 per
 * row) with each row's first-byte time in ms, plus the printable ones as text. LEFT / RIGHT: the page; UP / DOWN:
 * scroll. 48 MHz; the UART's 24 MHz source as the loader leaves it. While a rate is being listened to the screen
 * does not change (the capture polls the UART with the CPU to itself).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "rknanod/uart.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_DRAW  2u
#define UART1(off) REG32(RK_UART1_BASE + (off))

#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_hex2(struct line *l, uint32_t v) { const char *h = "0123456789ABCDEF"; char b[3] = { h[(v >> 4) & 15], h[v & 15], 0 }; l_str(l, b); }

#define NRATE 4
#define MAXB 1536
static const uint32_t want[NRATE] = { 115200, 9600, 57600, 921600 };
static uint32_t got_rate[NRATE], div_used[NRATE], nbytes[NRATE], errs[NRATE], first_ms[NRATE];
static uint8_t bytes[NRATE][MAXB];
static uint32_t when_ms[NRATE][MAXB];
static volatile int phase = -1, done, page, scroll;
static struct k_task t_test, t_ui;
static uint32_t uart_clk;

/* the three module pins as GPIO outputs, low: the module off, nothing driven into it (§ 3.1 step 1, stock rule) */
static void pins_low(void)
{
    gpio_set_output(BOARD_PIN_BT_POWER, 0);
    GRF_REG(GRF_IOMUX(2, 2)) = RK_MASKED(0x000Fu, 0u);           /* GPIO2_C0 / C1 (GPIO2_16 / 17) = GPIO */
    gpio_set_output(BOARD_PIN_CONSOLE_TX, 0);
    gpio_set_output(BOARD_PIN_BT_UART_RX, 0);
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    /* the UART runs from 24 MHz as the loader leaves it (peripherals.md § 3: divisor 13 for 115200 = 115384 baud) */
    uart_clk = 24000000u;
    for (int r = 0; r < NRATE; r++) {
        phase = r;
        pins_low();
        k_signal(&t_ui, BIT_DRAW);               /* the screen first: while listening, this task keeps the CPU */
        k_sleep(100u * MS);
        uint32_t div = (uart_clk + 8u * want[r]) / (16u * want[r]);
        if (!div) div = 1u;
        div_used[r] = div;
        got_rate[r] = uart_clk / (16u * div);
        UART1(UART_IER) = 0;                     /* polled: no interrupt */
        UART1(UART_LCR) = 0x83u;
        UART1(UART_DLL) = div & 0xFFu;
        UART1(UART_DLH) = (div >> 8) & 0xFFu;
        UART1(UART_LCR) = 0x03u;                 /* 8N1 */
        UART1(UART_FCR) = 0x07u;                 /* FIFOs on and cleared */
        GRF_REG(GRF_IOMUX_CON) = RK_MASKED(1u << 9, 0u);           /* uart1_sel = route A */
        GRF_REG(GRF_IOMUX(2, 2)) = RK_MASKED(0x000Fu, 0x0005u);    /* GPIO2_16 = uart1a_tx (idle high), 17 = rx */
        while (UART1(UART_LSR) & UART_LSR_DR)    /* nothing left from before */
            (void)UART1(UART_RBR);
        k_time_t t0 = port_now();
        gpio_set_output(BOARD_PIN_BT_POWER, 1);  /* the module on: from here, listen only */
        k_time_t end = t0 + 10000u * MS;
        while (port_now() < end) {
            uint32_t lsr = UART1(UART_LSR);
            if (lsr & UART_LSR_ERRS)
                errs[r]++;
            if (lsr & UART_LSR_DR) {
                uint32_t b = UART1(UART_RBR) & 0xFFu;
                uint32_t ms = (uint32_t)((port_now() - t0) / MS);
                if (!nbytes[r]) first_ms[r] = ms;
                if (nbytes[r] < MAXB) {
                    bytes[r][nbytes[r]] = (uint8_t)b;
                    when_ms[r][nbytes[r]] = ms;
                }
                nbytes[r]++;
            }
        }
        pins_low();
        k_sleep(1000u * MS);
    }
    phase = NRATE;
    done = 1;
    k_signal(&t_ui, BIT_DRAW);
    for (;;) k_sleep(1000u * MS);
}

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}

static void draw(void)
{
    struct line l;
    row_y = 6;
    if (!done) {
        l_init(&l); l_str(&l, "T20 BLUETOOTH, LISTEN ONLY"); row(&l, YELLOW);
        l_init(&l); l_str(&l, "NOTHING IS SENT TO THE MODULE"); row(&l, GREY);
        row_y += 6;
        for (int r = 0; r < NRATE; r++) {
            l_init(&l); l_str(&l, r == phase ? "> " : "  "); l_dec(&l, want[r], 6); l_str(&l, "  ");
            if (r < phase) { l_dec(&l, nbytes[r], 0); l_str(&l, " BYTES"); }
            else if (r == phase) l_str(&l, "LISTENING 10 S");
            row(&l, r == phase ? CYAN : WHITE);
        }
        return;
    }
    int r = page;
    l_init(&l); l_str(&l, "T20 RATE "); l_dec(&l, (uint32_t)r + 1u, 0); l_str(&l, "/4  WANT "); l_dec(&l, want[r], 0);
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "SET "); l_dec(&l, got_rate[r], 0); l_str(&l, " (DIV "); l_dec(&l, div_used[r], 0);
    l_str(&l, ", CLK "); l_dec(&l, uart_clk, 0); l_str(&l, ")"); row(&l, GREY);
    l_init(&l); l_str(&l, "BYTES "); l_dec(&l, nbytes[r], 0); l_str(&l, "  ERR "); l_dec(&l, errs[r], 0);
    if (nbytes[r]) { l_str(&l, "  FIRST "); l_dec(&l, first_ms[r], 0); l_str(&l, " MS"); }
    row(&l, nbytes[r] ? GREEN : RED);
    row_y += 4;
    uint32_t n = nbytes[r] < MAXB ? nbytes[r] : MAXB;
    for (int k = 0; k < 20; k++) {
        uint32_t i0 = (uint32_t)(scroll + k) * 8u;
        if (i0 >= n) break;
        l_init(&l); l_dec(&l, when_ms[r][i0], 5); l_str(&l, " ");
        for (uint32_t i = i0; i < i0 + 8u && i < n; i++) { l_hex2(&l, bytes[r][i]); l_str(&l, " "); }
        l_str(&l, " ");
        for (uint32_t i = i0; i < i0 + 8u && i < n; i++) {
            char ch[2] = { bytes[r][i] >= 32 && bytes[r][i] < 127 ? (char)bytes[r][i] : '.', 0 };
            l_str(&l, ch);
        }
        row(&l, WHITE);
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (int shown = 0;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT | BIT_DRAW, 500u * MS, &got);
        if (done && !shown) { shown = 1; panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK); }
        struct input_event e;
        while (input_get(&e)) {
            if (!done || e.type != INPUT_PRESS) continue;
            if (e.key == KEY_RIGHT) { page = (page + 1) % NRATE; scroll = 0; }
            if (e.key == KEY_LEFT) { page = (page + NRATE - 1) % NRATE; scroll = 0; }
            if (e.key == KEY_DOWN) scroll++;
            if (e.key == KEY_UP && scroll) scroll--;
            panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        }
        draw();
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 12 };  /* above the UI: it polls */
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);   /* the module off until the test powers it */
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &test_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    (void)ipsr;
    cpu_system_reset();
}

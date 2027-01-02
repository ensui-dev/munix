/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T43: the I2C controller's times (docs/t43.md). By itself, see docs/autorun.md.
 *   1  START, the bytes, STOP, each on its own: sending 1 to 6 bytes, and the three ways to read, at 400 and 100 kHz
 *   2  a timer channel started with a count of 0, 1 and 2400
 * The DAC answers, its output and the amplifier off. The one register written gets the value it had. It writes its log to
 * the internal flash, and nothing else.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/timer.h"
#include "munix/autorun.h"
#include "munix/cs43198.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_i2c.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR 0x33u
#define N 32u
#define I2C(off) REG32(RK_I2C1_BASE + (off))     /* the controller itself: the driver times nothing */
#define CON 0x00u
#define CLKDIV 0x04u
#define MRXADDR 0x08u
#define MRXRADDR 0x0Cu
#define MTXCNT 0x10u
#define MRXCNT 0x14u
#define IPD 0x1Cu
#define FCNT 0x20u
#define TXDATA 0x100u
#define RXDATA 0x200u
enum { CON_EN = 1, CON_START = 8, CON_STOP = 16, CON_LASTNAK = 32, CON_ACT2NAK = 64 };
enum { IPD_MBTF = 4, IPD_MBRF = 8, IPD_START = 16, IPD_STOP = 32, IPD_NAK = 64, IPD_ALL = 127 };
enum { TX, TRX, RX };

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

static struct cs43198 dac = { DAC_BUS, DAC_ADDR, RK_I2C_READ_TRX, 0, 0 };
static unsigned failed;
static uint8_t volume;                           /* the written register's own value */
struct times { uint16_t start[N], data[N], stop[N]; uint32_t ipd, fcnt, got, late, naks; };
static struct times tm;

/* ticks until one of the bits stands, 4 ms at most */
static uint32_t until(uint32_t bits, uint32_t t0, uint32_t *ipd)
{
    for (;;) {
        uint32_t v = I2C(IPD), t = (uint32_t)port_now() - t0;
        if (v & bits) { *ipd = v; return t; }
        if (t > 4u * MS) { *ipd = 0; tm.late++; return 65535u; }
    }
}
static void put(uint16_t *a, unsigned k, uint32_t t)
{
    if (t > 65535u) t = 65535u;
    while (k && a[k - 1u] > t) { a[k] = a[k - 1u]; k--; }
    a[k] = (uint16_t)t;
}
/* one transfer: n bytes in all for TX (the address counts), n bytes of data for a read, vld = register bytes of a TRX */
static void once(unsigned k, int mode, unsigned n, int vld)
{
    const uint8_t f[6] = { DAC_ADDR << 1, 0x09u, 0x00u, 0x02u, 0x00u, volume };   /* PCM_VOL_A = 0x090002, one byte at a time */
    uint32_t con = CON_EN | (uint32_t)mode << 1 | CON_ACT2NAK | (mode == TX ? 0u : (uint32_t)CON_LASTNAK), v, t;
    uint32_t c = port_crit_enter();
    I2C(IPD) = IPD_ALL;
    t = (uint32_t)port_now();
    I2C(CON) = con | CON_START;
    put(tm.start, k, until(IPD_START, t, &v));
    I2C(IPD) = IPD_START;
    I2C(CON) = con;
    if (mode == TX) {
        I2C(TXDATA) = f[0] | (uint32_t)f[1] << 8 | (uint32_t)f[2] << 16 | (uint32_t)f[3] << 24;
        I2C(TXDATA + 4u) = f[4] | (uint32_t)f[5] << 8;
    } else {
        I2C(MRXADDR) = (uint32_t)DAC_ADDR << 1 | (mode == RX) | 1u << 24;
        I2C(MRXRADDR) = vld ? 0x09u | 1u << 24 : 0u;
    }
    t = (uint32_t)port_now();
    I2C(mode == TX ? MTXCNT : MRXCNT) = n;
    put(tm.data, k, until((mode == TX ? IPD_MBTF : IPD_MBRF) | IPD_NAK, t, &v));
    tm.ipd = v;
    tm.naks += (v & IPD_NAK) != 0;
    tm.fcnt = I2C(FCNT);
    if (mode != TX) tm.got = I2C(RXDATA);
    I2C(IPD) = IPD_ALL;
    t = (uint32_t)port_now();
    I2C(CON) = con | CON_STOP;
    put(tm.stop, k, until(IPD_STOP, t, &v));
    I2C(IPD) = IPD_ALL;
    I2C(CON) = 0;
    port_crit_exit(c);
}
static uint32_t ns10(uint32_t t) { return t == 65535u ? 99999u : (t * 100u + 12u) / 24u; }   /* hundredths of a us */
static void row(const char *name, int mode, unsigned n, int vld, int same)
{
    for (uint32_t *p = &tm.ipd; p <= &tm.naks; p++) *p = 0;
    for (unsigned k = 0; k < N; k++) {
        if (mode != TX) {                        /* the register's address first */
            static const uint8_t a[4] = { 0x09u, 0x00u, 0x02u, 0x00u };
            (void)rk_i2c_write(DAC_BUS, DAC_ADDR, a, 4);
        }
        once(k, mode, n, vld);
    }
    tl_line(name);
    tl_num(ns10(tm.start[N / 2u]), 6); tl_num(ns10(tm.data[N / 2u]), 7); tl_num(ns10(tm.stop[N / 2u]), 6);
    tl_num(ns10(tm.data[N - 1u]), 7);
    tl_end();
    if (mode != TX || tm.late || tm.naks) {
        tl_line("   GOT "); tl_hex(tm.got, 4); tl_str(" COUNT "); tl_dec(tm.fcnt);
        if (tm.naks) { tl_str(" NAK "); tl_dec(tm.naks); }
        if (tm.late) { tl_str(" LATE "); tl_dec(tm.late); }
        tl_end();
    }
    if (same && (tm.late || tm.naks || (mode != TX && (uint8_t)tm.got != volume))) failed++;
    k_sleep(1u * MS);
}
static void timer_row(uint32_t load, uint32_t user)
{
    const uintptr_t ch = TIMER_CH(0);            /* the kernel's alarm, borrowed with the interrupts off */
    uint32_t c = port_crit_enter(), rung = 0xFFFFFFFFu;
    REG32(ch + TIMER_CTRL) = 0;
    REG32(ch + TIMER_INTSTATUS) = 1u;
    REG32(ch + TIMER_LOAD0) = load;
    REG32(ch + TIMER_LOAD1) = 0;
    cpu_dsb();
    uint32_t t0 = (uint32_t)port_now(), t;
    REG32(ch + TIMER_CTRL) = TIMER_CTRL_EN | user;
    while ((t = (uint32_t)port_now() - t0) < 1u * MS)
        if (rung == 0xFFFFFFFFu && (REG32(ch + TIMER_INTSTATUS) & 1u)) rung = t;
    uint32_t cur = REG32(ch + TIMER_CUR0), st = REG32(ch + TIMER_INTSTATUS);
    REG32(ch + TIMER_CTRL) = 0;                  /* back to the kernel: it rings once at once, and the kernel sets the next */
    REG32(ch + TIMER_INTSTATUS) = 1u;
    REG32(ch + TIMER_LOAD0) = 2400u;
    cpu_dsb();
    REG32(ch + TIMER_CTRL) = TIMER_CTRL_EN | TIMER_CTRL_INT_UNMASK;
    port_crit_exit(c);
    tl_line(user ? "USER " : "FREE "); tl_num(load, 4);
    if (rung == 0xFFFFFFFFu) tl_str("  NEVER"); else { tl_str("  AT "); tl_dec(ns10(rung)); }
    tl_str(" ST "); tl_hex(st, 1); tl_str(" CUR "); tl_hex(cur, 8);
    tl_end();
    k_sleep(2u * MS);
}
static int dac_on(void)
{
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 0);
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    k_sleep(5u * MS);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    k_sleep(50u * MS);
    (void)rk_i2c_init(DAC_BUS, DAC_ROUTE, 400000u);
    struct cs43198_id id;
    for (int i = 0; i < 5; i++) {
        if (cs43198_identify(&dac, &id) == 1) return cs43198_read(&dac, CS43198_PCM_VOL_A, &volume) == 0;
        k_sleep(20u * MS);
    }
    return 0;
}

static struct k_task t_test;
static uint32_t s_test[768] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("I2C TIMES");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    k_sleep(3000u * MS);                         /* (no automated image is done in less than 4 s: docs/autorun.md) */
    autorun_step(1);
    int on = dac_on();
    if (!on) tl_note("THE DAC DOESN'T ANSWER");
    for (unsigned s = 0; on && s < 2u; s++) {
        autorun_step(2u + s);
        uint32_t hz = rk_i2c_init(DAC_BUS, DAC_ROUTE, s ? 100000u : 400000u);
        tl_line("SCL "); tl_dec(hz); tl_str(" HZ, DIVIDER "); tl_hex(I2C(CLKDIV), 8); tl_end();
        tl_note("US X 100   START  BYTES  STOP   MOST");
        row("SEND 1  ", TX, 1, 0, 1);
        row("SEND 2  ", TX, 2, 0, 1);
        row("SEND 3  ", TX, 3, 0, 1);
        row("SEND 4  ", TX, 4, 0, 1);
        row("SEND 5  ", TX, 5, 0, 1);
        row("SEND 6  ", TX, 6, 0, 1);
        row("RX 1    ", RX, 1, 0, 0);            /* (sends no address, so nobody answers: FF) */
        row("TRX 1   ", TRX, 1, 0, 1);
        row("TRX 1+R ", TRX, 1, 1, 0);           /* (sends one byte of a register address first: the value may be another's) */
        row("TRX 2   ", TRX, 2, 0, 0);
    }
    if (on) {
        uint8_t v = (uint8_t)~volume;
        (void)rk_i2c_init(DAC_BUS, DAC_ROUTE, 400000u);
        if (cs43198_read(&dac, CS43198_PCM_VOL_A, &v) || v != volume) { failed++; tl_note("THE REGISTER CHANGED"); }
    }
    gpio_write(BOARD_PIN_DAC_POWER, 0);
    autorun_step(4);
    tl_note("TIMER, US X 100");
    static const uint32_t loads[3] = { 2400u, 1u, 0 };
    for (unsigned i = 0; i < 6u; i++) timer_row(loads[i % 3u], i < 3u ? TIMER_CTRL_USERMODE : 0u);
    autorun_end(on && !failed, !on ? "NO DAC, SEE THE PAGES" : failed ? "SOME ROWS FAILED" : "ALL ROWS MEASURED");
    for (;;) k_sleep(1000u * MS);                /* (no USB power: the pages stay) */
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 768, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    (void)autorun_open("T43", 60000u);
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
    if (!autorun_start())
        k_task_create(&t_test, &test_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_test, 1u);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

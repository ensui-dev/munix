/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T44: what single instructions cost on core A at 48, 100 and 200 MHz (docs/t44.md). By itself, see docs/autorun.md.
 *   1  37 bodies of one to seven instructions, 8 copies in a loop, against the same loop of NOPs (rows.S)
 *   2  an idle loop that counts a word, four ways, as a task of its own for 100 ms
 *   3  the JPEG decoder's transform of one block
 * The code lies in SYSRAM1, the data in SYSRAM0. It writes its log to the internal flash, and nothing else.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/autorun.h"
#include "munix/jpeg.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_clk.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define TIMER1_CUR (RK_TIMER_BASE + 0x20u + 0x08u)
#define ITERS 1024u
#define SETS 3u
#define SPINS 4u

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

typedef uint32_t timed(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
timed t44_nop, t44_counted;
#define ROW(n, name) timed t44_r##n;
#include "rows.h"
#undef ROW
static const struct { const char *name; timed *fn; } rows[] = {
#define ROW(n, name) { name, t44_r##n },
#include "rows.h"
#undef ROW
};
#define ROWS (sizeof rows / sizeof rows[0])
void t44_spin0(void *), t44_spin1(void *), t44_spin2(void *), t44_spin3(void *);
extern uint16_t t44_end0[], t44_end1[], t44_end2[], t44_end3[];
uint32_t t44_word;

static uint32_t cyc[SETS][ROWS], spin[SETS][SPINS + 1u], idct_c[SETS], word;
static uint32_t set_hz[SETS] = { 48000000u, 0, 0 };
static int failed;

static uint32_t best(timed *fn)
{
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 5; k++) {
        uint32_t t = fn((uint32_t)(uintptr_t)&word, ITERS, TIMER1_CUR, 3u);
        if (t < b) b = t;
    }
    return b;
}
/* hundredths of a cycle for one of n */
static uint32_t c100(uint32_t ticks, uint32_t n) { return (uint32_t)(((uint64_t)ticks * rk_clk_sys_hz() * 100u / 24000000u + n / 2u) / n); }

static struct k_task t_spin[SETS * SPINS];
static uint32_t s_spin[SPINS][96] __attribute__((aligned(8)));
static uint32_t run_spin(unsigned set, unsigned i)
{
    static void (*const fn[SPINS])(void *) = { t44_spin0, t44_spin1, t44_spin2, t44_spin3 };
    static uint16_t *const end[SPINS] = { t44_end0, t44_end1, t44_end2, t44_end3 };
    volatile uint32_t *w = i == 1u ? (volatile uint32_t *)CFG_BUF_T44_S1_BASE : &t44_word;
    volatile uint16_t *e = (volatile uint16_t *)((uintptr_t)end[i] & ~1u);
    uint16_t was = *e;
    const struct k_task_def d = { "spin", fn[i], (void *)(uintptr_t)&t44_word, s_spin[i], 96, 5 };
    k_task_create(&t_spin[set * SPINS + i], &d);
    k_sleep(5u * MS);
    uint32_t a = *w;
    k_time_t t0 = port_now();
    k_sleep(100u * MS);
    uint32_t n = *w - a, t = (uint32_t)(port_now() - t0);
    *e = 0xBF00u;                                /* the loop runs on into its end, and the task with it */
    cpu_dsb();
    k_sleep(5u * MS);
    *e = was;
    cpu_dsb();
    cpu_isb();
    a = *w;
    k_sleep(1u * MS);
    if (a != *w || !n) { failed = 1; return 0; }
    return c100(t, n);
}
static int32_t blk[64];
static uint8_t px[64];
static uint32_t run_idct(void)
{
    for (unsigned i = 0; i < 64u; i++) blk[i] = (int32_t)((i * 37u + 11u) % 61u) - 30;   /* T22's block */
    blk[0] += 400;
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        uint32_t c = port_crit_enter(), t0 = REG32(TIMER1_CUR);
        for (int j = 0; j < 16; j++) jpeg_test_idct(blk, px);
        cpu_dsb();
        uint32_t t = t0 - REG32(TIMER1_CUR);
        port_crit_exit(c);
        if (t < b) b = t;
    }
    return c100(b, 16u);
}
static void clock_to(unsigned set)
{
    static const struct rk_clk_cfg c[2] = {
        { .refdiv = 6, .postdiv1 = 2, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 },
        { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 } };
    k_sleep(30u * MS);
    rk_vop_timing(4, 16, 4);
    uint32_t s = port_crit_enter();
    int rc = rk_clk_set(&c[set - 1u], 0);
    port_crit_exit(s);
    input_set_core_hz(rk_clk_sys_hz());
    if (rc) { failed = 1; tl_line("THE CLOCK CHANGE FAILED "); tl_dec(set); tl_end(); }
    k_sleep(5u * MS);
}
static void out(const char *name, uint32_t (*v)(unsigned set, unsigned i), unsigned i)
{
    unsigned n = 0;
    while (name[n]) n++;
    tl_line(name);
    for (; n < 19u; n++) tl_str(" ");
    for (unsigned s = 0; s < SETS; s++) tl_num(v(s, i), 7);
    tl_end();
}
static uint32_t v_row(unsigned s, unsigned i) { return cyc[s][i]; }
static uint32_t v_spin(unsigned s, unsigned i) { return spin[s][i]; }
static uint32_t v_idct(unsigned s, unsigned i) { (void)i; return idct_c[s]; }
static uint32_t v_hz(unsigned s, unsigned i) { (void)i; return set_hz[s] / 1000000u; }

static struct k_task t_test;
static uint32_t s_test[768] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("INSTRUCTION TIMES");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    k_sleep(1000u * MS);
    for (unsigned s = 0; s < SETS; s++) {
        autorun_step(1u + 3u * s);
        if (s) clock_to(s);
        set_hz[s] = rk_clk_sys_hz();
        uint32_t base = best(t44_nop);
        for (unsigned i = 0; i < ROWS; i++) {
            uint32_t t = best(rows[i].fn);
            cyc[s][i] = 100u + c100(t > base ? t - base : 0, ITERS * 8u);   /* (a NOP is a cycle) */
            port_wd_kick();
        }
        autorun_step(2u + 3u * s);
        for (unsigned i = 0; i < SPINS; i++) { spin[s][i] = run_spin(s, i); port_wd_kick(); }
        spin[s][SPINS] = c100(best(t44_counted), ITERS);
        autorun_step(3u + 3u * s);
        idct_c[s] = run_idct();
        k_sleep(800u * MS);                      /* (no automated image is done in less than 4 s: docs/autorun.md) */
    }
    tl_note("CYCLES X 100, AT MHZ:");
    out("", v_hz, 0);
    tl_note("1 ONE COPY OF THE INSTRUCTIONS");
    for (unsigned i = 0; i < ROWS; i++) out(rows[i].name, v_row, i);
    tl_note("2 THE IDLE LOOP, ONE ROUND");
    static const char *const sn[SPINS + 1u] = { "LITERAL, B", "LITERAL, B, BANK 1", "REGISTER, B", "LITERAL, SUBS BNE", "THE SAME, COUNTED" };
    for (unsigned i = 0; i <= SPINS; i++) out(sn[i], v_spin, i);
    out("3 JPEG TRANSFORM", v_idct, 0);
    autorun_end(!failed, failed ? "A PART DIDN'T WORK" : "ALL ROWS MEASURED");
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
    (void)autorun_open("T44", 60000u);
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

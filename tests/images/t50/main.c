/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T50: the virtual machine's way to an instruction, piece by piece, on core A at 48 and 200 MHz; the rest of T49 (docs/t50.md). By
 * itself, see docs/autorun.md.
 *   A  the piece of T49, cut after each of its steps, with the byte it reads in either bank
 *   B  single steps alone    C  stores right behind a branch    D  returns    E  whole pieces again, to check a model with
 * The code lies in SYSRAM1. It writes its log to the internal flash, and nothing else.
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
#define SETS 2u

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

typedef uint32_t timed(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
timed t50_nop, t50_fib, t50_vm, t50_three;
extern const uint8_t t50_fib_end[], t50_vm_end[], t50_three_end[];
#define ROW(fn, name, at) timed fn;
#define VM ROW
#include "rows.h"
#undef ROW
#undef VM
/* what the code works on, the same in both banks: a byte to read, a jump table of one, a place to write to, a stack or a list of jumps */
struct data { uint32_t byte[8], tbl[2], store[14], three[12], jump[16]; };
_Static_assert(sizeof(struct data) <= CFG_BUF_T50_S1_SIZE, "t50_s1");
static struct data d0;
#define d1 (*(struct data *)CFG_BUF_T50_S1_BASE)
#define BYTE0  ((uint32_t)(uintptr_t)d0.byte)
#define BYTE1  ((uint32_t)(uintptr_t)d1.byte)
#define TBL0   ((uint32_t)(uintptr_t)d0.tbl)
#define TBL1   ((uint32_t)(uintptr_t)d1.tbl)
#define STORE0 ((uint32_t)(uintptr_t)d0.store)
#define STORE1 ((uint32_t)(uintptr_t)d1.store)
#define STACK1 ((uint32_t)(uintptr_t)(d1.jump + 16))
#define JUMP0  ((uint32_t)(uintptr_t)d0.jump)
#define JUMP1  ((uint32_t)(uintptr_t)d1.jump)
struct row { const char *name; timed *fn; uint32_t at; uint8_t whole; };
#define ROWS 55u
#define LOOPS 7u
static uint32_t cyc[SETS][ROWS], loop[SETS][LOOPS], clk[SETS][4], here[96];      /* here: code beside its data */
static uint32_t set_hz[SETS] = { 48000000u, 0 };
static int failed;

static uint32_t best(timed *fn, uint32_t addr, uint32_t iters)
{
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 5; k++) {
        uint32_t t = fn(addr, iters, TIMER1_CUR, 3u);
        if (t < b) b = t;
        port_wd_kick();
    }
    return b;
}
static timed *copied(uint32_t *to, uint32_t room, timed *fn, const void *end)
{
    const uint32_t *s = (const uint32_t *)((uintptr_t)fn & ~1u);
    uint32_t n = (uint32_t)((const uint32_t *)end - s);
    if (n > room) { failed = 1; return fn; }
    for (uint32_t i = 0; i < n; i++) to[i] = s[i];
    cpu_dsb();
    cpu_isb();
    return (timed *)((uintptr_t)to | 1u);
}
/* hundredths of a cycle for one of n */
static uint32_t c100(uint32_t ticks, uint32_t n) { return (uint32_t)(((uint64_t)ticks * rk_clk_sys_hz() * 100u / 24000000u + n / 2u) / n); }

static void clock_to(unsigned set)
{
    static const struct rk_clk_cfg c[1] = {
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
static uint32_t v_loop(unsigned s, unsigned i) { return loop[s][i]; }
static uint32_t v_hz(unsigned s, unsigned i) { (void)i; return set_hz[s] / 1000000u; }

static const struct row rows[ROWS] = {
#define ROW(fn, name, at) { name, fn, at, 0 },
#define VM(fn, name, at)  { name, fn, at, 1 },
#include "rows.h"
#undef ROW
#undef VM
};
static void fill(struct data *d)
{
    d->byte[0] = 0x41u;
    d->tbl[0] = d->tbl[1] = 0x00010001u;         /* TBH: over the NOP behind it */
    for (unsigned i = 0; i < 24u; i++) ((uint8_t *)d->three)[i] = (uint8_t)(i % 3u);
    ((uint8_t *)d->three)[24] = 3;
}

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
    fill(&d0);
    fill(&d1);
    k_sleep(1000u * MS);
    for (unsigned s = 0; s < SETS; s++) {
        autorun_step(1u + 2u * s);
        if (s) clock_to(s);
        set_hz[s] = rk_clk_sys_hz();
        clk[s][0] = CRU_REG(CRU_CLKSEL_CON(0));
        clk[s][1] = CRU_REG(CRU_APLL_CON0);
        clk[s][2] = CRU_REG(CRU_APLL_CON1);
        clk[s][3] = CRU_REG(CRU_MODE_CON);
        uint32_t base = best(t50_nop, BYTE0, ITERS);
        for (unsigned i = 0; i < ROWS; i++) {
            uint32_t t = best(rows[i].fn, rows[i].at, ITERS);
            cyc[s][i] = rows[i].whole ? c100(t, ITERS) : 100u + c100(t > base ? t - base : 0, ITERS * 8u);      /* (a NOP is a cycle) */
        }
        autorun_step(2u + 2u * s);
        loop[s][0] = c100(best(t50_fib, 0, 16u), 1600u);
        loop[s][1] = c100(best(copied(here, 96u, t50_fib, t50_fib_end), 0, 16u), 1600u);
        loop[s][2] = c100(best(t50_vm, BYTE0, ITERS), ITERS);
        loop[s][3] = c100(best(copied(here, 96u, t50_vm, t50_vm_end), BYTE0, ITERS), ITERS);
        loop[s][4] = c100(best(copied((uint32_t *)CFG_BUF_T50_PMU_BASE, CFG_BUF_T50_PMU_SIZE / 4u, t50_vm, t50_vm_end), BYTE0, ITERS), ITERS);
        loop[s][5] = c100(best(t50_three, (uint32_t)(uintptr_t)d0.three, 64u), 64u * 24u);
        loop[s][6] = c100(best(copied(here, 96u, t50_three, t50_three_end), (uint32_t)(uintptr_t)d0.three, 64u), 64u * 24u);
        k_sleep(1200u * MS);                      /* (no automated image is done in less than 4 s: docs/autorun.md) */
    }
    tl_note("CYCLES X 100, AT MHZ:");
    out("", v_hz, 0);
    tl_note("A: A ROUND. B C D: ONE COPY");
    for (unsigned i = 0; i < ROWS; i++) out(rows[i].name, v_row, i);
    tl_note("FIB(12) IN CYCLES, THE REST X 100");
    static const char *const ln[LOOPS] = { "FIB", "FIB, ALL BANK 0", "VM STEP", "VM STEP, ALL BANK 0", "VM STEP, CODE PMU", "THREE OPCODES", "THREE, ALL BANK 0" };
    for (unsigned i = 0; i < LOOPS; i++) out(ln[i], v_loop, i);
    for (unsigned s = 0; s < SETS; s++) {
        tl_line("CRU");
        for (unsigned i = 0; i < 4u; i++) { tl_str(" "); tl_hex(clk[s][i], 8); }
        tl_end();
    }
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
    (void)autorun_open("T50", 60000u);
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

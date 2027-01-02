/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T45: two questions the emulator has about the chip, by itself (docs/t45.md, docs/autorun.md).
 *   1  are register writes lost right after the APB divider goes to 1?
 *   2  how long do core B's reads of the timer take, and its reads and writes of its own RAM, at four clock settings?
 * It changes only registers of blocks that are off or idle, and puts them back. It writes its log to the internal flash.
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
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define NOW()  REG32(TIMER_CH(1) + TIMER_CUR0)   /* 24 MHz, counts down, runs for ever: the kernel's clock */

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }
static void wait_us(uint32_t us) { uint32_t t = NOW(); while (t - NOW() < us * 24u) { } }

/* ---- 1: register writes right after the APB divider goes to 1 ------------------------------------------------------------ */
#define CYC()  REG32(SYST_CVR)                   /* the processor's own cycles, counts down; the kernel leaves SysTick alone */
#define TRIALS 20u
enum { C_2, C_8, C_200, CHANGES };
static const char *const change_name[CHANGES] = { "APB 2>1 AT 24", "APB 8>1 AT 24", "200>24, APB 8>1" };
enum { R_GRF, R_CRU, R_GPIO, R_I2C, TARGETS };
static const char *const target_name[TARGETS] = { "GRF", "CRU", "GPIO", "I2C" };
static const uint8_t delay_us[4] = { 0, 1, 2, 5 };
#define PVTM   GRF_REG(GRF_PVTM_CON0)            /* a speed meter that is off: its divider, bits 10:4, is free */
#define SPIDIV CRU_REG(CRU_CLKSEL_CON(8))        /* the clock of SPI0, which the board doesn't use: bits 5:0 */
#define GPOL   REG32(RK_GPIO0_BASE + GPIO_INT_POLARITY)      /* no pin of this port may interrupt */
#define IDIV   REG32(RK_I2C0_BASE + 4u)          /* the bus is idle */
static uint32_t stuck;                           /* tries after which the divider itself wasn't 1 */

static void slow(uint32_t apb_log2)              /* the crystal; the PLL stays locked and the RAM's extra cycles stay on throughout */
{
    CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 0u);
    cpu_dsb();
    wait_us(20);
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(7u, 0u);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, apb_log2 << 8);
    cpu_dsb();
    wait_us(20);
}
static int trial(unsigned ch, unsigned tg, int dsb, unsigned d)
{
    uint32_t cycles = delay_us[d] * 24u;
    slow(ch == C_2 ? 1u : 3u);
    if (ch == C_200) { CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 1u); cpu_dsb(); wait_us(30); }
    PVTM = RK_MASKED(0x7F0u, 0u); SPIDIV = RK_MASKED(0x3Fu, 7u); GPOL = 0; IDIV = 0x00060006u;
    cpu_dsb();
    wait_us(20);
    volatile uint32_t *mode = &CRU_REG(CRU_MODE_CON), *div = &CRU_REG(CRU_CLKSEL_CON(1));
    if (ch == C_200) *mode = RK_MASKED(1u, 0u);
    *div = RK_MASKED(0x0300u, 0u);
    if (dsb) cpu_dsb();
    if (cycles) { uint32_t t0 = CYC(); while (((t0 - CYC()) & 0xFFFFFFu) < cycles) { } }
    switch (tg) {
    case R_GRF:  PVTM = RK_MASKED(0x10u, 0x10u); break;
    case R_CRU:  SPIDIV = RK_MASKED(0x3Fu, 0x2Au); break;
    case R_GPIO: GPOL = 0x5Au; break;
    default:     IDIV = 0x00110022u; break;
    }
    cpu_dsb();
    wait_us(200);
    if (*div & 0x0300u) stuck++;
    switch (tg) {
    case R_GRF:  return !(PVTM & 0x10u);
    case R_CRU:  return (SPIDIV & 0x3Fu) != 0x2Au;
    case R_GPIO: return (GPOL & 0xFFu) != 0x5Au;
    default:     return IDIV != 0x00110022u;
    }
}
static int lost_writes(void)
{
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    tl_note("1 WRITES AFTER THE APB DIVIDER GOES TO 1");
    k_sleep(30u * MS);
    cru_gate(CLK_PCLK_I2C(0), 0); cru_gate(CLK_PCLK_GPIO0, 0);
    cru_reset(RST_I2C(0), 0); cru_reset(RST_GPIO0, 0);
    REG32(SYST_RVR) = 0xFFFFFFu;
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_CLKSOURCE;
    uint32_t pvtm = PVTM, spidiv = SPIDIV, gpol = GPOL, idiv = IDIV;
    uint32_t c = port_crit_enter();
    int rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    if (rc) { tl_note("   200 MHZ: FAILED"); return 0; }
    unsigned sum = 0, n = 0;
    for (unsigned ch = 0; ch < CHANGES; ch++) {
        for (unsigned tg = 0; tg < TARGETS; tg++) {
            unsigned lost[2][4];
            autorun_step(0x10000u | ch << 8 | tg);
            for (unsigned i = 0; i < 8u; i++) {
                unsigned l = 0;
                for (unsigned k = 0; k < TRIALS; k++, n++) {
                    c = port_crit_enter();
                    l += (unsigned)trial(ch, tg, (int)(i >> 2), i & 3u);
                    slow(1u);
                    port_crit_exit(c);
                }
                lost[i >> 2][i & 3u] = l;
                sum += l;
            }
            port_wd_kick();
            tl_line("   "); tl_str(change_name[ch]); tl_str(" "); tl_str(target_name[tg]); tl_end();
            tl_line("     ");
            for (unsigned i = 0; i < 8u; i++) { tl_str(i == 4u ? " DSB " : " "); tl_dec(lost[i >> 2][i & 3u]); }
            tl_end();
        }
    }
    c = port_crit_enter();                       /* every register as it was; the next part sets its own clocks */
    slow(1u);
    wait_us(200);
    PVTM = RK_MASKED(0x7FFu, pvtm); SPIDIV = RK_MASKED(0x3Fu, spidiv); GPOL = gpol; IDIV = idiv;
    cpu_dsb();
    port_crit_exit(c);
    REG32(SYST_CSR) = 0;
    tl_line("   LOST "); tl_dec(sum); tl_str(" IN "); tl_dec(n); tl_str(", DIVIDER NOT 1: "); tl_dec(stuck); tl_end();
    tl_note("   (AFTER 0 1 2 5 US, 20 EACH)");
    return !stuck;
}

/* ---- 2: what core B's accesses cost ---------------------------------------------------------------------------------------- */
extern const uint32_t t45_b_start[], t45_b_end[];
#define BWORD(n) REG32(RK_HIGHRAM0_BASE + 0x1000u + 4u * (n))
#define ROUNDS 4000u
#define LOOPS 5u
#define SETS 4u
static const char *const loop_name[LOOPS] = { "NOTHING", "LOAD, OWN RAM", "STORE, OWN RAM", "LOAD, THE TIMER", "T39'S LOOP" };
/* core A / core B / APB. core B's is at most this; the log has what it got */
static const struct { uint8_t pll, core_div, apb_log2; uint32_t b_hz; } set[SETS] = {
    { 0, 1, 1, 24000000u }, { 1, 2, 2, 100000000u }, { 1, 2, 2, 50000000u }, { 1, 2, 3, 100000000u } };

static uint32_t run_b(unsigned loop, int a_reads)    /* tenths of a nanosecond a round; 0: it didn't end */
{
    rk_coreb_hold();
    for (unsigned i = 0; i < 9u; i++) BWORD(i) = 0;
    BWORD(2) = loop;
    BWORD(3) = ROUNDS;
    cpu_dsb();
    rk_coreb_release();
    if (a_reads) for (unsigned i = 0; i < 20u && !BWORD(8); i++) { wait_us(2000); port_wd_kick(); }
    else for (unsigned i = 0; i < 20u && !BWORD(8); i++) k_sleep(2u * MS);
    uint32_t t = BWORD(6) - BWORD(7), done = BWORD(8);
    rk_coreb_hold();
    return done ? (uint32_t)((uint64_t)t * 1250u / (3u * ROUNDS)) : 0;     /* (a tick is 125/3 ns; tenths) */
}
static int core_b(void)
{
    int good = 1;
    tl_note("2 CORE B, 0.1 NS: A ASLEEP, A READS");
    if (rk_coreb_power_on(24000u * 10u, 0)) { tl_note("   NO POWER"); return 0; }
    for (unsigned s = 0; s < SETS; s++) {
        struct rk_clk_cfg c = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = set[s].core_div, .apb_log2 = set[s].apb_log2 };
        rk_coreb_hold();
        if (set[s].pll) {
            uint32_t k = port_crit_enter();
            int rc = rk_clk_set(&c, 0);
            port_crit_exit(k);
            if (rc) { tl_note("   CLOCK FAILED"); return 0; }
        }
        uint32_t b = rk_coreb_set_clock(set[s].b_hz);
        const uint32_t *p = t45_b_start;
        for (unsigned i = 0; &p[i] < t45_b_end; i++) REG32(RK_HIGHRAM0_BASE + 4u * i) = p[i];
        tl_line("   A "); tl_dec(rk_clk_sys_hz() / 1000000u); tl_str(" B "); tl_dec(b / 1000000u); tl_str(" APB "); tl_dec(rk_clk_pclk_hz() / 1000u); tl_str(" KHZ"); tl_end();
        for (unsigned l = 0; l < LOOPS; l++) {
            autorun_step(0x20000u | s << 8 | l);
            uint32_t q = run_b(l, 0), r = run_b(l, 1);
            good &= q && r;
            tl_line("    "); tl_str(loop_name[l]); tl_str(" "); tl_dec(q); tl_str(" "); tl_dec(r); tl_end();
        }
        k_sleep(900u * MS);              /* (no automated image is done in less than 4 s: docs/autorun.md) */
    }
    return good;
}

static struct k_task t_test;
static uint32_t s_test[768] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(4, 16, 4);
    tl_busy("IT RUNS BY ITSELF");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    autorun_step(1);
    int a = lost_writes();
    autorun_step(2);
    int b = core_b();
    autorun_end(a && b, a && b ? "ALL OF IT MEASURED" : "A PART DIDN'T WORK");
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
    (void)autorun_open("T45", 60000u);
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

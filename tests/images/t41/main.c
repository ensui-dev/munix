/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T41: does a test that hangs still end in the boot loader, with its log? (docs/t41.md)
 *   way 0: it sleeps past its time limit   way 1: it loops, interrupts on   way 2: it loops, interrupts off
 *   way 3: it comes to its end and then loops, interrupts off, while the log is being saved   way 4: a fault
 */
#include "config.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "munix/autorun.h"
#include "munix/input.h"
#include "munix/kernel.h"
#include "munix/panel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
static const char *const name[6] = { "SLEEPS PAST ITS TIME LIMIT, 8 S", "LOOPS, INTERRUPTS ON", "LOOPS, INTERRUPTS OFF",
                                     "LOOPS WHILE THE LOG IS SAVED", "AN UNDEFINED INSTRUCTION",
                                     "LOOPS WITH THE KERNEL'S INTERRUPTS OFF" };

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

/* way 3: above the test in priority, so it cuts into the saving, which waits for the flash again and again */
static struct k_task t_cut;
static uint32_t s_cut[128] __attribute__((aligned(8)));
static void cut_entry(void *arg)
{
    (void)arg;
    k_sleep(1u * MS);
    cpu_irq_disable();
    for (;;) { }
}
static const struct k_task_def cut_def = { "cut", cut_entry, 0, s_cut, 128, 5 };

static struct k_task t_test;
static uint32_t s_test[1024] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy(name[CFG_T41_WAY]);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    k_sleep((CFG_T41_WAY == 4 ? 4000u : 1000u) * MS);          /* (no automated image is done in less than 4 s: docs/autorun.md) */
    autorun_step(1);
    tl_note(name[CFG_T41_WAY]);
    if (CFG_T41_WAY == 0) k_sleep(60000u * MS);
    if (CFG_T41_WAY == 2) cpu_irq_disable();
    if (CFG_T41_WAY == 1 || CFG_T41_WAY == 2) for (;;) { }
    if (CFG_T41_WAY == 3) k_task_create(&t_cut, &cut_def);
    if (CFG_T41_WAY == 4) __asm volatile("udf #0");
    if (CFG_T41_WAY == 5) { (void)port_crit_enter(); for (;;) { } }        /* the watchdog's warning still gets through */
    autorun_end(CFG_T41_WAY == 3, CFG_T41_WAY == 3 ? "REACHED ITS END" : "IT DIDN'T HANG");            /* never, unless the time limit doesn't work */
    for (;;) k_sleep(1000u * MS);
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };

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
    (void)autorun_open(CFG_T41_WAY == 0 ? "T41" : CFG_T41_WAY == 1 ? "T41B" : CFG_T41_WAY == 2 ? "T41C" : CFG_T41_WAY == 3 ? "T41D" : CFG_T41_WAY == 4 ? "T41E" : "T41F", 8000u);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO2, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    if (!autorun_start()) k_task_create(&t_test, &test_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, 0, 0);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

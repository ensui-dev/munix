/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M2 self-test: the kernel core on the device (specs architecture.md § 11, M2).
 *
 *  ping (20)   k_call() round trips to pong, then notification round trips
 *  pong (10)   endpoint server; runs at 20 while serving (priority inheritance)
 *  tick (15)   10 ms periodic timer; lateness of each wake-up
 *  crit (8)    watchdog-critical task, checks in every 100 ms; after two full
 *              report rounds it stops (unless the previous boot already ended in
 *              the watchdog), so the idle task stops kicking, the watchdog's
 *              pre-warning ISR writes a record to PMU-SRAM and the second timeout
 *              resets the player
 *  report (5)  blinks the results on the backlight (docs/m2.md; decode with
 *              tools/blinkdecode.py --names m2)
 *
 * Never touches storage. All times in TIMER ch1 ticks (24 MHz).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/wdt.h"
#include "munix/kernel.h"
#include "munix/rk_kport.h"
#include "m2.h"

/* ---- PMU-SRAM record (survives the watchdog reset) ------------------------- */
#define PERSIST_MAGIC 0x4D32524Bu                /* "M2RK" */
struct persist {
    uint32_t magic;
    uint32_t boots;
    uint32_t code;                               /* M2_REC_* << 4 | detail */
};
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code, boot_count;

void m2_record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- tasks ------------------------------------------------------------------ */
static struct k_task t_ping, t_pong, t_tick, t_crit, t_report;
static uint32_t s_ping[256] __attribute__((aligned(8)));
static uint32_t s_pong[256] __attribute__((aligned(8)));
static uint32_t s_tick[256] __attribute__((aligned(8)));
static uint32_t s_crit[256] __attribute__((aligned(8)));
static uint32_t s_report[256] __attribute__((aligned(8)));

static struct k_endpoint ep;
static volatile int crit_stop;

static struct {
    uint32_t ipc_min, ipc_avg, notify_min, tick_late_max;
} res;

#define EV_GO       0x1u
#define EV_DONE     0x2u
#define EV_TICK     0x4u
#define EV_PONG     0x8u

#define IPC_ROUNDS     1000u
#define NOTIFY_ROUNDS  1000u
#define TICK_PERIOD    (10u * K_TICKS_PER_MS)
#define TICK_ROUNDS    200u

static void pong_entry(void *arg)
{
    (void)arg;
    k_msg_t req, rep;
    uint32_t tok;
    for (;;) {
        if (k_recv(&ep, &req, &tok) != K_OK)
            continue;
        for (unsigned i = 0; i < K_MSG_WORDS; i++)
            rep.w[i] = req.w[i] + 1u;
        k_reply(tok, &rep);
    }
}

static void ping_entry(void *arg)
{
    (void)arg;
    k_msg_t req = {{0}}, rep;
    uint64_t sum = 0;
    uint32_t mn = 0xFFFFFFFFu;
    for (unsigned i = 0; i < IPC_ROUNDS; i++) {
        req.w[0] = i;
        k_time_t t0 = k_now();
        k_call(&ep, &req, &rep);
        uint32_t d = (uint32_t)(k_now() - t0);
        if (rep.w[0] != i + 1u)
            m2_record(M2_REC_BADREPLY << 4);
        sum += d;
        if (d < mn)
            mn = d;
    }
    res.ipc_min = mn;
    res.ipc_avg = (uint32_t)(sum / IPC_ROUNDS);

    /* notification round trip: ping (20) signals tick (15) and waits; tick
     * runs, signals back, ping pre-empts it: two context switches. */
    mn = 0xFFFFFFFFu;
    for (unsigned i = 0; i < NOTIFY_ROUNDS; i++) {
        uint32_t got;
        k_time_t t0 = k_now();
        k_signal(&t_tick, EV_PONG);              /* tick (15) answers with EV_PONG */
        k_wait(EV_PONG, K_FOREVER, &got);
        uint32_t d = (uint32_t)(k_now() - t0);
        if (d < mn)
            mn = d;
    }
    res.notify_min = mn;
    k_signal(&t_tick, EV_GO);                    /* start the timer test */
    k_exit();
}

static void tick_entry(void *arg)
{
    (void)arg;
    uint32_t got;
    /* phase 1: answer ping's notifications until told to start */
    for (;;) {
        k_wait(EV_PONG | EV_GO, K_FOREVER, &got);
        if (got & EV_PONG)
            k_signal(&t_ping, EV_PONG);
        if (got & EV_GO)
            break;
    }
    /* phase 2: periodic timer lateness */
    struct k_timer tm = {0};
    k_time_t expect = k_now() + TICK_PERIOD;
    k_timer_start(&tm, k_self(), EV_TICK, TICK_PERIOD, TICK_PERIOD);
    uint32_t late_max = 0;
    for (unsigned i = 0; i < TICK_ROUNDS; i++) {
        k_wait(EV_TICK, K_FOREVER, &got);
        k_time_t now = k_now();
        uint32_t late = now > expect ? (uint32_t)(now - expect) : 0u;
        if (late > late_max)
            late_max = late;
        expect += TICK_PERIOD;
    }
    k_timer_stop(&tm);
    res.tick_late_max = late_max;
    k_signal(&t_report, EV_DONE);
    k_exit();
}

static void crit_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_sleep(100u * K_TICKS_PER_MS);
        if (!crit_stop)
            k_wd_checkin();
    }
}

static void report_entry(void *arg)
{
    (void)arg;
    uint32_t got;
    k_wait(EV_DONE, K_FOREVER, &got);
    struct m2_value v[] = {
        { prev_code, 2 },
        { boot_count & 0xFFu, 2 },
        { res.ipc_min > 0xFFFFu ? 0xFFFFu : res.ipc_min, 4 },
        { res.ipc_avg > 0xFFFFu ? 0xFFFFu : res.ipc_avg, 4 },
        { res.notify_min > 0xFFFFu ? 0xFFFFu : res.notify_min, 4 },
        { res.tick_late_max > 0xFFFFu ? 0xFFFFu : res.tick_late_max, 4 },
    };
    unsigned rounds = 0;
    for (;;) {
        m2_blink_list(v, sizeof v / sizeof v[0]);
        if (++rounds == 2 && (prev_code >> 4) != M2_REC_WATCHDOG)
            crit_stop = 1;                       /* let the watchdog fire (test) */
    }
}

/* ---- watchdog pre-warning (kernel-unaware band) ------------------------------ */
void rk_irq8_handler(void)
{
    /* Record which critical task was late, then leave the interrupt pending:
     * the second timeout resets the player. */
    m2_record((M2_REC_WATCHDOG << 4) | (t_crit.id & 15u));
    REG32(NVIC_ICER(0)) = 1u << 8;              /* no re-entry; the reset follows */
}

/* ---- entry ------------------------------------------------------------------ */
static const struct k_task_def defs[] = {
    { "ping",   ping_entry,   0, s_ping,   256, 20 },
    { "pong",   pong_entry,   0, s_pong,   256, 10 },
    { "tick",   tick_entry,   0, s_tick,   256, 15 },
    { "crit",   crit_entry,   0, s_crit,   256, 8 },
    { "report", report_entry, 0, s_report, 256, 5 },
};
static struct k_task *const tasks[] = { &t_ping, &t_pong, &t_tick, &t_crit, &t_report };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *st)
{
    (void)st;
    /* quiet start: SysTick off, every NVIC line disabled and un-pended */
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) {
        REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu;
    }
    cpu_dsb();
    cpu_isb();

    /* POWERHOLD high, Bluetooth off, backlight on (first sign of life) */
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);   /* GPIO2_A4, A5, A7 = gpio */
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);

    /* previous boot's record */
    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        boot_count = persist->boots + 1u;
    } else {
        prev_code = 0;
        boot_count = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->boots = boot_count;
    persist->code = 0;

    rk_kport_time_init();
    k_init();
    k_ep_init(&ep);
    for (unsigned i = 0; i < sizeof defs / sizeof defs[0]; i++)
        k_task_create(tasks[i], &defs[i]);
    k_wd_register(&t_crit, 500u * K_TICKS_PER_MS);

    /* watchdog: 2^(16+9) pclk = ~1.4 s at pclk 24 MHz (loader: 48 MHz / 2),
     * pre-warning first, reset at the second timeout; priority 0x00
     * (kernel-unaware, never masked by kernel critical sections) */
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);

    k_start();
}

/* ---- faults and stray interrupts: record and reset --------------------------- */
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    m2_record((M2_REC_FAULT << 4) | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    m2_record((M2_REC_STRAY_IRQ << 4) | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}

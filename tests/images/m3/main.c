/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M3 self-test: core B (specs architecture.md § 11 M3; test_images.md T1).
 *
 *  test (20)   mailbox probe with core B in reset (DC-1); PD_HIGH power and
 *              HIGHRAM retention (DC-6); executive start, probes of core B
 *              (CPUID, MPU, ICTR, GRF_CPU_ID); heartbeat; 1000 echo round
 *              trips through the rings; cross-core LDREX/STREX (DC-2); a
 *              deliberate core-B fault, detection, restart, echo again
 *  report (5)  blinks the results (docs/m3.md; tools/blinkdecode.py --names m3)
 *
 * Core A keeps running whatever core B does: every wait has a timeout, and the
 * watchdog resets the player if core A itself hangs. Never touches storage.
 * Times in TIMER ch1 ticks (24 MHz).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/mailbox.h"
#include "munix/kernel.h"
#include "munix/rk_kport.h"
#include "munix/port.h"
#include "munix/rk_coreb.h"
#include "m2.h"                                  /* blink list, record codes */

/* ---- PMU-SRAM record (survives resets) ---------------------------------------- */
#define PERSIST_MAGIC 0x4D335234u                /* "M3R4": new per image change, so no stale skip list */
#define RUN_ACTIVE    0x52554E21u                /* tests running */
#define RUN_FINISHED  0x444F4E45u                /* run() returned */
struct persist {
    uint32_t magic, boots, code;
    uint32_t run;                                /* RUN_ACTIVE / RUN_FINISHED */
    uint32_t progress, detail;                   /* last point reached (phase << 4 | sub-step) */
    uint32_t hang, hang_detail;                  /* first point a boot never got past */
    uint32_t skip;                               /* bit p = phase p skipped (it hung before) */
};
static volatile struct persist *const persist = (volatile struct persist *)0x03090000u;
static uint32_t prev_code, boot_count;

/* Progress in PMU-SRAM, which survives the watchdog reset: a boot that hangs
 * leaves the point it reached; the next boot reports it and skips that phase
 * (a bus stall cannot be reported any other way: the CPU is frozen). */
static void prog(uint32_t point, uint32_t detail)
{
    persist->progress = point;
    persist->detail = detail;
    cpu_dsb();
}
static int skipped(uint32_t phase) { return (persist->skip >> phase) & 1u; }
#define NO_DETAIL 0xFu

void m2_record(uint32_t code)
{
    persist->magic = PERSIST_MAGIC;
    persist->code = code;
    cpu_dsb();
}

/* ---- results ------------------------------------------------------------------ */
enum {                                           /* failed step (high nibble of value #2) */
    ST_OK = 0, ST_PD_OFF_ENTRY = 1, ST_PD_ON = 2, ST_PD_OFF = 3, ST_PD_ON2 = 4,
    ST_LOAD = 5, ST_READY = 6, ST_READY_REC = 7, ST_ECHO = 8, ST_EXCL = 9,
    ST_FAULT = 0xA, ST_FAULT_REC = 0xB, ST_RESTART = 0xC, ST_ECHO2 = 0xD,
    ST_SKIPPED = 0xE,                            /* a phase later steps need was skipped */
};

/* phases (high digit of a progress point; bit in persist->skip) */
enum {
    PH_POWER = 1, PH_MBOX = 2, PH_RETAIN = 3, PH_IRQS = 4, PH_START = 5,
    PH_ECHO = 6, PH_EXCL = 7, PH_FAULT = 8,
};

static struct {
    uint32_t step, hw;
    uint32_t clksel0_entry;
    uint32_t pd_on_at_entry, mbox_bits;
    uint32_t pd_down, pd_up, kept_gated, kept_off;
    uint32_t cpuid, mpu_type, id_ictr;
    uint32_t ready, heartbeat, echo_min, echo_avg;
    uint32_t excl_bits, fault_exc, restart;
} res;

/* ---- tasks -------------------------------------------------------------------- */
static struct k_task t_test, t_report;
static uint32_t s_test[384] __attribute__((aligned(8)));
static uint32_t s_report[256] __attribute__((aligned(8)));

#define EV_MB0  0x1u                             /* B->A ch0: event ring */
#define EV_MB2  0x2u                             /* B->A ch2: urgent */
#define EV_DONE 0x4u
#define MS      K_TICKS_PER_MS

void rk_irq9_handler(void)
{
    rk_mbox_ack(COREB_DB_CTRL);
    k_signal(&t_test, EV_MB0);
}

void rk_irq11_handler(void)
{
    rk_mbox_ack(COREB_DB_URGENT);
    k_signal(&t_test, EV_MB2);
}

/* ---- DC-1: mailbox with core B in reset --------------------------------------- */
static uint32_t a2b_pending(void) { return MBOX_REG(MBOX_A2B_STATUS) & 1u; }

static uint32_t mailbox_probe(void)
{
    uint32_t bits = 0;
    rk_mbox_init();
    MBOX_REG(MBOX_A2B_CMD(0)) = 0x11u;           /* bit 0: CMD alone raises status */
    cpu_dsb();
    bits |= a2b_pending() << 0;
    MBOX_REG(MBOX_A2B_STATUS) = 1u;
    cpu_dsb();
    bits |= (a2b_pending() == 0) << 6;           /* bit 6: write-1 clears (or never set) */
    MBOX_REG(MBOX_A2B_DAT(0)) = 0x22u;           /* bit 1: DAT alone raises status */
    cpu_dsb();
    bits |= a2b_pending() << 1;
    MBOX_REG(MBOX_A2B_STATUS) = 1u;
    cpu_dsb();
    /* bit 2: CMD and DAT keep their values after the status is cleared */
    bits |= (MBOX_REG(MBOX_A2B_CMD(0)) == 0x11u && MBOX_REG(MBOX_A2B_DAT(0)) == 0x22u) << 2;
    MBOX_REG(MBOX_A2B_INTEN) = 1u;               /* bits 3/4: same with INTEN = 1 */
    MBOX_REG(MBOX_A2B_DAT(0)) = 0x33u;
    cpu_dsb();
    bits |= a2b_pending() << 3;
    MBOX_REG(MBOX_A2B_STATUS) = 1u;
    MBOX_REG(MBOX_A2B_CMD(0)) = 0x44u;
    cpu_dsb();
    bits |= a2b_pending() << 4;
    MBOX_REG(MBOX_A2B_INTEN) = 0;
    MBOX_REG(MBOX_A2B_STATUS) = 1u;
    MBOX_REG(MBOX_B2A_CMD(0)) = 0x55u;           /* bit 5: core A writing B2A raises it */
    MBOX_REG(MBOX_B2A_DAT(0)) = 0x66u;
    cpu_dsb();
    bits |= (MBOX_REG(MBOX_B2A_STATUS) & 1u) << 5;
    MBOX_REG(MBOX_B2A_STATUS) = 0xFu;
    MBOX_REG(MBOX_A2B_STATUS) = 0xFu;
    cpu_dsb();
    return bits;
}

/* ---- DC-6: HIGHRAM retention ---------------------------------------------------- */
#define HIGHRAM_BASE  0x01000000u
#define HIGHRAM_BANKS 12u                        /* 4 x 32 KiB HIGHRAM0, 8 x 32 KiB HIGHRAM1 */
#define BANK_WORDS    (0x8000u / 4u)

static uint32_t pattern(uint32_t a) { return (a * 2654435761u) ^ 0x5AA5C33Cu; }

static void highram_fill(uint32_t point)
{
    volatile uint32_t *p = (volatile uint32_t *)HIGHRAM_BASE;
    for (uint32_t b = 0; b < HIGHRAM_BANKS; b++) {
        prog(point, b);
        for (uint32_t i = b * BANK_WORDS; i < (b + 1u) * BANK_WORDS; i++)
            p[i] = pattern(HIGHRAM_BASE + 4u * i);
        cpu_dsb();
    }
}

static uint32_t highram_kept(uint32_t point)      /* bit b = bank b fully intact */
{
    volatile uint32_t *p = (volatile uint32_t *)HIGHRAM_BASE;
    uint32_t mask = 0;
    for (uint32_t b = 0; b < HIGHRAM_BANKS; b++) {
        prog(point, b);
        uint32_t ok = 1;
        for (uint32_t i = b * BANK_WORDS; i < (b + 1u) * BANK_WORDS && ok; i++)
            ok = p[i] == pattern(HIGHRAM_BASE + 4u * i);
        mask |= ok << b;
    }
    return mask;
}

/* ---- rings ---------------------------------------------------------------------- */
static uint32_t cmd_seq;

static int send(uint32_t type, const uint32_t *w)
{
    struct coreb_rec r = { type, ++cmd_seq, { 0 } };
    for (unsigned i = 0; i < 6u && w; i++)
        r.w[i] = w[i];
    if (coreb_ring_push(&rk_coreb_ctrl()->cmd, &r) != 0)
        return -1;
    rk_mbox_ring(COREB_DB_CTRL, COREB_DB_CTRL, cmd_seq);
    return 0;
}

/* Next event within timeout ticks: 1 = got one, 0 = timeout, -2 = bad index. */
static int next_event(struct coreb_rec *r, uint32_t timeout)
{
    k_time_t end = k_now() + timeout;
    for (;;) {
        int n = coreb_ring_pop(&rk_coreb_ctrl()->evt, r);
        if (n != 0)
            return n;
        k_time_t now = k_now();
        if (now >= end)
            return 0;
        uint32_t got;
        k_wait(EV_MB0, (uint32_t)(end - now), &got);
    }
}

static int wait_ready(uint32_t *ticks, k_time_t t0)
{
    struct coreb_rec r;
    if (next_event(&r, 500u * MS) != 1)
        return -1;
    *ticks = (uint32_t)(k_now() - t0);
    return r.type == COREB_R_READY && rk_coreb_ctrl()->state == COREB_ST_READY ? 0 : -2;
}

static int echo(uint32_t i, uint32_t *ticks)
{
    uint32_t w[6] = { i, ~i, i * 3u, 0x12345678u, 0, 0xFFFFFFFFu };
    struct coreb_rec r;
    k_time_t t0 = k_now();
    if (send(COREB_R_ECHO, w) != 0 || next_event(&r, 50u * MS) != 1)
        return -1;
    if (ticks)
        *ticks = (uint32_t)(k_now() - t0);
    if (r.type != COREB_R_ECHO || r.seq != cmd_seq)
        return -2;
    for (unsigned k = 0; k < 6u; k++)
        if (r.w[k] != w[k] + 1u)
            return -2;
    return 0;
}

static int start_coreb(uint32_t phase, uint32_t hz, uint32_t *ticks)
{
    prog(phase << 4 | 2u, NO_DETAIL);            /* copy into HIGHRAM0 */
    if (rk_coreb_load() != 0)
        return ST_LOAD;
    prog(phase << 4 | 3u, NO_DETAIL);            /* control block in HIGHRAM1 */
    struct coreb_ctrl *c = rk_coreb_ctrl_init(hz);
    c->test_addr[0] = COREB_CTRL_ADDR + 0xF00u;  /* HIGHRAM1, inside the control block */
    prog(phase << 4 | 4u, NO_DETAIL);            /* release, wait for READY */
    k_time_t t0 = k_now();
    rk_coreb_release();
    int r = wait_ready(ticks, t0);
    return r == 0 ? ST_OK : r == -1 ? ST_READY : ST_READY_REC;
}

/* ---- DC-2: cross-core exclusives ------------------------------------------------- */
static volatile uint32_t x_sysram0;
#define X_SYSRAM1 0x03087000u
#define X_PMUSRAM 0x03091000u

/* Core A: LDREX word; core B: stores to it (or only answers, if store = 0);
 * core A: STREX. Returns the STREX status (0 = success), or -1 on timeout.
 * Interrupts stay masked: exception entry/return clears the local monitor. */
static int excl_try(uint32_t idx, uint32_t addr, int store)
{
    volatile uint32_t *p = (volatile uint32_t *)addr;
    uint32_t w[6] = { idx, 0xC0DE0000u | idx, 0, 0, 0, 0 };
    struct coreb_rec r;
    uint32_t v, st;
    int got = 0;
    *p = 0;
    cpu_dsb();
    rk_coreb_ctrl()->test_addr[idx] = addr;
    cpu_dsb();
    __asm volatile("cpsid i" ::: "memory");
    __asm volatile("ldrex %0, [%1]" : "=r"(v) : "r"(p) : "memory");
    (void)v;
    if (send(store ? COREB_R_TEST_STORE : COREB_R_ECHO, w) == 0) {
        k_time_t end = port_now() + 10u * MS;
        while (!got && port_now() < end)
            got = coreb_ring_pop(&rk_coreb_ctrl()->evt, &r) == 1;
    }
    __asm volatile("strex %0, %2, [%1]" : "=&r"(st) : "r"(p), "r"(0xA0A0A0A0u) : "memory");
    __asm volatile("cpsie i" ::: "memory");
    if (!got || (store && r.type != COREB_R_TEST_STORE))
        return -1;
    return (int)st;
}

static int exclusives(uint32_t *bits)
{
    static const uint32_t where[4] = { COREB_CTRL_ADDR + 0xF00u, 0, X_SYSRAM1, X_PMUSRAM };
    int r = excl_try(0, where[0], 0);            /* control: core B only answers */
    if (r < 0)
        return -1;
    *bits = (r == 0);                            /* bit 0: control STREX succeeded */
    for (uint32_t k = 0; k < 4u; k++) {          /* bits 1-4: STREX failed after B's store */
        uint32_t a = k == 1 ? (uint32_t)(uintptr_t)&x_sysram0 : where[k];
        uint32_t idx = k == 0 ? 0u : k == 1 ? 1u : 2u;
        r = excl_try(idx, a, 1);
        if (r < 0)
            return -1;
        *bits |= (uint32_t)(r != 0) << (k + 1u);
    }
    return 0;
}

/* ---- progress marks -------------------------------------------------------------- */
/* Between steps: backlight off, n short flashes (120 ms on / 180 ms off), then
 * off while the next step runs. A hang leaves the light dark after the last
 * mark, so the video shows the step that did not finish (docs/m3.md). */
static void light(int on)
{
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH ? on : !on);
}

static void mark(unsigned n)
{
    light(0);
    k_sleep(400u * MS);
    for (unsigned i = 0; i < n; i++) {
        light(1);
        k_sleep(120u * MS);
        light(0);
        k_sleep(180u * MS);
    }
}

/* ---- the test sequence ------------------------------------------------------------ */
static void mbox_irqs_on(void)
{
    rk_mbox_init();
    rk_mbox_enable(COREB_DB_CTRL);
    rk_mbox_enable(COREB_DB_URGENT);
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_CTRL))) = 0x80u;     /* kernel-aware band */
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_URGENT))) = 0x80u;
    REG32(NVIC_ICPR(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
    REG32(NVIC_ISER(0)) = (1u << MBOX_IRQ(0)) | (1u << MBOX_IRQ(2));
}

static uint32_t run(void)
{
    uint32_t t, hz;
    struct coreb_rec r;

    mark(1);                                     /* 1: test task running */

    /* Phase 1, DC-6: start from a powered-down domain, time power-up, then set
     * core B's clock before anything in PD_HIGH is accessed (the first run
     * stalled on its first HIGHRAM access with the divider still as left at
     * entry). The mailbox is not touched before PD_HIGH is on: the run before
     * that hung probing it with PD_HIGH off. */
    if (skipped(PH_POWER))
        return ST_SKIPPED;
    res.clksel0_entry = CRU_REG(CRU_CLKSEL_CON(0)) & 0xFFFFu;
    res.pd_on_at_entry = rk_coreb_powered();
    prog(0x11, NO_DETAIL);
    if (res.pd_on_at_entry && rk_coreb_power_off(10u * MS, &t) != 0)
        return ST_PD_OFF_ENTRY;
    prog(0x12, NO_DETAIL);
    if (rk_coreb_power_on(10u * MS, &res.pd_up) != 0)
        return ST_PD_ON;
    prog(0x13, NO_DETAIL);
    hz = rk_coreb_set_clock(100000000u);         /* <= 100 MHz: single-cycle HIGHRAM is safe */
    mark(2);                                     /* 2: PD_HIGH on, clocks, resets */

    /* Phase 2, DC-1, core B held in reset; core A's mailbox lines stay disabled,
     * so no handler acknowledges a status bit the probe is reading */
    prog(0x21, NO_DETAIL);
    res.mbox_bits = skipped(PH_MBOX) ? 0xFFu : mailbox_probe();
    mark(3);                                     /* 3: mailbox probe done */

    /* Phase 3, DC-6: HIGHRAM retention */
    if (!skipped(PH_RETAIN)) {
        highram_fill(0x31);
        prog(0x32, NO_DETAIL);
        rk_coreb_gate_ram(1);
        k_sleep(1u * MS);
        rk_coreb_gate_ram(0);
        res.kept_gated = highram_kept(0x33);
        prog(0x34, NO_DETAIL);
        if (rk_coreb_power_off(10u * MS, &res.pd_down) != 0)
            return ST_PD_OFF;
        k_sleep(10u * MS);
        prog(0x35, NO_DETAIL);
        if (rk_coreb_power_on(10u * MS, &t) != 0)
            return ST_PD_ON2;
        res.kept_off = highram_kept(0x36);
    }
    mark(4);                                     /* 4: retention test done */

    /* Phase 4: the mailbox again after the power cycle, now with core A's lines on */
    if (skipped(PH_IRQS))
        return ST_SKIPPED;
    prog(0x41, NO_DETAIL);
    mbox_irqs_on();
    mark(5);                                     /* 5: mailbox ready for the doorbells */

    /* Phase 5: start the executive */
    if (skipped(PH_START))
        return ST_SKIPPED;
    uint32_t st = start_coreb(PH_START, hz, &res.ready);
    if (st != ST_OK)
        return st;
    mark(6);                                     /* 6: core B READY */
    struct coreb_ctrl *c = rk_coreb_ctrl();
    res.cpuid = c->probe_cpuid;
    res.mpu_type = (c->probe_mpu_type >> 8) & 0xFFu;
    res.id_ictr = ((c->probe_cpu_id & 0xFu) << 4) | (c->probe_ictr & 0xFu);

    /* Phase 6: heartbeat and echo benchmark */
    if (!skipped(PH_ECHO)) {
        prog(0x61, NO_DETAIL);
        uint32_t hb0 = c->heartbeat;
        k_sleep(1000u * MS);
        res.heartbeat = c->heartbeat - hb0;
        mark(7);                                 /* 7: heartbeat measured */
        prog(0x62, NO_DETAIL);
        uint64_t sum = 0;
        uint32_t mn = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < 1000u; i++) {
            if (echo(i, &t) != 0)
                return ST_ECHO;
            sum += t;
            if (t < mn)
                mn = t;
        }
        res.echo_min = mn;
        res.echo_avg = (uint32_t)(sum / 1000u);
    }
    mark(8);                                     /* 8: echo benchmark done */

    /* Phase 7, DC-2: exclusives */
    if (!skipped(PH_EXCL)) {
        prog(0x71, NO_DETAIL);
        if (exclusives(&res.excl_bits) != 0)
            return ST_EXCL;
    }
    mark(9);                                     /* 9: exclusives done */

    /* Phase 8: deliberate core-B fault, detected through the urgent doorbell;
     * then the kill switch and a restart (hold, re-copy, fresh control block) */
    if (skipped(PH_FAULT))
        return ST_OK;
    prog(0x81, NO_DETAIL);
    uint32_t got;
    k_wait(EV_MB2, K_NOWAIT, &got);              /* drop a stale urgent event */
    if (send(COREB_R_FAULT_TEST, 0) != 0)
        return ST_FAULT;
    if (k_wait(EV_MB2, 100u * MS, &got) != K_OK || c->state != COREB_ST_FAULT)
        return ST_FAULT;
    res.fault_exc = c->fault_ipsr;
    if (c->fault_valid != 1 || c->fault_pc < COREB_EXEC_ADDR ||
        c->fault_pc >= COREB_EXEC_ADDR + COREB_EXEC_MAX)
        return ST_FAULT_REC;
    while (coreb_ring_pop(&c->evt, &r) == 1) {   /* drain before the restart */
    }
    mark(10);                                    /* 10: core-B fault detected */

    k_time_t t0 = k_now();
    rk_coreb_hold();
    st = start_coreb(PH_FAULT, hz, &t);
    if (st != ST_OK)
        return ST_RESTART;
    res.restart = (uint32_t)(k_now() - t0);
    prog(0x85, NO_DETAIL);
    for (uint32_t i = 0; i < 10u; i++)
        if (echo(i, 0) != 0)
            return ST_ECHO2;
    return ST_OK;
}

static uint32_t sat16(uint32_t v) { return v > 0xFFFFu ? 0xFFFFu : v; }

static void test_entry(void *arg)
{
    (void)arg;
    persist->run = RUN_ACTIVE;
    cpu_dsb();
    res.step = run();
    persist->run = RUN_FINISHED;
    cpu_dsb();
    res.hw = rk_coreb_hw_status();
    k_signal(&t_report, EV_DONE);
    k_exit();
}

static void report_entry(void *arg)
{
    (void)arg;
    uint32_t got;
    k_wait(EV_DONE, K_FOREVER, &got);
    struct m2_value v[] = {
        { prev_code, 2 },
        { (res.step << 4) | (res.hw & 0xFu), 2 },
        { persist->hang & 0xFFu, 2 },
        { persist->hang_detail & 0xFu, 1 },
        { persist->skip & 0xFFu, 2 },
        { res.clksel0_entry >> 12, 1 },
        { res.pd_on_at_entry & 1u, 1 },
        { res.mbox_bits & 0xFFu, 2 },
        { sat16(res.pd_down), 4 },
        { sat16(res.pd_up), 4 },
        { res.kept_gated & 0xFFFu, 3 },
        { res.kept_off & 0xFFFu, 3 },
        { res.cpuid, 8 },
        { res.mpu_type, 2 },
        { res.id_ictr, 2 },
        { sat16(res.ready), 4 },
        { sat16(res.heartbeat), 4 },
        { sat16(res.echo_min), 4 },
        { sat16(res.echo_avg), 4 },
        { res.excl_bits & 0xFFu, 2 },
        { res.fault_exc & 0xFFu, 2 },
        { sat16(res.restart), 4 },
    };
    for (;;)
        m2_blink_list(v, sizeof v / sizeof v[0]);
}

/* ---- watchdog pre-warning ----------------------------------------------------------- */
void rk_irq8_handler(void)
{
    m2_record(M2_REC_WATCHDOG << 4);
    REG32(NVIC_ICER(0)) = 1u << 8;               /* no re-entry; the reset follows */
}

/* ---- entry ---------------------------------------------------------------------------- */
static const struct k_task_def defs[] = {
    { "test",   test_entry,   0, s_test,   384, 20 },
    { "report", report_entry, 0, s_report, 256, 5 },
};
static struct k_task *const tasks[] = { &t_test, &t_report };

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
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);   /* GPIO2_A4, A5, A7 = gpio */
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        boot_count = persist->boots + 1u;
        if (persist->run == RUN_ACTIVE) {        /* the previous boot hung in the tests */
            uint32_t p = persist->progress & 0xFFu;
            if (!persist->hang) {
                persist->hang = p;
                persist->hang_detail = persist->detail;
            }
            persist->skip |= 1u << (p >> 4);
        }
    } else {
        prev_code = 0;
        boot_count = 1;
        persist->hang = 0;
        persist->hang_detail = 0;
        persist->skip = 0;
    }
    persist->magic = PERSIST_MAGIC;
    persist->boots = boot_count;
    persist->code = 0;
    persist->run = 0;
    persist->progress = 0;

    rk_kport_time_init();
    k_init();
    for (unsigned i = 0; i < sizeof defs / sizeof defs[0]; i++)
        k_task_create(tasks[i], &defs[i]);

    /* watchdog as in M2 (~1.4 s): no critical tasks, so the idle task kicks it
     * whenever it runs; a core-A hang above idle priority resets the player */
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    /* no task wakes the CPU periodically here (the blink code sleeps 3 s at
     * the end of a round): bound idle sleeps below the 1.4 s watchdog period */
    k_wd_kick_interval(500u * K_TICKS_PER_MS);

    k_start();
}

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

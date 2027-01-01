/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T26: a service loaded on demand (D-041, services/svcmod, architecture.md § 6.7). The demo service (apps/svcdemo)
 * lies in the slot's resource store; the image reads it from the internal flash into a 4 KiB slot, gives it work
 * through its host, stops it, lets it exit, fault, loop and ignore the stop, and starts it a hundred times. Nothing
 * is written anywhere: read-only driver, the internal flash only. No keys; about 5 s. The page: one row per step.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/pmu.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "munix/part.h"
#include "munix/res.h"
#include "munix/sysno.h"
#include "munix/svcmod.h"
#include "svcdemo.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_DRAW  2u
#define BIT_END   4u
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v) { char b[12]; l_str(l, con_dec(b, v, 0)); }

static struct k_task t_test, t_ui, t_host;
#define ROWS 12
static struct line rows[ROWS];
static uint8_t row_ok[ROWS];
static volatile unsigned nrows, npass, done;
static void step(int ok, const char *what, uint32_t a, const char *unit)
{
    struct line *l = &rows[nrows];
    l_init(l);
    l_str(l, ok ? "PASS " : "FAIL ");
    l_str(l, what);
    if (unit) { l_str(l, " "); l_dec(l, a); l_str(l, unit); }
    row_ok[nrows] = (uint8_t)ok;
    npass += ok ? 1u : 0u;
    nrows++;
    k_signal(&t_ui, BIT_DRAW);
}

/* ---- the host: what stays in the base for a service -------------------------------------------------------------- */
static struct k_endpoint host_ep;
static volatile uint32_t w_kind, w_arg, w_left, results, sum, last_count;
static void host_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&host_ep, &m, &tok) != K_OK) continue;
        uint32_t r = m.w[0] & SYS_REQ_MASK;
        m.w[0] = SYS_OK;
        if (r == SVCD_GET) {
            m.w[1] = w_left ? w_kind : SVCD_W_NONE;
            m.w[2] = w_kind == SVCD_W_SQUARE ? w_left : w_arg;
            if (w_left) w_left--;
        } else if (r == SVCD_PUT) {
            sum += m.w[1];
            last_count = m.w[2];
            results++;
        } else {
            m.w[0] = (uint32_t)SYS_EINVAL;
        }
        (void)k_reply(tok, &m);
    }
}

/* ---- the internal flash and its resource store, read-only -------------------------------------------------------- */
static struct sd_card iflash;
static struct res_store store;
static uint32_t sect[256] __attribute__((aligned(8)));
static int rd(void *ctx, uint32_t lba, uint32_t n, void *dst) { (void)ctx; return sd_read(&iflash, lba, n, dst); }
static int flash_up(void)
{
    static struct part_int0 pm;
    if (sd_identify(&iflash, MSHC_EMMC)) return -1;
    if (sd_set_width4(&iflash) == 0) sd_set_clock(&iflash, 24000000u);
    if (sd_read(&iflash, 64, 2, sect) ||
        !part_map_int0(&pm, (const uint8_t *)sect, (const uint8_t *)sect + 512, iflash.sectors)) return -2;
    uint32_t mark = PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu;           /* the slot the loader booted */
    return res_open(&store, rd, 0, mark == PMU_MARK_FW2 ? pm.fw2 : pm.fw1, sect);
}

/* ---- the steps --------------------------------------------------------------------------------------------------- */
static struct svcmod_slot slot = {
    .base = (uint8_t *)CFG_BUF_T26_SLOT_BASE, .size = CFG_BUF_T26_SLOT_SIZE, .guard = 64
};
static const struct svcmod_def demo = { "demo.svc", &slot, &host_ep, &t_test, BIT_END, 5 };
static const struct svcmod_def app = { "hello.mapp", &slot, &host_ep, &t_test, BIT_END, 5 };
static const struct svcmod_def none = { "none.svc", &slot, &host_ep, &t_test, BIT_END, 5 };
static struct svcmod mod, other;
static uint32_t ms(void) { return (uint32_t)(k_now() / MS); }
static uint32_t us_since(k_time_t t0) { return (uint32_t)((k_now() - t0) / K_TICKS_PER_US); }
static void work(uint32_t kind, uint32_t arg, uint32_t n)
{
    w_kind = kind;
    w_arg = arg;
    w_left = n;
    k_signal(&mod.task, SVCD_EV_WORK);
}
/* until it ended, limit in ms; 1 = ended. The end is signalled: the wait is for that, not a poll */
static int ended(uint32_t limit)
{
    uint32_t t0 = ms();
    for (;;) {
        int s = svcmod_tick(&mod, ms());
        if (s == SVCMOD_ENDED) return 1;
        if (s == SVCMOD_OFF || ms() - t0 > limit) return 0;
        uint32_t got;
        (void)k_wait(BIT_END, 5u * MS, &got);
    }
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    int e = flash_up();
    step(e == 0, "FLASH AND STORE", (uint32_t)store.count, " FILES");

    k_time_t t0 = k_now();
    e = svcmod_start(&mod, &demo, &store, sect);
    step(e == SVCMOD_OK, "START, IN", us_since(t0), " US");

    results = sum = 0;
    work(SVCD_W_SQUARE, 0, 10);                  /* 10^2 + 9^2 + .. + 1 = 385 */
    k_sleep(50u * MS);
    step(results == 10 && sum == 385 && last_count == 10, "WORK, SUM", sum, "");

    int a = svcmod_start(&other, &demo, &store, sect), b = svcmod_start(&mod, &demo, &store, sect);
    step(a == SVCMOD_EBUSY && b == SVCMOD_EBUSY && svcmod_tick(&mod, ms()) == SVCMOD_RUNS, "SLOT TAKEN: REFUSED", 0, 0);

    t0 = k_now();
    svcmod_stop(&mod, ms(), 200);
    e = ended(500);
    step(e && !mod.killed && mod.end == K_DEATH_EXIT && mod.task.exit_code == 7 && !slot.user,
         "STOP, IN", us_since(t0), " US");

    e = svcmod_start(&mod, &demo, &store, sect);
    results = 0;
    work(SVCD_W_SQUARE, 0, 1);
    k_sleep(20u * MS);
    a = results == 1 && last_count == 1;         /* its memory starts afresh */
    work(SVCD_W_EXIT, 42, 1);
    b = ended(500);
    step(e == SVCMOD_OK && a && b && mod.task.exit_code == 42,
         "FRESH AFTER A RESTART, EXIT", (uint32_t)mod.task.exit_code, "");

    e = svcmod_start(&mod, &demo, &store, sect);
    work(SVCD_W_FAULT, 0, 1);
    a = ended(500);
    step(e == SVCMOD_OK && a && mod.end == K_DEATH_FAULT && !slot.user, "A FAULT ENDS ONLY THE SERVICE", 0, 0);

    e = svcmod_start(&mod, &demo, &store, sect);
    work(SVCD_W_HANG, 0, 1);
    k_sleep(20u * MS);
    t0 = k_now();
    svcmod_stop(&mod, ms(), 200);
    a = ended(1000);
    step(e == SVCMOD_OK && a && mod.killed && mod.end == K_DEATH_KILLED,
         "A LOOP IS ENDED, IN", us_since(t0) / 1000u, " MS");

    e = svcmod_start(&mod, &demo, &store, sect);
    work(SVCD_W_DEAF, 0, 1);
    k_sleep(20u * MS);
    svcmod_stop(&mod, ms(), 100);
    a = ended(1000);
    step(e == SVCMOD_OK && a && mod.killed, "ONE THAT IGNORES THE STOP TOO", 0, 0);

    a = svcmod_start(&mod, &app, &store, sect);
    b = svcmod_start(&mod, &none, &store, sect);
    step(a == SVCMOD_EREFUSED && b == SVCMOD_ENOENT && !slot.user, "AN APP: REFUSED, NONE: NOT THERE", 0, 0);

    unsigned good = 0;
    uint32_t worst = 0;
    for (unsigned i = 0; i < 100; i++) {
        t0 = k_now();
        if (svcmod_start(&mod, &demo, &store, sect)) break;
        uint32_t us = us_since(t0);
        if (us > worst) worst = us;
        results = sum = last_count = 0;
        work(SVCD_W_SQUARE, 0, 3);
        for (uint32_t t = ms(); results != 3 && ms() - t < 200u; ) k_sleep(1u * MS);  /* the page may be drawn first */
        svcmod_stop(&mod, ms(), 200);
        if (!ended(500) || mod.killed || results != 3 || sum != 14 || last_count != 3) break;
        good++;
    }
    step(good == 100, "100 ROUNDS, LONGEST START", worst, " US");
    done = 1;
    k_signal(&t_ui, BIT_DRAW);
    for (;;) k_sleep(1000u * MS);
}

static void row(int y, const struct line *l, uint16_t fg) { con_text(20, y, l->s, fg, BLACK, 1); }
static void draw(void)
{
    struct line l;
    l_init(&l); l_str(&l, "T26 A SERVICE LOADED ON DEMAND"); row(14, &l, YELLOW);
    l_init(&l); l_str(&l, "READS THE INTERNAL FLASH, WRITES NOTHING"); row(24, &l, GREY);
    for (unsigned i = 0; i < nrows; i++) row((int)(40u + 12u * i), &rows[i], row_ok[i] ? GREEN : RED);
    if (done) {
        l_init(&l); l_str(&l, npass == nrows ? "PASS " : "FAIL ");
        l_dec(&l, npass); l_str(&l, " OF "); l_dec(&l, nrows);
        row(40 + 12 * ROWS + 6, &l, npass == nrows ? GREEN : RED);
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
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT | BIT_DRAW, 500u * MS, &got);
        struct input_event e;
        while (input_get(&e)) { }
        draw();
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static uint32_t s_host[256] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 11 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };
static const struct k_task_def host_def = { "host", host_entry, 0, s_host, 256, 12 };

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
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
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
    port_user_init();
    k_init();
    k_ep_init(&host_ep);
    k_task_create(&t_host, &host_def);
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

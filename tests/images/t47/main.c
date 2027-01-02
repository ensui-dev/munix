/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T47: how fast an app runs as plain native code, as checked native code and in the VM, at the two speeds the kernel uses (docs/t47.md).
 * By itself, see docs/autorun.md. The app is game/speed.c in all three forms: Snake with fixed moves, and a few small pieces. This
 * part starts them one after another, times the panel, and measures from a key press to the picture.
 * It writes its log to the internal flash, and nothing else.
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
#include "munix/appmem.h"
#include "munix/apprun.h"
#include "munix/appsrv_disp.h"
#include "munix/appsrv_input.h"
#include "munix/autorun.h"
#include "munix/confine.h"
#include "munix/disp.h"
#include "munix/inflash.h"
#include "munix/input.h"
#include "munix/kernel.h"
#include "munix/ksys.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/res.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"
#include "munix/rk_kport.h"
#include "munix/rk_mshc.h"
#include "munix/screen.h"
#include "munix/testlog.h"

#define VERSION 1u                               /* of what is measured: results of different versions aren't compared */
#define MS K_TICKS_PER_MS
#define BIT_END 1u
#define GUARD 64u
#define ARENA ((uint8_t *)CFG_BUF_T47_ARENA_BASE + GUARD)
#define ARENA_SIZE (CFG_BUF_T47_ARENA_SIZE - 2u * GUARD)
#define KEYS 20u
_Static_assert(CFG_BUF_T47_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

static uint32_t now_us(void) { return (uint32_t)(k_now() / K_TICKS_PER_US); }
static struct k_task t_test, t_srv;
static struct apprun app;
static struct appsrv srv;
static struct dispapp dispa;
static struct inapp ina;
static int failed;

/* ---- the log ---------------------------------------------------------------------------------------------------------------- */
static void log_msg(const char *s) { tl_note(s); }
/* an app's lines: kept in the system call, whose stack is short, and entered by the test's task */
#define LINES 8u
static char kept[LINES][41];
static volatile uint32_t nkept, nread;
static volatile uint8_t ready;
void k_sys_log_line(struct k_task *t, const char *s, uint32_t n)
{
    (void)t;
    char *b = kept[nkept % LINES];
    uint32_t k = 0;
    for (; k < n && k < sizeof kept[0] - 1u && s[k]; k++) b[k] = s[k] >= ' ' && s[k] <= '~' ? s[k] : '?';
    b[k] = 0;
    if (b[0] == 'R' && b[1] == 'E' && b[2] == 'A') { ready = 1; return; }
    nkept++;
}
static void enter(void)
{
    for (; nread != nkept; nread++) {
        if (nkept - nread > LINES) { nread = nkept - LINES; tl_note("LINES LOST"); }
        tl_note(kept[nread % LINES]);
    }
}

/* ---- the apps lie in this image, on the internal flash ------------------------------------------------------------------------ */
static int dma_ok(const void *p) { uintptr_t a = (uintptr_t)p; return a >= 0x03000000u && a < 0x03090000u; }
static uint32_t sect[128] __attribute__((aligned(8))), s_iblk[256] __attribute__((aligned(8)));
static const struct inflash_conf infl_conf = { .host = MSHC_EMMC, .dma_ok = dma_ok, .log = log_msg, .sect = sect };
static struct inflash infl = { .conf = &infl_conf };
static struct res_blob blob;
static int32_t load(void *ctx, void *dst, uint32_t max)
{
    (void)ctx;
    int32_t n = res_load(&infl.files, &blob, dst, max);
    return n >= 0 && res_verify(&blob, dst) ? RES_ECRC : n;
}

static uint8_t arena_own[(ARENA_SIZE + 1023u) / 1024u];
static struct appmem amem;
static void app_clear(void) { inapp_clear(&ina); disp_wait(); disp_fill(0, 0, DISP_W - 1, DISP_H - 1, 0); disp_flush(); disp_wait(); }
static uint32_t app_started(const struct app_image *img, struct k_task *t)
{
    uint32_t g = appsrv_grant(&srv, t, img->h.perms);
    appsrv_set_front(&srv, t);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, 0);
    static const struct mem_holder who[] = { [APPMEM_APP] = APPMEM_HOLDER_APP, [APPMEM_BASE] = { 0 } };
    appmem_start(&amem, img, t, arena_own, sizeof arena_own, who);
    return g;
}
static int served(void) { return srv.busy; }
static struct apprun_conf app_conf = {
    .vm = "wasmvm.mapp", .arena = ARENA, .arena_size = ARENA_SIZE, .guard = GUARD, .sect = sect, .w = DISP_W, .h = DISP_H,
    .prio = 5, .owner = &t_test, .owner_bits = BIT_END, .log = log_msg, .clear = app_clear, .started = app_started,
    .served = served, .written = rk_dma_writes, .bare = 1 };                /* only to compare with: a product never runs such apps */

static void fail(const char *what) { failed = 1; tl_note(what); }

/* from the press to the end of the transfer that shows it; looked at every 50 us */
static void keys(void)
{
    uint32_t lo = 0xFFFFFFFFu, hi = 0, sum = 0;
    for (uint32_t i = 0; i < KEYS; i++) {
        uint32_t done = dispa.page.flush_done, t = now_us(), d;
        inapp_push(&ina, APP_KEY_A, APP_IN_PRESS, 0, t / 1000u);
        do { k_sleep(50u * K_TICKS_PER_US); d = now_us() - t; } while (dispa.page.flush_done == done && d < 500000u);
        if (d >= 500000u) { fail("A KEY SHOWED NOTHING"); return; }
        if (d < lo) lo = d;
        if (d > hi) hi = d;
        sum += d;
        k_sleep(20u * MS + i * 37u * K_TICKS_PER_US);
    }
    tl_line("KEY TO PANEL US "); tl_dec(lo); tl_str(" "); tl_dec(sum / KEYS); tl_str(" "); tl_dec(hi); tl_end();
}

static void run(const char *title, const char *name, uint8_t kind)
{
    tl_note(title);
    if (res_find(&infl.files, name, &blob, sect)) { fail("NOT IN THE IMAGE"); return; }
    const struct apprun_src s = { .load = load, .allow = MAPP_P_DISPLAY | MAPP_P_INPUT, .size = blob.size, .vm = kind };
    uint32_t got = 0;
    ready = 0;
    if (apprun_start_from(&app, &s)) { fail("IT DIDN'T START"); return; }
    for (uint32_t ms = 0; !ready && ms < 40000u && !(got & BIT_END); ms += 10u) { (void)k_wait(BIT_END, 10u * MS, &got); enter(); }
    if (ready && !(got & BIT_END)) {
        k_sleep(20u * MS);
        keys();
        inapp_push(&ina, APP_KEY_B, APP_IN_PRESS, 0, now_us() / 1000u);
        (void)k_wait(BIT_END, 1000u * MS, &got);
    }
    enter();
    if (!(got & BIT_END)) { (void)apprun_kill(&app); (void)k_wait(BIT_END, 1000u * MS, &got); }
    if (!ready || app.task.death != K_DEATH_EXIT) fail("IT DIDN'T END WELL");
    apprun_closed(&app);
    appmem_end(&amem);
    appsrv_set_front(&srv, 0);
    dispapp_window(&dispa, 0, 0, DISP_W, DISP_H, 0);
}

/* the way to the panel alone: drawn into the frame buffer, then sent. The display sends at most one picture per panel period, so it is
   asked how long the transfer itself took */
static void panel(const char *name, int x1, int y1)
{
    uint32_t draw = 0xFFFFFFFFu, sent = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 6u; i++) {
        disp_wait();
        uint32_t t = now_us();
        disp_fill(0, 0, x1, y1, i & 1u ? 0xFFFFu : 0x001Fu);
        uint32_t d = now_us() - t;
        if (d < draw) draw = d;
        disp_flush();
        disp_wait();
        struct disp_stats st;
        disp_get_stats(&st);
        if (st.last_us < sent) sent = st.last_us;
    }
    tl_line(name); tl_str(" DRAWN "); tl_dec(draw); tl_str(" SENT "); tl_dec(sent); tl_str(" US"); tl_end();
}

static uint32_t s_test[1024] __attribute__((aligned(8))), s_srv[640] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    screen_start((uint16_t *)CFG_BUF_T47_FB_BASE, 0, 13);
    disp_text(40, 100, "APP SPEED", 0xFFFFu, 0, 3);
    disp_flush();
    disp_wait();
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    mshc_use_dma_for(MSHC_EMMC, 2);
    mshc_sleep_while_waiting(1);
    tl_line("VERSION "); tl_dec(VERSION); tl_str(", ARENA "); tl_hex((uint32_t)(uintptr_t)ARENA, 8); tl_str(", FB "); tl_hex(CFG_BUF_T47_FB_BASE, 8); tl_end();
    if (inflash_up(&infl, s_iblk, 256, 12) || inflash_slot(&infl, (PMU_REG(PMU_SYS_REG(3)) & 0xFFFFu) == PMU_MARK_FW2)) fail("NO FILES IN THE IMAGE");
    app_conf.files = &infl.files;
    app.conf = &app_conf;
    k_confine_arena((uintptr_t)ARENA, ARENA_SIZE);
    for (uint32_t s = 0; s < 2u && !failed; s++) {
        autorun_step(1u + 4u * s);
        if (s) {
            (void)rk_clk_core_div(4, 1);         /* as the kernel's slow step: 50 MHz */
            input_set_core_hz(rk_clk_sys_hz());
            k_sleep(5u * MS);
        }
        tl_line("==== AT "); tl_dec(rk_clk_sys_hz() / 1000000u); tl_str(" MHZ, CLKSEL0 "); tl_hex(CRU_REG(CRU_CLKSEL_CON(0)), 8); tl_end();
        panel("FULL", DISP_W - 1, DISP_H - 1);
        panel("CELL", 9, 9);
        autorun_step(2u + 4u * s);
        run("-- NATIVE", "native.mapp", APPRUN_BARE);
        autorun_step(3u + 4u * s);
        run("-- CHECKED", "safe.mapp", APPRUN_CONFINED);
        autorun_step(4u + 4u * s);
        run("-- VM", "vm.mapp", APPRUN_VM);
    }
    autorun_end(!failed, failed ? "A PART DIDN'T WORK" : "ALL PARTS MEASURED");
    for (;;) k_sleep(1000u * MS);
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };
static const struct k_task_def srv_def = { "srv", appsrv_task, &srv, s_srv, 640, 14 };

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
    (void)autorun_open("T47", 120000u);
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
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    (void)rk_clk_set(&c200, 0);
    k_init();
    port_user_init();
    appsrv_init(&srv);
    dispapp_init(&dispa, &srv, APP_FB_COLUMNS_RTL, 0x30335041u /* "AP30" */, 0, 0);
    inapp_init(&ina, &srv);
    if (!autorun_start()) {
        k_task_create(&t_test, &test_def);
        k_task_create(&t_srv, &srv_def);
    }
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(rk_clk_sys_hz(), 24, &tm, &t_test, 0x80u);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * M10a: user tasks (specs architecture.md § 4.6, § 5.3-5.5; M10 part 1). A test app built into the image runs as
 * an unprivileged user task with its own region (an 8 KiB arena in SYSRAM0) and reaches the system only through
 * syscalls; one of 13 modes picks what it does, most of them crashes. The system must survive every one: a
 * high-priority heartbeat task and the UI keep running, the hardware watchdog keeps being kicked (also while the
 * app hogs the CPU), and the app can be started again after each.
 *
 * Tasks: beat (prio 20, privileged, 10 ms heartbeat), echo (prio 15, the service the app calls through its
 * capability 0), ui (prio 10), app (prio 5, user), idle. Keys: Up / Down pick a mode, A runs it, B kills the app
 * (the stand-in for the kill chord), Play runs every mode in turn (a mode still running after 2 s is killed),
 * Function: page.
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
#include "munix/ksys.h"
#include "munix/port.h"
#include "munix/port_user.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "m10a.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_APP_END 2u

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x4D313041u                /* "M10A" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_M10A_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }

/* ---- lines and log ------------------------------------------------------------------- */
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
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_to(struct line *l, int col) { while (l->n < col && l->n < LINE_CH) l_str(l, " "); }

#define LOG_N 22u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static void log_line(struct line *l)
{
    uint32_t c = port_crit_enter();
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
    port_crit_exit(c);
}

/* SYS_LOG lines from the app (the text is in its region, checked by the kernel) */
void k_sys_log_line(struct k_task *t, const char *text, uint32_t len)
{
    (void)t;
    struct line l;
    l_init(&l);
    l_str(&l, "APP: ");
    for (uint32_t i = 0; i < len && l.n < LINE_CH; i++) {
        char ch = text[i];
        l.s[l.n++] = ch >= ' ' && ch <= 'Z' ? ch : '?';
    }
    l.s[l.n] = 0;
    log_line(&l);
}

/* ---- tasks -------------------------------------------------------------------------- */
static struct k_task t_beat, t_echo, t_ui, t_app;
static volatile uint32_t beats, beat_late_max_us;
volatile uint32_t m10a_victim = 0x11111111u;

static void beat_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 200u * MS);
    k_time_t next = k_now() + 10u * MS;
    for (;;) {
        k_time_t now = k_now();
        if (now < next)
            k_sleep((uint32_t)(next - now));
        now = k_now();
        uint32_t late = (uint32_t)((now - next) / K_TICKS_PER_US);
        if (late > beat_late_max_us) beat_late_max_us = late;
        next += 10u * MS;
        beats++;
        k_wd_checkin();
    }
}

static struct k_endpoint ep_echo;
static volatile uint32_t echo_calls;
static void echo_entry(void *arg)
{
    (void)arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&ep_echo, &m, &tok) != K_OK)
            continue;
        for (unsigned i = 0; i < K_MSG_WORDS; i++)
            m.w[i]++;
        echo_calls++;
        (void)k_reply(tok, &m);
    }
}

/* the app's arena: the region its syscalls may point into; its stack lies inside, above a 1 KiB gap the stack
   test overruns into */
#define ARENA ((uint32_t *)CFG_BUF_M10A_ARENA_BASE)
#define ARENA_SIZE CFG_BUF_M10A_ARENA_SIZE
#define APP_STACK_WORDS 1008u
#define APP_STACK (ARENA + (ARENA_SIZE / 4u - 16u - APP_STACK_WORDS))
uint32_t *const m10a_stack_low = APP_STACK;
uint32_t *const m10a_stack_end = APP_STACK + APP_STACK_WORDS;
static const char *const mode_name[M_COUNT] = {
    "RUN (LOG, IPC, SLEEP)", "WRITE NVIC", "UNDEFINED INSTR", "BX TO ARM STATE", "DIVIDE BY ZERO",
    "STACK OVERRUN", "HANG (KILL)", "CPSID + HANG (KILL)", "BAD SYSCALL ARGS", "SVC #1 FROM APP",
    "WRITE SYSTICK", "EXIT 7", "WRITE KERNEL DATA",
    "ANSWER UNDER CALL", "CALL OFF THE STACK", "CALL IN AN IT BLOCK",
    "RETURN FROM ENTRY", "CALL 1 WORD PAST END", "CALL AT LOW END" };
static const char *const expect[M_COUNT] = {
    "EXIT 0", "FAULT", "FAULT", "FAULT", "FAULT", "STACK", "KILLED", "KILLED", "EXIT 0", "SYSCALL", "FAULT",
    "EXIT 7", "EXIT 0", "EXIT 0", "STACK", "EXIT 0", "FAULT", "STACK", "STACK" };
struct result { uint8_t done, death; int32_t code; uint32_t pc, info; uint32_t beats_during; uint8_t ok; };
static struct result res[M_COUNT];
static volatile int app_mode = -1, app_running;
static volatile uint32_t runs, beats_at_start;

static int start_app(int mode)
{
    for (uint32_t i = 0; i < ARENA_SIZE / 4u; i++)
        ARENA[i] = 0;
    struct k_task_def d = {
        .name = "app", .entry = m10a_app, .arg = (void *)(uintptr_t)mode,
        .stack = APP_STACK, .stack_words = APP_STACK_WORDS, .prio = 5,
    };
    struct k_user_def u = { .region_base = (uintptr_t)ARENA, .region_size = ARENA_SIZE, .owner = &t_ui,
                            .owner_bits = BIT_APP_END };
    m10a_victim = 0x11111111u;
    if (!k_task_create_user(&t_app, &d, &u))
        return -1;
    (void)k_cap_grant(&t_app, 0, &ep_echo);
    app_mode = mode;
    app_running = 1;
    beats_at_start = beats;
    runs++;
    struct line l; l_init(&l); l_str(&l, "START "); l_dec(&l, (uint32_t)mode, 1); l_str(&l, " "); l_str(&l, mode_name[mode]);
    log_line(&l);
    return 0;
}

static const char *death_name(uint8_t d)
{
    static const char *const n[] = { "-", "EXIT", "FAULT", "STACK", "KILLED", "SYSCALL" };
    return d < 6u ? n[d] : "?";
}

/* the CFSR bits that name the cause (ARMv7-M B3.2.15) */
static void l_cfsr(struct line *l, uint32_t c)
{
    static const struct { uint32_t bit; const char *n; } b[] = {
        { 1u << 0, "IACCVIOL" }, { 1u << 1, "DACCVIOL" }, { 1u << 8, "IBUSERR" }, { 1u << 9, "PRECISERR" },
        { 1u << 10, "IMPRECISERR" }, { 1u << 12, "STKERR" }, { 1u << 16, "UNDEFINSTR" }, { 1u << 17, "INVSTATE" },
        { 1u << 18, "INVPC" }, { 1u << 19, "NOCP" }, { 1u << 24, "UNALIGNED" }, { 1u << 25, "DIVBYZERO" },
    };
    for (unsigned i = 0; i < sizeof b / sizeof b[0]; i++)
        if (c & b[i].bit) { l_str(l, " "); l_str(l, b[i].n); }
}

static void app_ended(void)
{
    if (app_mode < 0)
        return;
    struct result *r = &res[app_mode];
    r->done = 1;
    r->death = t_app.death;
    r->code = t_app.exit_code;
    r->pc = t_app.fault_pc;
    r->info = t_app.fault_info;
    r->beats_during = beats - beats_at_start;
    struct line l; l_init(&l);
    l_str(&l, death_name(r->death));
    if (r->death == K_DEATH_EXIT) { l_str(&l, " "); l_dec(&l, (uint32_t)r->code, 1); }
    /* "FAULT" only matches an expected fault; the exit code must match too */
    r->ok = 0;
    if (r->death == K_DEATH_EXIT) {
        struct line x; l_init(&x); l_str(&x, "EXIT "); l_dec(&x, (uint32_t)r->code, 1);
        int same = 1;
        for (int i = 0; expect[app_mode][i] || x.s[i]; i++) if (expect[app_mode][i] != x.s[i]) { same = 0; break; }
        r->ok = (uint8_t)same;
    } else {
        int same = 1;
        const char *e = expect[app_mode], *g = death_name(r->death);
        for (int i = 0; e[i] || g[i]; i++) if (e[i] != g[i]) { same = 0; break; }
        r->ok = (uint8_t)same;
    }
    if (app_mode == M_KWRITE)
        r->ok = r->ok && m10a_victim == 0x22222222u;           /* the known limit: the write went through */
    app_running = 0;
    l_init(&l); l_str(&l, "END "); l_dec(&l, (uint32_t)app_mode, 1); l_str(&l, ": "); l_str(&l, death_name(r->death));
    if (r->death == K_DEATH_EXIT) { l_str(&l, " "); l_dec(&l, (uint32_t)r->code, 1); }
    if (r->death == K_DEATH_FAULT) { l_str(&l, " PC "); l_hex(&l, r->pc, 8); l_cfsr(&l, r->info); }
    log_line(&l);
}

/* ---- drawing ------------------------------------------------------------------------------------- */
#define CORNER_R 62
static int isqrt(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }
static int inset(int y)
{
    int d = y < PANEL_H / 2 ? y : PANEL_H - 1 - (y + 7);
    if (d >= CORNER_R) return 1;
    int dy = CORNER_R - d;
    return CORNER_R - isqrt(CORNER_R * CORNER_R - dy * dy) + 1;
}
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    int x = inset(row_y), max = (PANEL_W - 2 * x) / 6;
    l_pad(l);
    if (max < LINE_CH) l->s[max] = 0;
    con_text(x, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
}
static void row_s(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

static int page, sel;
static volatile int run_all = -1;               /* next mode of a Play run, -1 = off */
static uint32_t all_t0;

static void draw(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    l_init(&l); l_str(&l, "M10A USER TASKS  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1); l_str(&l, "/2  FN: PAGE");
    row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " BEATS "); l_dec(&l, beats, 1); l_str(&l, " LATE ");
    l_dec(&l, beat_late_max_us, 1); l_str(&l, "US");
    row(&l, prev_code ? RED : GREEN);
    if (page == 1) {
        row_s("LOG:", CYAN);
        for (uint32_t i = log_head > LOG_N ? log_head - LOG_N : 0; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
        return;
    }
    l_init(&l); l_str(&l, "APP ");
    if (app_running) { l_str(&l, "RUNNING: "); l_str(&l, mode_name[app_mode]); }
    else l_str(&l, "STOPPED");
    l_str(&l, "  RUNS "); l_dec(&l, runs, 1); row(&l, app_running ? YELLOW : WHITE);
    l_init(&l); l_str(&l, "MODE"); l_to(&l, 24); l_str(&l, "EXPECT"); l_to(&l, 32); l_str(&l, "GOT"); row(&l, CYAN);
    unsigned pass = 0, done = 0;
    for (int m = 0; m < M_COUNT; m++) {
        const struct result *r = &res[m];
        l_init(&l); l_str(&l, m == sel ? ">" : " "); l_dec(&l, (uint32_t)m, 2); l_str(&l, " "); l_str(&l, mode_name[m]);
        l_to(&l, 24); l_str(&l, expect[m]); l_to(&l, 32);
        if (r->done) {
            l_str(&l, death_name(r->death));
            if (r->death == K_DEATH_EXIT) { l_str(&l, " "); l_dec(&l, (uint32_t)r->code, 1); }
            done++;
            pass += r->ok;
        } else {
            l_str(&l, "-");
        }
        row(&l, !r->done ? GREY : r->ok ? GREEN : RED);
    }
    l_init(&l); l_str(&l, "PASS "); l_dec(&l, pass, 1); l_str(&l, " OF "); l_dec(&l, done, 1);
    l_str(&l, "  VICTIM "); l_hex(&l, m10a_victim, 8); l_str(&l, run_all >= 0 ? "  ALL..." : "");
    row(&l, done && pass == done ? GREEN : WHITE);
    row_s("UP/DN MODE  A RUN  B KILL  PLAY ALL", GREY);
}

static void ui_entry(void *arg)
{
    (void)arg;
    k_wd_register(k_self(), 2000u * MS);
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_INPUT | BIT_APP_END, 250u * MS, &got);
        k_wd_checkin();
        if (got & BIT_APP_END)
            app_ended();
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_SELECT) page = (page + 1) % 2;
            if (e.key == KEY_UP) sel = (sel + M_COUNT - 1) % M_COUNT;
            if (e.key == KEY_DOWN) sel = (sel + 1) % M_COUNT;
            if (e.key == KEY_A && !app_running) (void)start_app(sel);
            if (e.key == KEY_B && app_running) {
                int r = k_task_kill(&t_app);
                struct line l; l_init(&l); l_str(&l, "KILL KEY: "); l_str(&l, r == K_OK ? "OK" : "REFUSED"); log_line(&l);
            }
            if (e.key == KEY_START && !app_running && run_all < 0) run_all = 0;
        }
        uint32_t t = (uint32_t)(k_now() / MS);
        /* Play: every mode in turn; one still running after 2 s is killed (the kill chord's job) */
        if (run_all >= 0) {
            if (!app_running) {
                if (run_all >= M_COUNT) run_all = -1;
                else { (void)start_app(run_all); run_all++; all_t0 = t; }
            } else if (t - all_t0 >= 2000u) {
                (void)k_task_kill(&t_app);
                log_line(&(struct line){ "RUN ALL: KILLED AFTER 2 S", 25 });
            }
        }
        if (t - last >= 200u) {
            draw();
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_beat[256] __attribute__((aligned(8)));
static uint32_t s_echo[256] __attribute__((aligned(8)));
static uint32_t s_ui[1024] __attribute__((aligned(8)));
static const struct k_task_def beat_def = { "beat", beat_entry, 0, s_beat, 256, 20 };
static const struct k_task_def echo_def = { "echo", echo_entry, 0, s_echo, 256, 15 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };

void rk_irq8_handler(void)
{
    record(0x10);                               /* watchdog pre-warning: the next timeout resets */
    REG32(NVIC_ICER(0)) = 1u << 8;
}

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
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO1, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    cru_reset(RST_GPIO1, 0);
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
    }
    persist->magic = PERSIST_MAGIC;
    persist->code = 0;
    persist->phase = 0;

    rk_kport_time_init();
    port_user_init();
    k_init();
    k_ep_init(&ep_echo);
    k_task_create(&t_beat, &beat_def);
    k_task_create(&t_echo, &echo_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    REG8(NVIC_IPR_BYTE(8)) = 0x00u;
    REG32(NVIC_ICPR(0)) = 1u << 8;
    REG32(NVIC_ISER(0)) = 1u << 8;
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

/* a fault that is not a user task's own (fault_user_hook said no): record and reset */
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return;
    record(0x20u | (ipsr & 15u));
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    record(0x30u | ((ipsr - 16u) & 15u));
    cpu_system_reset();
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T46: what single instructions cost on core A at 48 and 200 MHz, a second set after T46 (docs/t46.md). By itself, see docs/autorun.md.
 *   1  31 bodies of one to six instructions, 8 copies in a loop, against the same loop of NOPs (rows.S)
 *   2  three short loops with a branch back in every round
 *   3  one frame of FLAC, decoded by the player's own decoder: a real piece of code, to check a model with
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
#include "munix/coreb_module.h"
#include "munix/crc32.h"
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
#define LOOPS 3u

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

typedef uint32_t timed(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
timed t46_nop, t46_l0, t46_l1, t46_l2;
#define ROW(n, name, bank) timed t46_r##n;
#include "rows.h"
#undef ROW
static const struct { const char *name; timed *fn; uint8_t bank; } rows[] = {
#define ROW(n, name, bank) { name, t46_r##n, bank },
#include "rows.h"
#undef ROW
};
#define ROWS (sizeof rows / sizeof rows[0])
uint32_t t46_word;
extern const struct coreb_module coreb_module_entry;   /* coreb/modules/flac/flac.c, built for this core too */
#include "frame.h"

static uint32_t cyc[SETS][ROWS], loop[SETS][LOOPS], flac_c[SETS], clk[SETS][4], word;
static uint32_t set_hz[SETS] = { 48000000u, 0 };
static int failed;

static uint32_t best(timed *fn, unsigned bank)
{
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 5; k++) {
        uint32_t t = fn(bank ? CFG_BUF_T46_S1_BASE : (uint32_t)(uintptr_t)&word, ITERS, TIMER1_CUR, 3u);
        if (t < b) b = t;
    }
    return b;
}
/* hundredths of a cycle for one of n */
static uint32_t c100(uint32_t ticks, uint32_t n) { return (uint32_t)(((uint64_t)ticks * rk_clk_sys_hz() * 100u / 24000000u + n / 2u) / n); }

/* ---- the decoder: its input is the frame in memory, and it computes its filters itself (no accelerator) */
static uint32_t at;
static uint32_t f_read(void *dst, uint32_t n)
{
    const uint8_t *s = (const uint8_t *)frame_flac + at;
    uint8_t *d = dst;
    if (n > FRAME_BYTES - at) n = FRAME_BYTES - at;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
    at += n;
    return n;
}
static uint32_t f_skip(uint32_t n) { if (n > FRAME_BYTES - at) n = FRAME_BYTES - at; at += n; return n; }
static uint32_t f_pos(void) { return at; }
static uint32_t f_size(void) { return FRAME_BYTES; }
static void f_log(const char *s) { (void)s; }
static uint32_t f_us(void) { return 0; }
static uint32_t f_accel(uint32_t what, uint32_t arg) { (void)what; (void)arg; return 0; }    /* COREB_ACC_CPU */
static int f_lpc(int32_t *s, uint32_t n, const int32_t *q, unsigned order, unsigned shift) { (void)s; (void)n; (void)q; (void)order; (void)shift; return HIFI_REFUSED; }
static uint32_t f_no(void) { return 0; }
static uint32_t f_at(uint32_t off, void *dst, uint32_t n) { (void)off; (void)dst; (void)n; return 0; }
static const struct coreb_svc svc = { .abi = COREB_MOD_ABI, .read = f_read, .skip = f_skip, .pos = f_pos, .log = f_log, .time_us = f_us,
                                      .size = f_size, .hifi_lpc = f_lpc, .accel = f_accel, .continues = f_no, .read_at = f_at };
static int32_t pcm[2u * 32u];
/* the call that decodes the whole frame and hands out its first 32 samples; the rest only to check it. In hundreds of cycles */
static uint32_t run_flac(void)
{
    const struct coreb_module *m = &coreb_module_entry;
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        struct coreb_stream_info in;
        at = 0;
        if (m->open(&svc, &in)) { failed = 1; return 0; }
        uint32_t c = port_crit_enter(), t0 = REG32(TIMER1_CUR);
        int n = m->decode(pcm, 32);
        cpu_dsb();
        uint32_t t = t0 - REG32(TIMER1_CUR), crc = 0, got = 0;
        port_crit_exit(c);
        for (; n > 0 && got < FRAME_N; n = m->decode(pcm, 32)) {
            crc = munix_crc32(crc, pcm, (uint32_t)n * 8u);
            got += (uint32_t)n;
            if (got >= FRAME_N) break;
        }
        m->close();
        if (got != FRAME_N || crc != FRAME_CRC) { failed = 1; return 0; }
        port_wd_kick();
        if (t < b) b = t;
    }
    return c100(b, 10000u);
}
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
static uint32_t v_flac(unsigned s, unsigned i) { (void)i; return flac_c[s]; }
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
        clk[s][0] = CRU_REG(CRU_CLKSEL_CON(0));
        clk[s][1] = CRU_REG(CRU_APLL_CON0);
        clk[s][2] = CRU_REG(CRU_APLL_CON1);
        clk[s][3] = CRU_REG(CRU_MODE_CON);
        uint32_t base = best(t46_nop, 0);
        for (unsigned i = 0; i < ROWS; i++) {
            uint32_t t = best(rows[i].fn, rows[i].bank);
            cyc[s][i] = 100u + c100(t > base ? t - base : 0, ITERS * 8u);   /* (a NOP is a cycle) */
            port_wd_kick();
        }
        autorun_step(2u + 3u * s);
        static timed *const lf[LOOPS] = { t46_l0, t46_l1, t46_l2 };
        for (unsigned i = 0; i < LOOPS; i++) loop[s][i] = c100(best(lf[i], 1), ITERS);
        autorun_step(3u + 3u * s);
        flac_c[s] = run_flac();
        k_sleep(1200u * MS);                      /* (no automated image is done in less than 4 s: docs/autorun.md) */
    }
    tl_note("CYCLES X 100, AT MHZ:");
    out("", v_hz, 0);
    tl_note("1 ONE COPY OF THE INSTRUCTIONS");
    for (unsigned i = 0; i < ROWS; i++) out(rows[i].name, v_row, i);
    tl_note("2 A LOOP IN BANK 1, ONE ROUND");
    static const char *const ln[LOOPS] = { "SUBS BNE", "STR SUBS BNE", "LDR STR SUBS BNE" };
    for (unsigned i = 0; i < LOOPS; i++) out(ln[i], v_loop, i);
    tl_note("3 ONE FLAC FRAME, CYCLES / 100");
    out("DECODED", v_flac, 0);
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
    (void)autorun_open("T46", 60000u);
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

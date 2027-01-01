/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T38: what ap30emu still guesses about the chip, in one image that runs by itself. docs/t38.md.
 *   A  the registers as the boot loader leaves them, read before anything else; twice, as part C starts the chip again
 *   C  how long the boot loader takes: a timer read right before a reset and first thing after it
 *   D  core B: how late do a bus fault and a watchpoint arrive?
 *   N  eight short instruction sequences at 48 and 200 MHz
 *   B  card reads after pauses
 * It reads the card and never writes it. It writes its log to the internal flash, in the test logs' own place.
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
#include "rknanod/saradc.h"
#include "rknanod/timer.h"
#include "rknanod/uart.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/rk_dmac.h"
#include "munix/rk_mshc.h"
#include "munix/rk_vop.h"
#include "munix/sdcard.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define UART1(r) (RK_UART1_BASE + (r))
#define UART_SFE 0x98u                           /* shadow of the FIFO enable */

/* ---- kept over a reset ------------------------------------------------------------------------------------------------ */
enum { ST_NEW, ST_LOADER, ST_COREB, ST_ROWS, ST_CARD, ST_SAVE, ST_DONE };
#define MAGIC 0x54333831u                        /* "T381" */
struct start { uint32_t usr, lsr, iir, sfe, reg3, clksel7, clksel10, sar, gates[3], timer[2][2], iomux[3][4], pull[3][4]; };
struct persist { uint32_t magic, stage, ticks[2], odd_pc, odd_cfsr; struct start first; };
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T38_PERSIST_BASE;
_Static_assert(sizeof(struct persist) <= CFG_BUF_T38_PERSIST_SIZE, "persist");
static struct start st;
static uint32_t bad;                             /* anything that isn't a plain result */

static void stage(uint32_t s) { pers->stage = s; cpu_dsb(); }
static void restart(void) { cpu_dsb(); cpu_system_reset(); for (;;) { } }

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return; (void)ipsr;
    pers->odd_pc = frame[FRAME_PC];
    pers->odd_cfsr = REG32(SCB_CFSR);
    restart();
}
void irq_unexpected(uint32_t ipsr)
{
    pers->odd_pc = 0xFFFF0000u | ipsr;
    restart();
}

/* ---- A: the start state ------------------------------------------------------------------------------------------------ */
static void look(struct start *s)
{
    /* the UART first: it may still be sending the boot loader's last line */
    s->usr = REG32(UART1(UART_USR));
    s->lsr = REG32(UART1(UART_LSR));
    s->iir = REG32(UART1(UART_IIR));
    s->sfe = REG32(UART1(UART_SFE));
    for (unsigned i = 0; i < 2; i++) { s->timer[i][0] = REG32(TIMER_CH(i) + TIMER_CUR0); s->timer[i][1] = REG32(TIMER_CH(i) + TIMER_CTRL); }
    s->reg3 = PMU_REG(PMU_SYS_REG(3));
    s->clksel7 = CRU_REG(CRU_CLKSEL_CON(7));
    s->clksel10 = CRU_REG(CRU_CLKSEL_CON(10));
    s->gates[0] = CRU_REG(CRU_CLKGATE_CON(1));
    s->gates[1] = CRU_REG(CRU_CLKGATE_CON(8));
    s->gates[2] = CRU_REG(CRU_CLKGATE_CON(9));
    s->sar = REG32(RK_SARADC_BASE + SARADC_CTRL);
    for (unsigned b = 0; b < 3; b++)
        for (unsigned p = 0; p < 4; p++) { s->iomux[b][p] = GRF_REG(GRF_IOMUX(b, p)); s->pull[b][p] = GRF_REG(GRF_PULL(b, p)); }
}
static void four(const char *name, unsigned bank, const volatile uint32_t *w, unsigned digits)
{
    tl_line(name);
    tl_dec(bank);
    for (unsigned p = 0; p < 4; p++) { tl_str(" "); tl_hex(w[p], digits); }
    tl_end();
}
static void show(const volatile struct start *s, const char *when)
{
    tl_note(when);
    tl_line("UART1 USR "); tl_hex(s->usr, 8); tl_str(" LSR "); tl_hex(s->lsr, 8); tl_end();
    tl_line("UART1 IIR "); tl_hex(s->iir, 8); tl_str(" SFE "); tl_hex(s->sfe, 8); tl_end();
    tl_line("SYS_REG3 "); tl_hex(s->reg3, 8); tl_str(" SARADC "); tl_hex(s->sar, 8); tl_end();
    tl_line("CLKSEL7 "); tl_hex(s->clksel7, 8); tl_str(" SEL10 "); tl_hex(s->clksel10, 8); tl_end();
    tl_line("GATES 1,8,9 "); for (unsigned i = 0; i < 3; i++) { tl_hex(s->gates[i], 4); tl_str(" "); } tl_end();
    for (unsigned i = 0; i < 2; i++) { tl_line("TIMER "); tl_dec(i); tl_str(" NOW "); tl_hex(s->timer[i][0], 8); tl_str(" CTRL "); tl_hex(s->timer[i][1], 2); tl_end(); }
    for (unsigned b = 0; b < 3; b++) four("IOMUX ", b, s->iomux[b], 4);
    for (unsigned b = 0; b < 3; b++) four("PULL  ", b, s->pull[b], 4);
}
static int differs(const volatile struct start *a, const volatile struct start *b)
{
    for (unsigned i = 0; i < 12; i++) if (a->iomux[i / 4][i % 4] != b->iomux[i / 4][i % 4] || a->pull[i / 4][i % 4] != b->pull[i / 4][i % 4]) return 1;
    for (unsigned i = 0; i < 3; i++) if (a->gates[i] != b->gates[i]) return 1;
    return a->usr != b->usr || a->lsr != b->lsr || a->iir != b->iir || a->sfe != b->sfe || a->reg3 != b->reg3 || a->clksel7 != b->clksel7 ||
           a->clksel10 != b->clksel10 || a->sar != b->sar;
}

/* ---- C: the boot loader's time ------------------------------------------------------------------------------------------ */
static void loader_go(void)
{
    rk_kport_time_init();                        /* channel 1 counts down from all ones */
    REG32(TIMER_CH(0) + TIMER_LOAD0) = 0xFFFFFFFFu;
    REG32(TIMER_CH(0) + TIMER_LOAD1) = 0xFFFFFFFFu;
    REG32(TIMER_CH(0) + TIMER_CTRL) = TIMER_CTRL_EN;
    cpu_dsb();
    for (volatile unsigned i = 0; i < 1000u; i++) { }
    stage(ST_LOADER);
    pers->ticks[0] = REG32(TIMER_CH(0) + TIMER_CUR0);
    pers->ticks[1] = REG32(TIMER_CH(1) + TIMER_CUR0);
    restart();
}
static void loader_back(void)
{
    for (unsigned i = 0; i < 2; i++) {
        uint32_t d = pers->ticks[i] - st.timer[i][0];
        tl_line("RESET TO START, TIMER "); tl_dec(i); tl_str(" ");
        if (!(st.timer[i][1] & TIMER_CTRL_EN) || st.timer[i][0] > pers->ticks[i]) { tl_str("DIDN'T RUN ON"); }
        else { tl_dec(d / 24u); tl_str(" US"); }
        tl_end();
    }
}

/* ---- D: core B ---------------------------------------------------------------------------------------------------------- */
extern const uint32_t t38_coreb[], t38_coreb_end[], t38_coreb_at[];
static void core_b(void)
{
    static const char *const name[7] = { "STORE, NO BUFFER", "STORE, ADDS", "STORE, SDIV", "LOAD", "WATCH, ADDS", "WATCH, SDIV", "NOT WATCHED" };
    uint32_t t, hz;
    rk_mbox_init();
    if (rk_coreb_power_on(10u * MS, &t)) { tl_note("CORE B: NO POWER"); bad++; return; }
    hz = rk_coreb_set_clock(48000000u);
    volatile uint32_t *d = (volatile uint32_t *)COREB_EXEC_ADDR, *r = (volatile uint32_t *)0x01021000u;
    unsigned n = (unsigned)(t38_coreb_end - t38_coreb);
    for (unsigned i = 0; i < n; i++) d[i] = t38_coreb[i];
    for (unsigned i = 0; i < 64u; i++) r[i] = 0;
    cpu_dsb();
    rk_coreb_release();
    k_sleep(20u * MS);
    uint32_t hw = rk_coreb_hw_status();
    rk_coreb_hold();
    tl_line("CORE B AT "); tl_dec(hz / 1000000u); tl_str(" MHZ, ACTLR "); tl_hex(r[56], 2); tl_str(" DWT "); tl_hex(r[57], 8); tl_end();
    tl_line("CORE B CPUID "); tl_hex(r[58], 8); tl_str(r[59] == 0x600D600Du ? " ALL DONE" : " STOPPED EARLY, HW "); if (r[59] != 0x600D600Du) { tl_hex(hw, 1); bad++; } tl_end();
    for (unsigned i = 0; i < 7; i++) {
        volatile uint32_t *q = r + 8u * i;
        uint32_t pc = q[0] ? q[1] : q[5], off = pc - t38_coreb_at[i];
        tl_line(name[i]); tl_str(": ");
        if (!q[7]) tl_str("NEVER CAME BACK");
        else if (!q[0] && !q[4]) tl_str("QUIET");
        else {
            tl_str(q[0] ? q[2] & CFSR_BFSR_IMPRECISERR ? "LATE +" : "AT ONCE +" : "SEEN +");
            tl_dec(!off ? 0 : i == 2u || i == 5u ? (off - 2u) / 4u + 1u : off / 2u);
            tl_str(" "); tl_hex(q[0] ? q[2] : q[6], 4);
            if (q[0] + q[4] > 1u) { tl_str(" X"); tl_dec(q[0] + q[4]); }
        }
        tl_end();
    }
    (void)rk_coreb_power_off(10u * MS, &t);
}

/* ---- N: the instruction rows ---------------------------------------------------------------------------------------------- */
typedef uint32_t (*row_fn)(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
uint32_t t38_nop(uint32_t, uint32_t, uint32_t, uint32_t), t38_n1(uint32_t, uint32_t, uint32_t, uint32_t), t38_n2(uint32_t, uint32_t, uint32_t, uint32_t),
         t38_n3(uint32_t, uint32_t, uint32_t, uint32_t), t38_n4(uint32_t, uint32_t, uint32_t, uint32_t), t38_n5(uint32_t, uint32_t, uint32_t, uint32_t),
         t38_n6(uint32_t, uint32_t, uint32_t, uint32_t), t38_n7(uint32_t, uint32_t, uint32_t, uint32_t), t38_n8(uint32_t, uint32_t, uint32_t, uint32_t);
static uint32_t target = 3;
static uint32_t cyc100[2][8];
static uint32_t best(row_fn f)
{
    uint32_t b = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) { uint32_t t = f((uint32_t)(uintptr_t)&target, 2000u, TIMER_CH(1) + TIMER_CUR0, 3u); if (t < b) b = t; }
    return b;
}
static void rows(unsigned set)
{
    static const row_fn f[8] = { t38_n1, t38_n2, t38_n3, t38_n4, t38_n5, t38_n6, t38_n7, t38_n8 };
    uint32_t hz = rk_clk_sys_hz(), nop = best(t38_nop);
    for (unsigned i = 0; i < 8; i++)
        cyc100[set][i] = 100u + (uint32_t)(((uint64_t)(best(f[i]) - nop) * (hz / 1000000u) * 100u / 24u + 8000u) / 16000u);
}
static void hundredths(uint32_t v) { tl_num(v / 100u, 4); tl_str("."); tl_dec(v / 10u % 10u); tl_dec(v % 10u); }
static void show_rows(void)
{
    static const char *const name[8] = { "LDR; ADDS OTHER     ", "LDR; ADDS LOADED    ", "LDR; NOP; ADDS      ", "ADDS ADDR; LDR      ",
                                         "ADDS OTHER; LDR     ", "MOV ADDR; LDR       ", "ADD.W ADDR; LDR     ", "ADDS ADDR; STR      " };
    tl_note("CYCLES FOR ALL OF IT    48 MHZ 200 MHZ");
    for (unsigned i = 0; i < 8; i++) { tl_line("N"); tl_dec(i + 1u); tl_str(" "); tl_str(name[i]); hundredths(cyc100[0][i]); hundredths(cyc100[1][i]); tl_end(); }
}

/* ---- B: the card -------------------------------------------------------------------------------------------------------------- */
static struct sd_card card;
static uint32_t sect[8u * 128u] __attribute__((aligned(8)));
#define MIB 2048u
static uint32_t at;                              /* the next sector: every read has one of its own */
static void card_row(const char *name, unsigned pause_ms, unsigned n, uint32_t step, unsigned size)
{
    uint32_t us[16], err = 0;
    (void)sd_read(&card, at, 1, sect);           /* a fresh start for every row */
    for (unsigned i = 0; i < n; i++) {
        at += step;
        if (pause_ms) k_sleep(pause_ms * MS);
        k_time_t t0 = port_now();
        int e = size > 1u ? sd_read_multi(&card, at, size, sect) : sd_read(&card, at, 1, sect);
        uint32_t v = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
        err += e != 0;
        unsigned k = i;
        while (k && us[k - 1] > v) { us[k] = us[k - 1]; k--; }
        us[k] = v;
    }
    tl_line(name);
    tl_num(pause_ms, 5); tl_num(us[0], 7); tl_num(n & 1u ? us[n / 2u] : (us[n / 2u - 1u] + us[n / 2u]) / 2u, 7); tl_num(us[n - 1u], 7); tl_num(n, 4);
    if (err) { tl_str(" ERR"); bad++; }
    tl_end();
    at += 16u;
}
static void card_part(void)
{
    static const uint16_t pause[5] = { 0, 1, 10, 100, 1000 };
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);      /* the card's pins, as T11 and T22 */
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    k_sleep(5u * MS);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { tl_note("NO CARD: THE CARD ROWS ARE MISSING"); bad++; return; }
    rk_dmac1_init();
    mshc_use_dma_for(MSHC_SDMMC, 1);
    if (sd_identify(&card, MSHC_SDMMC)) { tl_note("THE CARD DOESN'T ANSWER"); bad++; return; }
    if (card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    at = (card.sectors / 4u) & ~15u;
    if (at + 128u * MIB > card.sectors) { tl_note("THE CARD IS TOO SMALL"); bad++; return; }
    struct mshc_regs g;
    mshc_snapshot(MSHC_SDMMC, &g);
    tl_line("CARD "); tl_dec(card.clk_hz / 1000000u); tl_str(" MHZ, "); tl_dec(card.width); tl_str(" LINES, CLOCK "); tl_str(g.clkena == 1u ? "NEVER STOPS" : "MAY STOP"); tl_end();
    tl_note("READ   PAUSE    MIN MEDIAN    MAX   N");
    for (unsigned i = 0; i < 5; i++) card_row("NEXT ", pause[i], pause[i] == 1000u ? 8u : 16u, 1, 1);
    for (unsigned i = 0; i < 5; i++) card_row("1 MIB", pause[i], pause[i] == 1000u ? 8u : 16u, MIB, 1);
    card_row("8 SEC", 0, 16, 8, 8);
}

/* ---- all of it ------------------------------------------------------------------------------------------------------------------ */
static void all(void)
{
    uint32_t s = pers->stage;
    if (s == ST_LOADER) {
        show(&pers->first, "AT THE FIRST START:");
        if (differs(&pers->first, &st)) show(&st, "AT THE START AFTER THE RESET:");
        else tl_note("AFTER THE RESET: THE SAME");
        loader_back();
    } else {                                     /* a part never came back: say so and go on behind it */
        tl_line("STOPPED IN PART "); tl_dec(s); tl_str(" PC "); tl_hex(pers->odd_pc, 8); tl_str(" "); tl_hex(pers->odd_cfsr, 8); tl_end();
        pers->odd_pc = pers->odd_cfsr = 0;
        bad++;
    }
    if (s < ST_COREB) { tl_busy("  PART 1 OF 3: THE SECOND CORE"); stage(ST_COREB); core_b(); }
    if (s < ST_ROWS) {
        tl_busy("  PART 2 OF 3: SPEED");
        stage(ST_ROWS);
        rows(0);
    }
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    k_sleep(30u * MS);
    rk_vop_timing(4, 16, 4);
    uint32_t c = port_crit_enter();
    int rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    input_set_core_hz(rk_clk_sys_hz());
    if (rc) { tl_note("200 MHZ: FAILED"); bad++; }
    if (s < ST_ROWS) { rows(1); show_rows(); }
    if (s < ST_CARD) { tl_busy("  PART 3 OF 3: THE CARD, 25 SECONDS"); stage(ST_CARD); card_part(); }
    tl_result(!bad, bad ? "SOME PARTS ARE MISSING, SEE THE PAGES" : "ALL PARTS RAN");
    if (s < ST_SAVE) { stage(ST_SAVE); (void)tl_save(); }
    stage(ST_DONE);
}

static struct k_task t_ui;
static uint32_t s_ui[1024] __attribute__((aligned(8)));
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    all();
    int page = 0, pages = tl_pages();
    struct input_event e;
    while (input_get(&e)) { }
    tl_draw(0);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, K_FOREVER, &got);
        while (input_get(&e)) {
            if (e.type == INPUT_SHORT_RELEASE && e.key == KEY_A) { tl_clear(); pers->magic = 0; restart(); }
            if (e.type != INPUT_PRESS || (e.key != KEY_LEFT && e.key != KEY_RIGHT)) continue;
            page = (page + (e.key == KEY_RIGHT ? 1 : pages - 1)) % pages;
            tl_draw(page);
        }
    }
}
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    look(&st);
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    if (!tl_open("T38") || pers->magic != MAGIC || pers->stage > ST_DONE) {     /* a new run: part C comes first */
        for (uint32_t i = 0; i < sizeof(struct persist) / 4u; i++) ((volatile uint32_t *)pers)[i] = 0;
        for (uint32_t i = 0; i < sizeof st / 4u; i++) ((volatile uint32_t *)&pers->first)[i] = ((const uint32_t *)&st)[i];
        pers->magic = MAGIC;
        loader_go();
    }
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO2, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

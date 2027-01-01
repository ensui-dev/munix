/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T10: timing calibration and two bus-behaviour checks (specs test_images.md § T10; display_input.md open question
 * 18; audio.md open question A16). Three parts, one image, so one device run answers all three:
 *
 *  1. Timing (automatic, page 1): loops of 4096 operations timed with TIMER ch1 (24 MHz), the fastest of three
 *     runs, at 48 MHz (as the loader leaves it) and again at 200 MHz (SRAM response cycles on, core B at 100 MHz):
 *     (a) APB register loads; (b) SYSRAM0 loads and stores, SYSRAM1 loads; (c) SVC entry + return, one pended IRQ;
 *     (d) two IRQs pended at once (tail-chaining); (e) taken branches, 16 / 32-bit, aligned / unaligned targets;
 *     (f) core A loads and stores to HIGHRAM0 / HIGHRAM1; (g) core B loads and stores to its own HIGHRAM1, to
 *     SYSRAM0, and to APB registers (COREB_R_TIME). Results in cycles of the core that runs the loop.
 *     Page 5 adds per-instruction items for ap30emu (H); page 6 word and byte loads and stores and dependent
 *     loads in SYSRAM0, SYSRAM1 and PMU-SRAM (J).
 *  2. Q18 (page 3, at 200 MHz, drawn when the page opens): VOP CON write right after a store, at the slowest bus
 *     timing (15 / 63 / 31): reference square, (a) RAMWR on the bus then CON = 0x002 at once, (b) the same with a
 *     data byte queued behind RAMWR. Read by eye: red, blue or nothing.
 *  3. A16 (page 2, interactive, A to start): I2S1 TX frame alignment after an underrun. The CPU feeds the TX FIFO
 *     in left / right pairs (left = 1102.5 Hz tone, right = silence), so the word parity cannot drift; trial 0
 *     follows the set-up, trials 1-8 each follow a deliberate underrun of 2 ms + k slots (the gap's parity
 *     alternates). After each: Left / Right / Up (both) / Down (none) = where the tone played. The same side every
 *     time = the controller keeps frame alignment; sides that change = it does not.
 *
 * Listening: headphones on the plug, NOT on the head; -40 dB, tone at -6 dBFS. No watchdog in this image (the
 * A16 trials mask interrupts for 2 s). Never touched: any flash, GPIO0_14, undocumented register bits.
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
#include "rknanod/vop.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/rk_i2s.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_i2c.h"
#include "munix/cs43198.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define EV_MB0 2u
#define DAC_BUS 1u
#define DAC_ROUTE 2u
#define DAC_ADDR7 0x33u
#define SCL_HZ 400000u                           /* as stock on the AP30 */
#define TIMER1_CUR 0x400E0028u                   /* TIMER ch1 current value, low word (TRM ch18) */
#define UART1_SCR (RK_UART1_BASE + 0x1Cu)        /* scratchpad register (TRM ch23) */

/* ---- PMU-SRAM record ------------------------------------------------------------- */
#define PERSIST_MAGIC 0x54313031u                /* "T101" */
struct persist { uint32_t magic, boots, code, phase; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T10_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

/* ---- colours, lines, log ---------------------------------------------------------- */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 0, 0)
#define GREY   RGB565(150, 150, 150)

#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }
static void l_to(struct line *l, int col) { while (l->n < col && l->n < LINE_CH) l_str(l, " "); }
/* signed value in 1/100 units as "x.yy" */
static void l_c(struct line *l, int32_t v100)
{
    if (v100 < 0) { l_str(l, "-"); v100 = -v100; }
    l_dec(l, (uint32_t)v100 / 100u, 1); l_str(l, "."); l_dec(l, (uint32_t)v100 % 100u, 2);
}

#define LOG_N 22u
static char logbuf[LOG_N][LINE_CH + 1];
static volatile uint32_t log_head;
static void log_line(struct line *l)
{
    uint32_t i = log_head % LOG_N;
    for (int k = 0; k <= l->n; k++)
        logbuf[i][k] = l->s[k];
    log_head++;
}
static void log_msg(const char *s) { struct line l; l_init(&l); l_str(&l, s); log_line(&l); }

static void busy_us(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end) { }
}

/* ---- core B ---------------------------------------------------------------------------------- */
static struct k_task t_main, t_ui;
static volatile int coreb_ok;
static volatile uint32_t coreb_hz;
#define CB (rk_coreb_ctrl())

void rk_irq9_handler(void)
{
    rk_mbox_ack(COREB_DB_CTRL);
    k_signal(&t_main, EV_MB0);
}

static uint32_t cmd_seq;
static int call(uint32_t type, const uint32_t *w, struct coreb_rec *out)
{
    struct coreb_rec r = { type, ++cmd_seq, { 0 } };
    for (unsigned i = 0; i < 6u && w; i++)
        r.w[i] = w[i];
    if (!coreb_ok || coreb_ring_push(&CB->cmd, &r) != 0)
        return -1;
    rk_mbox_ring(COREB_DB_CTRL, COREB_DB_CTRL, cmd_seq);
    k_time_t end = k_now() + 500u * MS;
    for (;;) {
        struct coreb_rec x;
        int n = coreb_ring_pop(&CB->evt, &x);
        if (n < 0)
            return -2;
        if (n == 1 && x.seq == cmd_seq) {
            *out = x;
            return x.type == type ? 0 : -3;
        }
        if (n == 1)
            continue;
        k_time_t now = k_now();
        if (now >= end)
            return -4;
        uint32_t got;
        k_wait(EV_MB0, (uint32_t)(end - now), &got);
    }
}

static volatile uint32_t start_seen;            /* raw timer when core A saw READY, 0 = not within the spin */
static int coreb_start(uint32_t want_hz)
{
    uint32_t t;
    coreb_ok = 0;
    if (rk_coreb_powered() && rk_coreb_power_off(10u * MS, &t) != 0)
        return -1;
    if (rk_coreb_power_on(10u * MS, &t) != 0)
        return -2;
    uint32_t hz = rk_coreb_set_clock(want_hz);  /* above ~150 MHz this also sets the HIGHRAM response cycle */
    coreb_hz = hz;
    rk_mbox_init();
    rk_mbox_enable(COREB_DB_CTRL);
    REG8(NVIC_IPR_BYTE(MBOX_IRQ(COREB_DB_CTRL))) = 0x80u;
    REG32(NVIC_ICPR(0)) = 1u << MBOX_IRQ(0);
    REG32(NVIC_ISER(0)) = 1u << MBOX_IRQ(0);
    if (rk_coreb_load() != 0)
        return -3;
    (void)rk_coreb_ctrl_init(hz);
    rk_coreb_release();
    /* the start-up split: core A watches the event ring without sleeping for 2 ms and stamps READY's arrival in the
       same clock core B stamps with (TIMER ch1's raw low word, a 24 MHz down-counter) */
    start_seen = 0;
    {
        k_time_t spin = port_now() + 2u * MS;
        struct coreb_rec r;
        while (port_now() < spin)
            if (coreb_ring_pop(&CB->evt, &r) == 1 && r.type == COREB_R_READY) {
                start_seen = REG32(COREB_TIME_TIMER);
                break;
            }
    }
    k_time_t end = k_now() + 500u * MS;
    for (; !start_seen;) {
        struct coreb_rec r;
        if (coreb_ring_pop(&CB->evt, &r) == 1 && r.type == COREB_R_READY)
            break;
        if (k_now() >= end)
            return -4;
        uint32_t got;
        k_wait(EV_MB0, 10u * MS, &got);
    }
    coreb_ok = CB->state == COREB_ST_READY;
    return coreb_ok ? 0 : -5;
}

static void coreb_stop(void)
{
    uint32_t t;
    REG32(NVIC_ICER(0)) = 1u << MBOX_IRQ(0);
    coreb_ok = 0;
    if (rk_coreb_powered())
        (void)rk_coreb_power_off(10u * MS, &t);
}

/* ---- part 1: timing ------------------------------------------------------------------------------ */
typedef uint32_t (*loop_fn)(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
uint32_t t10_ldr(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_str(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_nop(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_svc(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_pend(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_bn_al(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_bn_un(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_bw_al(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_bw_un(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_addw(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_chase(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_strreg(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_strldr(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_dsb(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_isb(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_dmb(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_msrbp(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_mrsbp(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_cpsie(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_pushpop(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_spin(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_ldrb(uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t t10_strb(uint32_t, uint32_t, uint32_t, uint32_t);

#define ITERS 512u                               /* x 8 = 4096 operations per run */
#define OPS (ITERS * 8u)
#define IRQ_A 13u                                /* reserved lines (no source): pended by software only */
#define IRQ_B 14u

void SVC_Handler(void) { }
void rk_irq13_handler(void) { }
void rk_irq14_handler(void) { }

/* how an item is run and what its baseline is */
enum { K_LOAD, K_STORE, K_FN, K_FNA, K_CHASE, K_SVC, K_IRQ1, K_IRQ2, K_B_LOAD, K_B_STORE };
struct item { const char *id, *name; uint8_t kind; uint32_t addr; loop_fn fn; };
static const struct item items[] = {
    { "A",  "APB LOAD TIMER",       K_LOAD,  TIMER1_CUR, 0 },
    { "B1", "SYSRAM0 LOAD",           K_LOAD,  CFG_BUF_T10_S0_BASE, 0 },
    { "B2", "SYSRAM0 STORE",          K_STORE, CFG_BUF_T10_S0_BASE, 0 },
    { "B3", "SYSRAM1 LOAD CODE",    K_LOAD,  RK_SYSRAM1_BASE + 0x100u, 0 },
    { "C1", "SVC IN+OUT",       K_SVC,   0, 0 },
    { "C2", "IRQ IN+OUT",       K_IRQ1,  0, 0 },
    { "D",  "2 IRQS TAILCHAIN",    K_IRQ2,  0, 0 },
    { "E1", "B.N ALIGNED",            K_FN,    0, t10_bn_al },
    { "E2", "B.N UNALIGNED",          K_FN,    0, t10_bn_un },
    { "E3", "B.W ALIGNED",            K_FN,    0, t10_bw_al },
    { "E4", "B.W UNALIGNED",          K_FN,    0, t10_bw_un },
    { "F1", "HIGHRAM0 LOAD",          K_LOAD,  CFG_BUF_T10_H0_BASE, 0 },
    { "F2", "HIGHRAM0 STORE",         K_STORE, CFG_BUF_T10_H0_BASE, 0 },
    { "F3", "HIGHRAM1 LOAD",          K_LOAD,  CFG_BUF_T10_H1_BASE, 0 },
    { "F4", "HIGHRAM1 STORE",         K_STORE, CFG_BUF_T10_H1_BASE, 0 },
    { "G0", "B HIGHRAM1 LOAD", K_B_LOAD,  COREB_CTRL_ADDR, 0 },
    { "G1", "B SYSRAM0 LOAD",        K_B_LOAD,  CFG_BUF_T10_S0_BASE, 0 },
    { "G2", "B SYSRAM0 STORE",       K_B_STORE, CFG_BUF_T10_S0_BASE + 0x40u, 0 },
    { "G3", "B APB LOAD TIMER",    K_B_LOAD,  COREB_TIME_TIMER, 0 },
    { "G4", "B APB STORE UART", K_B_STORE, COREB_TIME_UART_SCR, 0 },
    /* page 5 (added for ap30emu's load / store / barrier model, 2026-12-21): per instruction or per pair */
    { "H1", "ADD.W 32-BIT",         K_FN,    0, t10_addw },
    { "H2", "LDR CHASE S0",      K_CHASE, CFG_BUF_T10_S0_BASE + 0x80u, t10_chase },
    { "H3", "STR [R0,R3] S0",    K_FNA,   CFG_BUF_T10_S0_BASE + 0x90u, t10_strreg },
    { "H4", "STR+LDR S0 PAIR",   K_FNA,   CFG_BUF_T10_S0_BASE + 0xA0u, t10_strldr },
    { "H5", "DSB",                    K_FN,    0, t10_dsb },
    { "H5I", "ISB",                    K_FN,    0, t10_isb },
    { "H5M", "DMB",                    K_FN,    0, t10_dmb },
    { "H6", "MSR BASEPRI",            K_FN,    0, t10_msrbp },
    { "H6R", "MRS BASEPRI",            K_FN,    0, t10_mrsbp },
    { "H6C", "CPSID+CPSIE",       K_FN,    0, t10_cpsie },
    { "H7", "SYSRAM1 STORE",   K_STORE, CFG_BUF_T10_S1_BASE, 0 },
    { "H8", "APB STORE UART",         K_STORE, COREB_TIME_UART_SCR, 0 },
    { "H9", "PUSH+POP 8 REGS",   K_FN,    0, t10_pushpop },
    { "H10", "SPIN BODY S0",      K_FNA,   CFG_BUF_T10_S0_BASE + 0xB0u, t10_spin },
    /* page 6 (added 2026-12-26: the AP30 player's folder tables in PMU-SRAM): the memories side by side, words and bytes */
    { "J1", "SYSRAM0 LDRB",      K_FNA,   CFG_BUF_T10_S0_BASE + 0xC0u, t10_ldrb },
    { "J2", "SYSRAM0 STRB",      K_FNA,   CFG_BUF_T10_S0_BASE + 0xC4u, t10_strb },
    { "J3", "SYSRAM1 LDR",       K_LOAD,  CFG_BUF_T10_S1_BASE + 0x40u, 0 },
    { "J4", "SYSRAM1 LDRB",      K_FNA,   CFG_BUF_T10_S1_BASE + 0x40u, t10_ldrb },
    { "J5", "SYSRAM1 STRB",      K_FNA,   CFG_BUF_T10_S1_BASE + 0x44u, t10_strb },
    { "J6", "SYSRAM1 CHASE",     K_CHASE, CFG_BUF_T10_S1_BASE + 0x80u, t10_chase },
    { "J7", "PMU-SRAM LDR",      K_LOAD,  CFG_BUF_T10_PM_BASE, 0 },
    { "J8", "PMU-SRAM STR",      K_STORE, CFG_BUF_T10_PM_BASE + 0x40u, 0 },
    { "J9", "PMU-SRAM LDRB",     K_FNA,   CFG_BUF_T10_PM_BASE, t10_ldrb },
    { "J10", "PMU-SRAM STRB",    K_FNA,   CFG_BUF_T10_PM_BASE + 0x44u, t10_strb },
    { "J11", "PMU-SRAM CHASE",   K_CHASE, CFG_BUF_T10_PM_BASE + 0x80u, t10_chase },
};
#define NIT1 20u                                 /* page 1: A-G; page 5: the H items; page 6: the J items */
#define NIT2 (NIT - 11u)
#define NIT (sizeof items / sizeof items[0])

struct res { uint32_t ticks, base, hz; int32_t c100; uint8_t done; int8_t err; };
static struct res res[2][NIT];                   /* [0] 48 MHz set, [1] 200 MHz set */
static volatile uint32_t set_hz[2], set_b_hz[2];
static volatile int timing_state;                /* 0 waiting, 1 48 MHz running, 2 200 MHz running, 3 done */

static uint32_t run_min(loop_fn f, uint32_t addr, uint32_t value)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        uint32_t t = f(addr, ITERS, TIMER1_CUR, value);
        if (t < best) best = t;
    }
    return best;
}

/* cycles per operation x 100: (ticks - base) at hz over 24 MHz, + `plus` (1 cycle when the operation replaces
   a NOP of the baseline loop, 0 for the IRQ items whose baseline does the same store) */
static int32_t cyc100(uint32_t ticks, uint32_t base, uint32_t hz, uint32_t ops, int32_t plus)
{
    int neg = ticks < base;
    uint64_t d = neg ? base - ticks : ticks - base;
    uint64_t v = d * (uint64_t)hz * 100u / (24000000ull * ops);
    return (neg ? -(int32_t)v : (int32_t)v) + plus;
}

static inline void set_basepri(uint32_t v) { __asm volatile("msr basepri, %0" :: "r"(v) : "memory"); }

static void run_core_a(int set, unsigned i)
{
    const struct item *it = &items[i];
    struct res *r = &res[set][i];
    uint32_t hz = rk_clk_sys_hz();
    r->hz = hz;
    switch (it->kind) {
    case K_LOAD:
        r->ticks = run_min(t10_ldr, it->addr, 0);
        r->base = run_min(t10_nop, it->addr, 0);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        break;
    case K_STORE:
        r->ticks = run_min(t10_str, it->addr, 0x5A5A5A5Au);
        r->base = run_min(t10_nop, it->addr, 0);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        break;
    case K_FN:
        r->ticks = run_min(it->fn, 0, 0);
        r->base = run_min(t10_nop, 0, 0);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        break;
    case K_CHASE:
        REG32(it->addr) = it->addr;              /* the word points at itself */
        /* fall through */
    case K_FNA:
        r->ticks = run_min(it->fn, it->addr, 0);
        r->base = run_min(t10_nop, it->addr, 0);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        break;
    case K_SVC:
    case K_IRQ1:
    case K_IRQ2: {
        /* SVC and the two lines above BASEPRI (0x20): everything else, kernel included, waits */
        uint32_t shpr2 = REG32(SCB_SHPR2);
        REG32(SCB_SHPR2) = shpr2 & 0x00FFFFFFu;  /* SVCall priority 0 */
        REG8(NVIC_IPR_BYTE(IRQ_A)) = 0x00u;
        REG8(NVIC_IPR_BYTE(IRQ_B)) = 0x00u;
        REG32(NVIC_ICPR(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        REG32(NVIC_ISER(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        cpu_dsb();
        set_basepri(0x20u);
        if (it->kind == K_SVC) {
            r->ticks = run_min(t10_svc, 0, 0);
            r->base = run_min(t10_nop, 0, 0);
            r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        } else {
            uint32_t bits = it->kind == K_IRQ1 ? 1u << IRQ_A : (1u << IRQ_A) | (1u << IRQ_B);
            r->ticks = run_min(t10_pend, NVIC_ISPR(0), bits);
            r->base = run_min(t10_pend, NVIC_ISPR(0), 0);
            r->c100 = cyc100(r->ticks, r->base, hz, OPS, 0);
        }
        set_basepri(0);
        REG32(NVIC_ICER(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        REG32(SCB_SHPR2) = shpr2;
        cpu_dsb();
        break;
    }
    default:
        break;
    }
    r->done = 1;
}

static void run_core_b_into(struct res *r, const struct item *it)
{
    uint32_t best = 0xFFFFFFFFu, bbase = 0xFFFFFFFFu, hz = 0;
    for (int k = 0; k < 3; k++) {
        uint32_t w[6] = { it->kind == K_B_LOAD ? COREB_TIME_LDR : COREB_TIME_STR, it->addr, OPS, 0, 0, 0 };
        struct coreb_rec x;
        int e = call(COREB_R_TIME, w, &x);
        if (e) { r->err = (int8_t)e; r->done = 1; return; }
        if (x.w[0] < best) best = x.w[0];
        if (x.w[1] < bbase) bbase = x.w[1];
        hz = x.w[2];
    }
    r->ticks = best;
    r->base = bbase;
    r->hz = hz;
    r->c100 = cyc100(best, bbase, hz, OPS, 100);
    r->done = 1;
}
static void run_core_b(int set, unsigned i) { run_core_b_into(&res[set][i], &items[i]); }

/* core B's start-up split (added 2026-12-22 for ap30emu's model): release -> the executive's first instruction (BA),
 -> READY posted (CB), -> core A sees it (RA); 24 MHz ticks, best and worst of NSPLIT starts, per core-B clock */
#define NSPLIT 5u
struct split { uint32_t hz; int32_t lo[3], hi[3]; uint8_t n, err; };
static struct split splits[3];
static void split_run(struct split *sp, uint32_t want_hz)
{
    for (unsigned k = 0; k < 3; k++) { sp->lo[k] = INT32_MAX; sp->hi[k] = INT32_MIN; }
    for (unsigned i = 0; i < NSPLIT; i++) {
        int e = coreb_start(want_hz);
        sp->hz = coreb_hz;
        if (e || !start_seen) { sp->err++; continue; }
        uint32_t a = rk_coreb_t_release, b = CB->t_reset, c = CB->t_ready, r = start_seen;
        int32_t d[3] = { (int32_t)(a - b), (int32_t)(b - c), (int32_t)(c - r) };  /* down-counter: earlier - later */
        for (unsigned k = 0; k < 3; k++) {
            if (d[k] < sp->lo[k]) sp->lo[k] = d[k];
            if (d[k] > sp->hi[k]) sp->hi[k] = d[k];
        }
        sp->n++;
    }
    struct line l;
    l_init(&l); l_str(&l, "B START "); l_dec(&l, sp->hz / 1000000u, 1); l_str(&l, " MHZ TICKS ");
    for (unsigned k = 0; k < 3; k++) {
        if (sp->lo[k] < 0) l_str(&l, "-");
        l_dec(&l, (uint32_t)(sp->lo[k] < 0 ? -sp->lo[k] : sp->lo[k]), 1); l_str(&l, "/");
        if (sp->hi[k] < 0) l_str(&l, "-");
        l_dec(&l, (uint32_t)(sp->hi[k] < 0 ? -sp->hi[k] : sp->hi[k]), 1); l_str(&l, " ");
    }
    log_line(&l);
}

/* page 5's last row (added 2026-12-22 for the DSD module's cost, design review A5 / C4): core B restarted at 200 MHz,
 * which sets GRF_INTER_CON0's HIGHRAM response cycle, then G0-G2 again (items 15-17); then back to 100 MHz */
#define NB2 3u
#define G0_AT (NIT1 - 5u)
static struct res res_b2[NB2];
static volatile int b2_rc = 99;
static volatile uint32_t b2_hz;
static void run_b200(void)
{
    split_run(&splits[2], 200000000u);
    b2_rc = coreb_start(200000000u);
    b2_hz = coreb_hz;
    for (unsigned k = 0; k < NB2; k++) {
        if (coreb_ok) run_core_b_into(&res_b2[k], &items[G0_AT + k]);
        else { res_b2[k].err = -9; res_b2[k].done = 1; }
    }
    struct line l;
    l_init(&l); l_str(&l, "B "); l_dec(&l, b2_hz / 1000000u, 1); l_str(&l, " MHZ G0-G2 ");
    for (unsigned k = 0; k < NB2; k++) { l_dec(&l, res_b2[k].ticks, 1); l_str(&l, "/"); l_dec(&l, res_b2[k].base, 1); l_str(&l, " "); }
    log_line(&l);
    (void)coreb_start(100000000u);
}

static void log_set(int set)
{
    struct line l;
    l_init(&l); l_str(&l, "SET "); l_dec(&l, set_hz[set] / 1000000u, 1); l_str(&l, " MHZ, CORE B ");
    l_dec(&l, set_b_hz[set] / 1000000u, 1); l_str(&l, " MHZ: RAW TICKS / BASE"); log_line(&l);
    for (unsigned i = 0; i < NIT; i += 2) {
        l_init(&l);
        for (unsigned j = i; j < i + 2u && j < NIT; j++) {
            l_str(&l, items[j].id); l_str(&l, " "); l_dec(&l, res[set][j].ticks, 1); l_str(&l, "/");
            l_dec(&l, res[set][j].base, 1); l_str(&l, "  ");
        }
        log_line(&l);
    }
}

static void run_set(int set)
{
    set_hz[set] = rk_clk_sys_hz();
    set_b_hz[set] = coreb_hz;
    for (unsigned i = 0; i < NIT; i++) {
        phase(0x20u + (uint32_t)set * 0x20u + i);
        if (items[i].kind >= K_B_LOAD) {
            if (coreb_ok) run_core_b(set, i);
            else { res[set][i].err = -9; res[set][i].done = 1; }
        } else {
            run_core_a(set, i);
        }
    }
    log_set(set);
}

/* ---- part 3: A16, I2S frame alignment after an underrun ------------------------------------------------ */
static struct cs43198 dac = { DAC_BUS, DAC_ADDR7, RK_I2C_READ_TRX, 0, 0 };
static struct cs43198_trace tr;
static struct cs43198_id id;
static uint32_t tone[40];                        /* 1102.5 Hz at 44.1 kHz, -6 dBFS, 24-bit MSB-aligned */
#define NTRIAL 9                                  /* 0 = reference, 1..8 after an underrun */
static volatile int a16_state;                   /* 0 idle, 1 setting up, 2 playing trial, 3 waiting answer, 4 done, -1 failed */
static volatile int a16_trial;
static volatile int a16_answer = -1;             /* set by the UI: 0 left, 1 right, 2 both, 3 none */
static int8_t a16_ans[NTRIAL];
static uint8_t a16_urun[NTRIAL];                 /* underrun flag seen around the trial's start */
static volatile int a16_setup_urun;
static volatile int cmd_a16;

/* sin(2 pi p / 2^32) in Q31, Taylor series on the folded quarter wave (as M7b) */
static int32_t sin_q31(uint32_t p)
{
    int neg = p >= 0x80000000u;
    p &= 0x7FFFFFFFu;
    if (p > 0x40000000u)
        p = 0x80000000u - p;
    int64_t x = (int64_t)(((uint64_t)p * 3373259426u) >> 31);
    int64_t x2 = (x * x) >> 30, t = x, s = x;
    static const int32_t inv[6] = { 178956971, 53687091, 25565282, 14913081, 9761289, 6882960 };
    for (int k = 0; k < 6; k++) {
        t = -((((t * x2) >> 30) * inv[k]) >> 30);
        s += t;
    }
    if (s > 0x40000000) s = 0x40000000;
    int32_t r = (int32_t)(s > 0x3FFFFFFF ? 0x7FFFFFFF : s << 1);
    return neg ? -r : r;
}

#define TXDR (*(volatile uint32_t *)RK_I2S1_TXDR)
#define FIFO_WORDS 32u

/* top the FIFO up in left / right pairs: left = tone (or silence), right = silence */
static uint32_t tone_i;
static void feed(int on)
{
    while (rk_i2s1_fifo_level() <= FIFO_WORDS - 2u) {
        TXDR = on ? tone[tone_i] : 0u;
        TXDR = 0u;
        tone_i = (tone_i + 1u) % 40u;
    }
}

/* the DAC driver's waits, spent feeding silence so the stream never runs dry */
static void feed_sleep(uint32_t us)
{
    k_time_t end = port_now() + (k_time_t)us * K_TICKS_PER_US;
    while (port_now() < end)
        feed(0);
}

static void feed_for(uint32_t ms, int on)
{
    k_time_t end = port_now() + (k_time_t)ms * MS;
    while (port_now() < end)
        feed(on);
}

static void audio_lines_stock_on(void)
{
    gpio_set_output(BOARD_PIN_DAC_MUTE, 1);
    gpio_set_output(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    busy_us(2000);
    gpio_set_output(BOARD_PIN_DAC_POWER, 1);
    busy_us(1000);
    gpio_set_output(BOARD_PIN_AMP_ENABLE, 1);
    busy_us(8000);
    k_sleep(10u * MS);
}

static int a16_setup(void)
{
    struct line l;
    for (uint32_t i = 0; i < 40u; i++) {
        int32_t s = (int32_t)(((int64_t)sin_q31((0xFFFFFFFFu / 40u + 1u) * i) * 0x40000000) >> 31);
        tone[i] = (uint32_t)s & 0xFFFFFF00u;
    }
    rk_i2c_init(DAC_BUS, DAC_ROUTE, SCL_HZ);
    audio_lines_stock_on();
    int rc = 99;
    for (int i = 0; i < 5 && rc != 1; i++) {
        rc = cs43198_identify(&dac, &id);
        if (rc != 1) k_sleep(20u * MS);
    }
    if (rc != 1) { log_msg("A16: NO CS43198"); return -1; }
    struct cs43198_play pc = { 1u /* 44.1 kHz */, 0x02u, 1u, 0x02u, 80u /* -40 dB */, 0x20u };
    if (cs43198_play_setup(&dac, &pc, busy_us, &tr) < 0) { log_msg("A16: DAC SETUP FAILED"); return -2; }
    (void)cs43198_mute(&dac, 1);
    uint32_t mclk = rk_clk_audio_set(44100u, 0);
    if (!mclk) return -3;
    rk_i2s1_init();
    struct rk_i2s_fmt f = { 32u, mclk / (64u * 44100u), 64u };
    if (rk_i2s1_config(&f)) return -4;
    rk_i2s1_dma(0, 0);
    /* the stream starts with a full FIFO and never runs dry until trial 1: the reference */
    feed(0);
    rk_i2s1_clear_underrun();
    uint32_t c = port_crit_enter();
    rk_i2s1_start();
    feed_for(5u, 0);
    port_crit_exit(c);
    (void)cs43198_output_on(&dac, feed_sleep, &tr);
    feed_for(300u, 0);
    gpio_set_output(BOARD_PIN_USB_AUDIO_SEL, 0);
    feed_sleep(10000u);
    gpio_write(BOARD_PIN_DAC_MUTE, 0);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 0);
    (void)cs43198_ramp(&dac, 0);
    (void)cs43198_mute(&dac, 0);
    feed_sleep(50000u);
    a16_setup_urun = (rk_i2s1_status() & 2u) != 0;
    l_init(&l); l_str(&l, "A16: STREAM ON, MCLK "); l_dec(&l, mclk / 1000u, 1); l_str(&l, "K, UNDERRUN DURING SET-UP ");
    l_str(&l, a16_setup_urun ? "YES" : "NO"); log_line(&l);
    return 0;
}

/* one trial: (trial > 0) let the FIFO run empty, wait 2 ms + trial slots (11.34 us each at 44.1 kHz, so the
   parity of the gap alternates from trial to trial), then 2 s of tone on the left. Interrupts are masked so nothing else delays the feeding. */
static void a16_play(int trial)
{
    uint32_t c = port_crit_enter();
    __asm volatile("cpsid i" ::: "memory");
    if (trial > 0) {
        while (rk_i2s1_fifo_level())
            ;
        busy_us(2000u);
        k_time_t end = port_now() + (k_time_t)trial * 272u;   /* one slot (11.34 us) = 272 ticks at 24 MHz */
        while (port_now() < end)
            ;
    }
    rk_i2s1_clear_underrun();
    feed_for(2000u, 1);
    a16_urun[trial] = (rk_i2s1_status() & 2u) != 0;
    feed_for(20u, 0);
    __asm volatile("cpsie i" ::: "memory");
    port_crit_exit(c);
}

static void a16_finish(void)
{
    (void)cs43198_ramp(&dac, 1);
    (void)cs43198_mute(&dac, 1);
    feed_sleep(150000u);
    (void)cs43198_output_off(&dac, feed_sleep, &tr);
    rk_i2s1_stop();
    (void)cs43198_power_down_all(&dac);
    gpio_write(BOARD_PIN_AMP_ENABLE, 0);
    gpio_write(BOARD_PIN_DAC_MUTE, 1);
    gpio_write(BOARD_PIN_GPIO2_14_UNKNOWN, 1);
    gpio_write(BOARD_PIN_DAC_POWER, 0);
}

static void a16_run(void)
{
    struct line l;
    a16_state = 1;
    if (a16_setup()) { a16_state = -1; return; }
    for (int t = 0; t < NTRIAL; t++) {
        a16_trial = t;
        a16_state = 2;
        phase(0x70u + (uint32_t)t);
        a16_play(t);
        a16_answer = -1;
        a16_state = 3;
        while (a16_answer < 0) {
            feed(0);                              /* silence; may run dry while the UI draws: the next trial
                                                     starts with an underrun anyway */
            k_sleep(MS);
        }
        a16_ans[t] = (int8_t)a16_answer;
        static const char *const side[4] = { "LEFT", "RIGHT", "BOTH", "NONE" };
        l_init(&l); l_str(&l, "A16 TRIAL "); l_dec(&l, (uint32_t)t, 1); l_str(&l, t ? " (AFTER UNDERRUN): " : " (AFTER SET-UP): ");
        l_str(&l, side[a16_ans[t]]); l_str(&l, a16_urun[t] ? " URUN" : ""); log_line(&l);
    }
    a16_finish();
    a16_state = 4;
    phase(0x7F);
}

/* ---- main task ------------------------------------------------------------------------------------------ */
static volatile int clk_rc = 99;
static volatile int b_rc[2] = { 99, 99 };

static void main_entry(void *arg)
{
    (void)arg;
    k_sleep(500u * MS);                           /* the UI is up first */
    cru_gate(CLK_PCLK_UART1, 0);                  /* UART1 registers for G4 (scratchpad only; pins untouched) */
    cru_reset(RST_UART1, 0);

    timing_state = 1;
    phase(0x10);
    split_run(&splits[0], 100000000u);         /* core B at 48 MHz here (the PLL is off) */
    b_rc[0] = coreb_start(100000000u);
    run_set(0);

    phase(0x18);
    coreb_stop();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    rk_vop_timing(4, 16, 4);                      /* the 200 MHz bus timing (M4D / M4N), drained first */
    uint32_t c = port_crit_enter();
    clk_rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    input_set_core_hz(rk_clk_sys_hz());
    struct line l; l_init(&l); l_str(&l, "200 MHZ SWITCH "); l_str(&l, clk_rc ? "FAILED " : "OK ");
    l_dec(&l, rk_clk_sys_hz() / 1000000u, 1); l_str(&l, " MHZ"); log_line(&l);

    timing_state = 2;
    split_run(&splits[1], 100000000u);
    b_rc[1] = coreb_start(100000000u);
    run_set(1);
    run_b200();
    timing_state = 3;
    phase(0x60);
    for (;;) {
        if (cmd_a16 && a16_state == 0) {
            cmd_a16 = 0;
            a16_run();
        }
        k_sleep(50u * MS);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------- */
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

/* the stack headroom of every task (k_stack_unused): bytes never touched so far, for design review D2 */
static void stack_rows(void)
{
    struct line l;
    l_init(&l); l_str(&l, "STACK FREE:");
    for (unsigned i = 0; i < K_MAX_TASKS; i++) {
        const struct k_task *t = k_task_at(i);
        if (!t) continue;
        if (l.n + 1 + (int)K_NAME_LEN + 1 + 5 > LINE_CH) { row(&l, GREY); l_init(&l); l_str(&l, "  "); }
        l_str(&l, " ");
        for (unsigned k = 0; k < K_NAME_LEN && t->name[k]; k++) {
            char c = t->name[k];
            char s[2] = { c >= 'a' && c <= 'z' ? (char)(c - 32) : c, 0 };
            l_str(&l, s);
        }
        l_str(&l, " "); l_dec(&l, k_stack_unused(t), 1);
    }
    row(&l, GREY);
}

#define NPAGES 6
static int page;

/* Q18: a 24 x 24 square at (x, y), variant 0 reference, 1 RAMWR on the bus then CON at once, 2 the same with a
   data byte (0x07) queued behind RAMWR. The window goes out in byte mode and is drained first, so RAMWR is the
   only entry and its bus cycle has started when CON is written (slowest timing: ~550 ns per byte). */
static void q18_square(int x, int y, int variant)
{
    int c0 = x + PANEL_XOFF, c1 = c0 + 23, r0 = y, r1 = y + 23;
    rk_vop_mode(RK_VOP_BYTE);
    rk_vop_cmd(0x2A);
    rk_vop_data((uint32_t)c0 >> 8); rk_vop_data((uint32_t)c0 & 0xFFu);
    rk_vop_data((uint32_t)c1 >> 8); rk_vop_data((uint32_t)c1 & 0xFFu);
    rk_vop_cmd(0x2B);
    rk_vop_data((uint32_t)r0 >> 8); rk_vop_data((uint32_t)r0 & 0xFFu);
    rk_vop_data((uint32_t)r1 >> 8); rk_vop_data((uint32_t)r1 & 0xFFu);
    (void)rk_vop_drain(24000u);
    if (variant == 0) {
        rk_vop_cmd(0x2C);
        rk_vop_mode(RK_VOP_PIX16);               /* drains before the mode change */
    } else {
        uint32_t c = port_crit_enter();
        VOP_REG(VOP_MCU_CMD) = 0x2Cu;
        if (variant == 2)
            VOP_REG(VOP_MCU_DATA) = 0x07u;
        VOP_REG(VOP_MCU_CON) = VOP_CON_SPLIT(1); /* 0x002, no drain */
        port_crit_exit(c);
    }
    for (int i = 0; i < 24 * 24; i++)
        rk_vop_data(RED);
    (void)rk_vop_drain(24000u);
    if (variant != 0)
        VOP_REG(VOP_MCU_CON) = VOP_CON_WDATA_BYPASS;   /* byte mode again, as the driver believes */
    else
        rk_vop_mode(RK_VOP_BYTE);
}

static void draw_q18(void)
{
    row_s("Q18: VOP CON WRITE RIGHT AFTER A STORE", CYAN);
    if (timing_state < 3) { row_s("(RUNS AT 200 MHZ, AFTER THE TIMING SETS)", GREY); return; }
    row_s("BUS TIMING 15/63/31 (SLOWEST) FOR THE SQUARES", WHITE);
    row_s("R  REFERENCE: MUST BE RED", WHITE);
    row_s("A  RAMWR ON THE BUS, CON = 0x002 AT ONCE", WHITE);
    row_s("B  AS A + A DATA BYTE QUEUED BEHIND RAMWR", WHITE);
    row_s("RED = ARRIVED AS SENT, BLUE = THE QUEUED BYTE", GREY);
    row_s("WENT OUT TOO, BLACK = RAMWR WAS DROPPED", GREY);
    row_s("PHOTOGRAPH THIS PAGE", YELLOW);
    int y = row_y + 14;
    con_text(60, y + 30, "R", WHITE, BLACK, 2);
    con_text(140, y + 30, "A", WHITE, BLACK, 2);
    con_text(220, y + 30, "B", WHITE, BLACK, 2);
    rk_vop_timing(15, 63, 31);
    q18_square(52, y, 0);
    q18_square(132, y, 1);
    q18_square(212, y, 2);
    rk_vop_timing(4, 16, 4);
}

static void draw_timing(unsigned from, unsigned to)
{
    struct line l;
    l_init(&l); l_str(&l, "CYCLES/OP, BEST OF 3"); l_to(&l, 22); l_dec(&l, set_hz[0] / 1000000u, 1); l_str(&l, " MHZ");
    l_to(&l, 31); l_dec(&l, set_hz[1] / 1000000u, 1); l_str(&l, " MHZ"); row(&l, CYAN);
    for (unsigned i = from; i < to; i++) {
        l_init(&l); l_str(&l, items[i].id); l_to(&l, from ? 4 : 3); l_str(&l, items[i].name);
        for (int s = 0; s < 2; s++) {
            l_to(&l, s ? 31 : 22);
            const struct res *r = &res[s][i];
            if (!r->done) l_str(&l, "-");
            else if (r->err) { l_str(&l, "ERR "); l_dec(&l, (uint32_t)-r->err, 1); }
            else l_c(&l, r->c100);
        }
        row(&l, WHITE);
    }
    if (from == NIT1) {
        l_init(&l); l_str(&l, "B START US MIN/MAX: >1ST INSN >READY >A SEES"); row(&l, CYAN);
        for (unsigned k = 0; k < 3; k++) {
            const struct split *sp = &splits[k];
            l_init(&l); l_dec(&l, sp->hz / 1000000u, 3); l_str(&l, " ");
            if (!sp->n) { l_str(&l, sp->err ? "ERR" : "-"); row(&l, sp->err ? RED : WHITE); continue; }
            for (unsigned j = 0; j < 3; j++) {  /* 24 ticks a microsecond: one decimal; a skew shows as negative */
                for (int h = 0; h < 2; h++) {
                    int32_t v = h ? sp->hi[j] : sp->lo[j];
                    uint32_t t = (uint32_t)(v < 0 ? -v : v) * 10u / 24u;
                    if (v < 0) l_str(&l, "-");
                    l_dec(&l, t / 10u, 1); l_str(&l, "."); l_dec(&l, t % 10u, 1);
                    if (!h) l_str(&l, "/");
                }
                l_str(&l, j < 2u ? " " : "");
            }
            row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "B "); l_dec(&l, b2_hz / 1000000u, 1); l_str(&l, " MHZ +RESP G0/G1/G2 ");
        for (unsigned k = 0; k < NB2; k++) {
            if (!res_b2[k].done) l_str(&l, "-");
            else if (res_b2[k].err) { l_str(&l, "ERR "); l_dec(&l, (uint32_t)-res_b2[k].err, 1); }
            else l_c(&l, res_b2[k].c100);
            l_str(&l, " ");
        }
        row(&l, WHITE);
    }
    l_init(&l); l_str(&l, "CORE B "); l_dec(&l, set_b_hz[0] / 1000000u, 1); l_str(&l, "/"); l_dec(&l, set_b_hz[1] / 1000000u, 1);
    l_str(&l, " MHZ  B START "); l_dec(&l, (uint32_t)-b_rc[0], 1); l_str(&l, "/"); l_dec(&l, (uint32_t)-b_rc[1], 1);
    l_str(&l, timing_state == 3 ? "  DONE" : "  RUNNING"); row(&l, timing_state == 3 ? GREEN : YELLOW);
}

static void draw_a16(void)
{
    static const char *const side[4] = { "LEFT", "RIGHT", "BOTH", "NONE" };
    struct line l;
    row_s("A16: I2S FRAME ALIGNMENT AFTER AN UNDERRUN", CYAN);
    row_s("TONE ON THE LEFT CHANNEL ONLY, -40 DB", WHITE);
    row_s("HEADPHONES ON THE PLUG, NOT ON THE HEAD:", RED);
    row_s("HOLD EACH EARPIECE NEAR THE EAR IN TURN", RED);
    if (a16_state == 0) row_s(timing_state == 3 ? "A: START (9 TRIALS, 2 S EACH)" : "(AFTER THE TIMING SETS)", YELLOW);
    else if (a16_state == 1) row_s("SETTING UP THE DAC...", YELLOW);
    else if (a16_state == 2) { l_init(&l); l_str(&l, "TRIAL "); l_dec(&l, (uint32_t)a16_trial, 1); l_str(&l, ": LISTEN"); row(&l, YELLOW); }
    else if (a16_state == 3) {
        l_init(&l); l_str(&l, "TRIAL "); l_dec(&l, (uint32_t)a16_trial, 1); l_str(&l, ": WHERE WAS THE TONE?"); row(&l, YELLOW);
        row_s("LEFT / RIGHT / UP = BOTH / DOWN = NONE", YELLOW);
    } else if (a16_state == 4) row_s("DONE: PHOTOGRAPH THIS PAGE", GREEN);
    else row_s("SET-UP FAILED (SEE LOG)", RED);
    int nl = 0, nr = 0, n = 0;
    int upto = a16_state == 4 ? NTRIAL : a16_state >= 2 ? a16_trial : 0;
    for (int t = 0; t < upto; t++) {
        l_init(&l); l_str(&l, "TRIAL "); l_dec(&l, (uint32_t)t, 1); l_str(&l, ": "); l_str(&l, side[a16_ans[t]]);
        if (t) { l_str(&l, "  GAP 2 MS + "); l_dec(&l, (uint32_t)t, 1); l_str(&l, " SLOTS"); }
        l_str(&l, a16_urun[t] ? " URUN" : ""); row(&l, WHITE);
        n++;
        if (a16_ans[t] == a16_ans[0]) nl++; else nr++;
    }
    if (a16_state == 4) {
        /* the verdict compares the trials with each other: trial 0 may itself follow an underrun during the
           DAC set-up (I2C transfers outlast the 32-word FIFO), so no trial is a clean reference */
        l_init(&l); l_str(&l, "ALL "); l_dec(&l, (uint32_t)n, 1); l_str(&l, " TRIALS: "); l_dec(&l, (uint32_t)nl, 1);
        l_str(&l, " ON "); l_str(&l, side[a16_ans[0]]); l_str(&l, ", "); l_dec(&l, (uint32_t)nr, 1); l_str(&l, " ELSEWHERE");
        row(&l, WHITE);
        row_s(nr == 0 ? "-> SAME SIDE EVERY TIME: KEEPS ALIGNMENT" : "-> SIDE CHANGES: NO REALIGNMENT", nr ? YELLOW : GREEN);
        if (nr == 0 && a16_ans[0] != 0) row_s("   (BUT NOT ON THE LEFT: NOTE IT)", YELLOW);
        l_init(&l); l_str(&l, "UNDERRUN DURING SET-UP "); l_str(&l, a16_setup_urun ? "YES" : "NO"); row(&l, WHITE);
    }
}

static void draw_page(void)
{
    struct line l;
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    row_y = 4;
    static const char *const names[NPAGES] = { "TIMING", "A16 I2S", "Q18 VOP", "LOG", "TIMING 2", "MEMORY" };
    l_init(&l); l_str(&l, "T10 "); l_str(&l, names[page]); l_str(&l, "  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1);
    l_str(&l, "/6  FN: PAGE"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " CLK "); l_dec(&l, rk_clk_sys_hz() / 1000000u, 1);
    l_str(&l, " MHZ"); row(&l, prev_code ? RED : GREEN);
    if (page == 0) draw_timing(0, NIT1);
    else if (page == 4) draw_timing(NIT1, NIT2);
    else if (page == 5) draw_timing(NIT2, NIT);
    else if (page == 1) draw_a16();
    else if (page == 2) draw_q18();
    else {
        stack_rows();
        row_s("LOG:", CYAN);
        uint32_t nlog = log_head < LOG_N ? log_head : LOG_N;
        uint32_t fit = row_y < PANEL_H - 12 ? (uint32_t)(PANEL_H - 12 - row_y) / 9u : 0u;
        if (nlog > fit) nlog = fit;
        for (uint32_t i = log_head - nlog; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 2, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t last = 0;
    int drawn_q18 = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        int force = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_SELECT) { page = (page + 1) % NPAGES; drawn_q18 = 0; }
            if (page == 1 && e.key == KEY_A && a16_state == 0 && timing_state == 3) cmd_a16 = 1;
            if (page == 1 && a16_state == 3 && a16_answer < 0) {
                if (e.key == KEY_LEFT) a16_answer = 0;
                if (e.key == KEY_RIGHT) a16_answer = 1;
                if (e.key == KEY_UP) a16_answer = 2;
                if (e.key == KEY_DOWN) a16_answer = 3;
            }
        }
        uint32_t t = (uint32_t)(port_now() / MS);
        /* the Q18 page is drawn once (the test runs while drawing); every other page twice a second */
        if (page == 2) {
            if (!drawn_q18 || force) { draw_page(); drawn_q18 = timing_state == 3; last = t; }
        } else if (force || t - last >= 500u) {
            draw_page();
            last = t;
        }
    }
}

/* ---- start ---------------------------------------------------------------------------------------- */
static uint32_t s_main[1024] __attribute__((aligned(8)));
static uint32_t s_ui[1024] __attribute__((aligned(8)));
static const struct k_task_def main_def = { "main", main_entry, 0, s_main, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };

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
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);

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
    k_init();
    k_task_create(&t_main, &main_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    k_start();
}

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

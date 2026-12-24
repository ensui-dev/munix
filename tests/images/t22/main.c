/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T22: calibration probes for ap30emu (docs/t22.md). Writes nothing to any storage; reads the card (part 3).
 *   Page 1, part 1: the DMACs as the boot loader leaves them, read twice 100 ms apart before anything touches them
 *     (only a controller whose clock is on and which is out of reset is read).
 *   Page 2, part 2: the K rows, loads and stores against SYSRAM1 (the code bank) and SYSRAM0.
 *   Page 3, part 8.1-8.2: interrupt entry in four variants and with the handler at halfword 0 / 2; divides.
 *   Page 4, part 8.3-8.4: 32-bit instructions in mixed code; stores to VOP DATA spaced by NOPs against a RAM word;
 *     the console's text pixel loop storing to VOP DATA against a RAM word; part 8.5: the JPEG decoder's own 8 x 8
 *     inverse DCT on a fixed block in SYSRAM0, timed alone.
 *   Page 5, part 8.6: core B's rows (SMULL / SMLAL by operand size, a shifted operand, loads with writeback, an
 *     address computed just before), the data in SYSRAM0, outside core B's code bank.
 *   Pages 6 and 7, part 3: card read latency by pattern with the card's CID, every command's own time (read only).
 *   Pages 8 and 9, parts 6, 6a, 6b: the CS43198's PDN_DONE and volume ramp, the audio PLL (silence only; earphones
 *     out).
 *   Page 10, part 5 (on key A only, after the other pages are photographed): an I2C0 register read and write with
 *     its pclk gated; a hang is caught by the watchdog, and the next boot shows where it stopped.
 *   Page 11: the log (raw ticks).
 * Every row runs at 48 MHz (as booted) and at 200 MHz, best of 3, in cycles per operation (T10's shape).
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "rknanod/dmac.h"
#include "rknanod/vop.h"
#include "rknanod/mailbox.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_coreb.h"
#include "munix/coreb_proto.h"
#include "munix/jpeg.h"
#include "munix/rk_dmac.h"
#include "card.h"
#include "audio.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define EV_MB0 2u
#define TIMER1_CUR 0x400E0028u                   /* TIMER ch1 current value, low word (TRM ch18) */
#define DMAC2_BASE 0x01070000u                   /* the HIGH domain's DMAC (as coreb/exec/hifi.c) */
#define PERSIST_MAGIC 0x54323231u                /* "T221" */
struct persist { uint32_t magic, code, phase, boots, g_stage, g_before, g_read, g_back; };
static volatile struct persist *const persist = (volatile struct persist *)CFG_BUF_T22_PERSIST_BASE;
static uint32_t prev_code, prev_phase, boots;
static uint32_t prev_g_stage, prev_g_before, prev_g_read, prev_g_back;   /* part 5 as the last boot left it */
static void record(uint32_t code) { persist->magic = PERSIST_MAGIC; persist->code = code; cpu_dsb(); }
static void phase(uint32_t p) { persist->phase = p; cpu_dsb(); }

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

/* ---- part 1: the DMACs as the loader leaves them --------------------------------------------------------------- */
struct dma_ch { uint32_t sar[2], dar[2], llp, ctl_lo, ctl_hi, cfg_lo, cfg_hi; };
struct dma_view { uint8_t read, clk_off, in_reset; uint32_t chen[2]; struct dma_ch ch[8]; };
static struct dma_view dmas[2];                  /* [0] DMAC1 (0x60000000), [1] DMAC2 (0x01070000) */
static void dma_read(struct dma_view *v, uint32_t base, int pass, unsigned nch)
{
    if (!v->read) return;
    uint32_t en = REG32(base + DMAC_CHEN_REG);
    v->chen[pass] = en;
    for (unsigned c = 0; c < nch; c++) {
        if (!((v->chen[0] | en) & (1u << c))) continue;
        struct dma_ch *x = &v->ch[c];
        x->sar[pass] = REG32(base + DMAC_CH(c) + DMAC_SAR);
        x->dar[pass] = REG32(base + DMAC_CH(c) + DMAC_DAR);
        if (!pass) {
            x->llp = REG32(base + DMAC_CH(c) + DMAC_LLP);
            x->ctl_lo = REG32(base + DMAC_CH(c) + DMAC_CTL_LO);
            x->ctl_hi = REG32(base + DMAC_CH(c) + DMAC_CTL_HI);
            x->cfg_lo = REG32(base + DMAC_CH(c) + DMAC_CFG_LO);
            x->cfg_hi = REG32(base + DMAC_CH(c) + DMAC_CFG_HI);
        }
    }
}
static void dma_entry_state(void)
{
    dmas[0].clk_off = (uint8_t)cru_gated(CLK_HCLK_DMA);
    dmas[0].in_reset = (uint8_t)cru_in_reset(RST_SYSDMA);
    dmas[0].read = !dmas[0].clk_off && !dmas[0].in_reset;
    dmas[1].clk_off = (uint8_t)cru_gated(CLK_HCLK_HIGH_DMA);
    dmas[1].read = !dmas[1].clk_off;
    dma_read(&dmas[0], RK_DMAC1_BASE, 0, 8);
    dma_read(&dmas[1], DMAC2_BASE, 0, 2);
    k_sleep(100u * MS);
    dma_read(&dmas[0], RK_DMAC1_BASE, 1, 8);
    dma_read(&dmas[1], DMAC2_BASE, 1, 2);
}

/* ---- core B (as T10) ---------------------------------------------------------------------------------------- */
static struct k_task t_main, t_ui;
static volatile int gated_cmd, gated_state;      /* part 5: 0 idle, 1 running, 2 done */
static void gated_run(void);
struct line;
static void row(struct line *l, uint16_t fg);
static void row_s(const char *s, uint16_t fg);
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
    k_time_t end = k_now() + 500u * MS;
    for (;;) {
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

/* core B off before the PLL rises: its divider was chosen for the boot clock and would run it at 200 MHz with
   single-cycle HIGHRAM until the next start (as T10) */
static void coreb_stop(void)
{
    uint32_t t;
    REG32(NVIC_ICER(0)) = 1u << MBOX_IRQ(0);
    coreb_ok = 0;
    if (rk_coreb_powered())
        (void)rk_coreb_power_off(10u * MS, &t);
}

/* ---- the timed rows ------------------------------------------------------------------------------------------ */
typedef uint32_t (*loop_fn)(uint32_t addr, uint32_t iters, uint32_t timer, uint32_t value);
#define LOOP(n) uint32_t n(uint32_t, uint32_t, uint32_t, uint32_t)
LOOP(t22_nop); LOOP(t22_k1); LOOP(t22_k2); LOOP(t22_k3); LOOP(t22_k4); LOOP(t22_k5); LOOP(t22_k6);
LOOP(t22_p_nobar); LOOP(t22_p_dsb); LOOP(t22_p_dsbisb); LOOP(t22_p_isb);
LOOP(t22_udiv); LOOP(t22_sdiv); LOOP(t22_mix1); LOOP(t22_mix2); LOOP(t22_mix3);
LOOP(t22_st1); LOOP(t22_st3); LOOP(t22_st7);

#define ITERS 512u                               /* x 8 = 4096 operations per run */
#define OPS (ITERS * 8u)
#define IRQ_A 13u                                /* handler BX LR at halfword 0 */
#define IRQ_B 14u                                /* at halfword 2 */
#define S1 CFG_BUF_T22_S1_BASE
#define S0 CFG_BUF_T22_S0_BASE
#define VOPD (RK_VOP_BASE + VOP_MCU_DATA)

/* K_FN: fn(addr, value) against the NOP loop (+1 cycle: the body replaces a NOP);
   K_PEND: fn(ISPR, bits) against fn(ISPR, 0): the exception's own cost per operation;
   K_VOP: as K_FN with the display quiet and the panel window set */
enum { K_FN, K_PEND, K_VOP, K_B };
struct item { const char *id, *name; uint8_t kind, page; uint32_t addr, value; loop_fn fn; };
static const struct item items[] = {
    { "K1", "LDR;NOP S1",      K_FN, 2, S1 + 0x10u, 0, t22_k1 },
    { "K2", "LDR.W S1",        K_FN, 2, S1 + 0x10u, 0, t22_k2 },
    { "K3", "LDR;3NOP S1",     K_FN, 2, S1 + 0x10u, 0, t22_k3 },
    { "K4", "STR.W S1",        K_FN, 2, S1 + 0x20u, 0x5A5A5A5Au, t22_k4 },
    { "K5", "STR;NOP S1",      K_FN, 2, S1 + 0x20u, 0x5A5A5A5Au, t22_k5 },
    { "K6", "STR;3NOP S1",     K_FN, 2, S1 + 0x20u, 0x5A5A5A5Au, t22_k6 },
    { "K1", "LDR;NOP S0",      K_FN, 2, S0 + 0x10u, 0, t22_k1 },
    { "K2", "LDR.W S0",        K_FN, 2, S0 + 0x10u, 0, t22_k2 },
    { "K3", "LDR;3NOP S0",     K_FN, 2, S0 + 0x10u, 0, t22_k3 },
    { "K4", "STR.W S0",        K_FN, 2, S0 + 0x20u, 0x5A5A5A5Au, t22_k4 },
    { "K5", "STR;NOP S0",      K_FN, 2, S0 + 0x20u, 0x5A5A5A5Au, t22_k5 },
    { "K6", "STR;3NOP S0",     K_FN, 2, S0 + 0x20u, 0x5A5A5A5Au, t22_k6 },
    /* 8.1: exception entry + return per pend (the baseline: the same body storing 0) */
    { "P1", "STR+12NOP",       K_PEND, 3, 0, 1u << IRQ_A, t22_p_nobar },
    { "P2", "STR;DSB+8NOP",    K_PEND, 3, 0, 1u << IRQ_A, t22_p_dsb },
    { "P3", "STR;DSB;ISB+8",   K_PEND, 3, 0, 1u << IRQ_A, t22_p_dsbisb },
    { "P4", "STR;ISB+8NOP",    K_PEND, 3, 0, 1u << IRQ_A, t22_p_isb },
    { "P5", "P1, BX LR AT +2", K_PEND, 3, 0, 1u << IRQ_B, t22_p_nobar },
    /* 8.2: udiv / sdiv (dividend, divisor): quotient lengths 0, 1, 4, 5, 8, 9, 16, 17, 24, 32 bits */
    { "D0", "UDIV Q 0 BITS",   K_FN, 3, 5u, 7u, t22_udiv },
    { "D1", "UDIV Q 1",        K_FN, 3, 7u, 7u, t22_udiv },
    { "D4", "UDIV Q 4",        K_FN, 3, 45u, 3u, t22_udiv },
    { "D5", "UDIV Q 5",        K_FN, 3, 93u, 3u, t22_udiv },
    { "D8", "UDIV Q 8",        K_FN, 3, 765u, 3u, t22_udiv },
    { "D9", "UDIV Q 9",        K_FN, 3, 1533u, 3u, t22_udiv },
    { "D16", "UDIV Q 16",      K_FN, 3, 196605u, 3u, t22_udiv },
    { "D17", "UDIV Q 17",      K_FN, 3, 393213u, 3u, t22_udiv },
    { "D24", "UDIV Q 24",      K_FN, 3, 50331645u, 3u, t22_udiv },
    { "D32", "UDIV Q 32",      K_FN, 3, 0xFFFFFFFFu, 1u, t22_udiv },
    { "D16L", "UDIV Q 16 BIG D", K_FN, 3, 0xFFFF0000u, 0x10000u, t22_udiv },
    { "DS", "SDIV -196605/3",  K_FN, 3, (uint32_t)-196605, 3u, t22_sdiv },
    { "DZ", "UDIV BY 0",       K_FN, 3, 196605u, 0u, t22_udiv },
    /* 8.3 */
    { "M1", "ADD.W;ADDS",      K_FN, 4, 0, 0, t22_mix1 },
    { "M2", "ADDS;2ADD.W;ADDS", K_FN, 4, 0, 0, t22_mix2 },
    { "M3", "ADD.W LSL #3",    K_FN, 4, 0, 0, t22_mix3 },
    /* 8.4 */
    { "V1", "STR VOP;1NOP",    K_VOP, 4, VOPD, 0x18E3u, t22_st1 },
    { "V3", "STR VOP;3NOP",    K_VOP, 4, VOPD, 0x18E3u, t22_st3 },
    { "V7", "STR VOP;7NOP",    K_VOP, 4, VOPD, 0x18E3u, t22_st7 },
    { "R1", "STR RAM;1NOP",    K_FN, 4, S0 + 0x40u, 0x18E3u, t22_st1 },
    { "R3", "STR RAM;3NOP",    K_FN, 4, S0 + 0x40u, 0x18E3u, t22_st3 },
    { "R7", "STR RAM;7NOP",    K_FN, 4, S0 + 0x40u, 0x18E3u, t22_st7 },
    /* 8.6, core B (addr = a, value = b; fn unused, the kind is in the id table below) */
    { "B1", "SMULL 7 X 7",          K_B, 5, 7u, 7u, 0 },
    { "B2", "SMULL 12345H X 7",     K_B, 5, 0x12345u, 7u, 0 },
    { "B3", "SMULL 7 X 12345H",     K_B, 5, 7u, 0x12345u, 0 },
    { "B4", "SMULL 12345H X 89AB..",K_B, 5, 0x12345u, 0x89ABCDEFu, 0 },
    { "B5", "SMULL 24 X 12 BIT",    K_B, 5, 0xABCDEFu, 0xABCu, 0 },
    { "B6", "SMLAL 7 X 7",          K_B, 5, 7u, 7u, 0 },
    { "B7", "SMLAL 12345H X 7",     K_B, 5, 0x12345u, 7u, 0 },
    { "B8", "SMLAL 7 X 12345H",     K_B, 5, 7u, 0x12345u, 0 },
    { "B9", "SMLAL 12345H X 89AB..",K_B, 5, 0x12345u, 0x89ABCDEFu, 0 },
    { "B10", "SMLAL 24 X 12 BIT",   K_B, 5, 0xABCDEFu, 0xABCu, 0 },
    { "B11", "ADD.W LSL #4",        K_B, 5, 3u, 0, 0 },
    { "B12", "ADD.W",               K_B, 5, 3u, 0, 0 },
    { "B13", "LDR WB;LDR",          K_B, 5, CFG_BUF_T22_WALK_BASE, S0 + 0x80u, 0 },
    { "B14", "LDR;LDR WB",          K_B, 5, CFG_BUF_T22_WALK_BASE, S0 + 0x80u, 0 },
    { "B15", "LDR WB;NOP",          K_B, 5, CFG_BUF_T22_WALK_BASE, 0, 0 },
    { "B16", "ADDS;LDR DEPENDENT",  K_B, 5, CFG_BUF_T22_WALK_BASE, 0, 0 },
    { "B17", "ADDS;LDR OTHER REG",  K_B, 5, S0 + 0x90u, 0, 0 },
};
#define B_FIRST 39u                              /* the index of B1 */
static const uint8_t b_kind[17] = {
    COREB_TIME_SMULL, COREB_TIME_SMULL, COREB_TIME_SMULL, COREB_TIME_SMULL, COREB_TIME_SMULL,
    COREB_TIME_SMLAL, COREB_TIME_SMLAL, COREB_TIME_SMLAL, COREB_TIME_SMLAL, COREB_TIME_SMLAL,
    COREB_TIME_ADDW_LSL, COREB_TIME_ADDW, COREB_TIME_WB_LDR, COREB_TIME_LDR_WB, COREB_TIME_WB_NOP,
    COREB_TIME_ADDS_DEP, COREB_TIME_ADDS_IND };
#define NIT (sizeof items / sizeof items[0])

struct res { uint32_t ticks, base, hz; int32_t c100; uint8_t done; int8_t err; };
static struct res res[2][NIT];                   /* [0] the boot clock, [1] 200 MHz */
static struct res txt[2][2];                     /* [set][0 VOP, 1 RAM]: the text loop, cycles a pixel x 100 */
static volatile uint32_t set_hz[2];
static volatile int timing_state;                /* 0 waiting, 1 first set, 2 second set, 3 done */
static volatile int vop_quiet;                   /* the UI does not draw while the VOP rows run */

static uint32_t run_min(loop_fn f, uint32_t addr, uint32_t value)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        uint32_t t = f(addr, ITERS, TIMER1_CUR, value);
        if (t < best) best = t;
    }
    return best;
}

static int32_t cyc100(uint32_t ticks, uint32_t base, uint32_t hz, uint32_t ops, int32_t plus)
{
    int neg = ticks < base;
    uint64_t d = neg ? base - ticks : ticks - base;
    uint64_t v = d * (uint64_t)hz * 100u / (24000000ull * ops);
    return (neg ? -(int32_t)v : (int32_t)v) + plus;
}

static inline void set_basepri(uint32_t v) { __asm volatile("msr basepri, %0" :: "r"(v) : "memory"); }

static void run_item(int set, unsigned i)
{
    const struct item *it = &items[i];
    struct res *r = &res[set][i];
    uint32_t hz = rk_clk_sys_hz();
    r->hz = hz;
    if (it->kind == K_B) {                      /* COREB_R_TIME on core B: the row and its NOP loop there */
        uint32_t best = 0xFFFFFFFFu, bbase = 0xFFFFFFFFu, bhz = 0;
        for (int k = 0; k < 3; k++) {
            uint32_t w[6] = { b_kind[i - B_FIRST], it->addr, OPS, it->value, 0, 0 };
            struct coreb_rec x;
            int e = coreb_ok ? call(COREB_R_TIME, w, &x) : -9;
            if (e) { r->err = (int8_t)e; r->done = 1; return; }
            if (x.w[0] < best) best = x.w[0];
            if (x.w[1] < bbase) bbase = x.w[1];
            bhz = x.w[2];
        }
        r->ticks = best;
        r->base = bbase;
        r->hz = bhz;
        r->c100 = cyc100(best, bbase, bhz, OPS, 100);
        r->done = 1;
        return;
    }
    if (it->kind == K_PEND) {
        /* the two lines above BASEPRI (0x20): everything else, the kernel included, waits */
        REG8(NVIC_IPR_BYTE(IRQ_A)) = 0x00u;
        REG8(NVIC_IPR_BYTE(IRQ_B)) = 0x00u;
        REG32(NVIC_ICPR(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        REG32(NVIC_ISER(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        cpu_dsb();
        set_basepri(0x20u);
        r->ticks = run_min(it->fn, NVIC_ISPR(0), it->value);
        r->base = run_min(it->fn, NVIC_ISPR(0), 0);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 0);
        set_basepri(0);
        REG32(NVIC_ICER(0)) = (1u << IRQ_A) | (1u << IRQ_B);
        cpu_dsb();
    } else {
        if (it->kind == K_VOP) {
            vop_quiet = 1;
            k_sleep(30u * MS);                   /* the UI's draw in progress ends */
            panel_window(0, PANEL_H - 40, PANEL_W - 1, PANEL_H - 1);   /* the stores land in the bottom rows */
        }
        r->ticks = run_min(it->fn, it->addr, it->value);
        r->base = run_min(t22_nop, it->addr, it->value);
        r->c100 = cyc100(r->ticks, r->base, hz, OPS, 100);
        if (it->kind == K_VOP) { (void)rk_vop_drain(24000u); vop_quiet = 0; }
    }
    r->done = 1;
}

/* 8.4, the sharper row: the console's text pixel loop (ui/console/console.c con_text: glyph rows, columns,
   one store a pixel), here with the store's target as a parameter: VOP DATA or a RAM word */
static const char text_s[] = "MUNIX T22 0123456789";
#define TEXT_PIX ((sizeof text_s - 1u) * 6u * 8u)
static void __attribute__((noinline)) text_to(volatile uint32_t *dst, const char *s, int n, uint16_t fg, uint16_t bg)
{
    for (int row = 0; row < 8; row++)
        for (int k = 0; k < n; k++) {
            unsigned ch = (unsigned char)s[k];
            uint32_t bits = row < 7 ? console_font5x7[(ch >= 0x20u && ch <= 0x7Eu ? ch : '?') - 0x20u][row] : 0u;
            for (int col = 0; col < 6; col++) {
                uint16_t v = col < 5 && ((bits >> (4 - col)) & 1u) ? fg : bg;
                *dst = v;
            }
        }
}
static uint32_t text_ticks(volatile uint32_t *dst)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        uint32_t c = port_crit_enter();
        uint32_t t0 = REG32(TIMER1_CUR);
        for (int j = 0; j < 8; j++) text_to(dst, text_s, (int)sizeof text_s - 1, WHITE, BLACK);
        cpu_dsb();
        uint32_t t1 = REG32(TIMER1_CUR);
        port_crit_exit(c);
        if (t0 - t1 < best) best = t0 - t1;
    }
    return best;
}
static void run_text(int set)
{
    uint32_t hz = rk_clk_sys_hz();
    vop_quiet = 1;
    k_sleep(30u * MS);
    int w = (int)(sizeof text_s - 1u) * 6;
    panel_window(0, PANEL_H - 8, w - 1, PANEL_H - 1);
    txt[set][0].ticks = text_ticks((volatile uint32_t *)VOPD);
    (void)rk_vop_drain(24000u);
    vop_quiet = 0;
    txt[set][1].ticks = text_ticks((volatile uint32_t *)(S0 + 0x60u));
    for (int k = 0; k < 2; k++) {
        txt[set][k].hz = hz;
        txt[set][k].c100 = cyc100(txt[set][k].ticks, 0, hz, 8u * (uint32_t)TEXT_PIX, 0);
        txt[set][k].done = 1;
    }
}

/* 8.5: one fixed block, every row non-zero (the full transform, no row skipped), cycles a block */
static int32_t idct_blk[64];
static uint8_t idct_out[64];
static struct res idct_res[2];
static void run_idct(int set)
{
    for (int i = 0; i < 64; i++) idct_blk[i] = (int32_t)((i * 37 + 11) % 61) - 30 + (i == 0 ? 400 : 0);
    uint32_t hz = rk_clk_sys_hz(), best = 0xFFFFFFFFu;
    for (int k = 0; k < 3; k++) {
        uint32_t c = port_crit_enter();
        uint32_t t0 = REG32(TIMER1_CUR);
        for (int j = 0; j < 64; j++) jpeg_test_idct(idct_blk, idct_out);
        cpu_dsb();
        uint32_t t1 = REG32(TIMER1_CUR);
        port_crit_exit(c);
        if (t0 - t1 < best) best = t0 - t1;
    }
    idct_res[set].ticks = best;
    idct_res[set].hz = hz;
    idct_res[set].c100 = cyc100(best, 0, hz, 64u, 0);
    idct_res[set].done = 1;
}

static void log_set(int set)
{
    struct line l;
    l_init(&l); l_str(&l, "SET "); l_dec(&l, set_hz[set] / 1000000u, 1); l_str(&l, " MHZ: RAW TICKS / BASE"); log_line(&l);
    for (unsigned i = 0; i < NIT; i += 2) {
        l_init(&l);
        for (unsigned j = i; j < i + 2u && j < NIT; j++) {
            l_str(&l, items[j].id); l_str(&l, " "); l_dec(&l, res[set][j].ticks, 1); l_str(&l, "/");
            l_dec(&l, res[set][j].base, 1); l_str(&l, "  ");
        }
        log_line(&l);
    }
    l_init(&l); l_str(&l, "TEXT VOP "); l_dec(&l, txt[set][0].ticks, 1); l_str(&l, " RAM "); l_dec(&l, txt[set][1].ticks, 1);
    l_str(&l, " PX "); l_dec(&l, 8u * (uint32_t)TEXT_PIX, 1); log_line(&l);
    l_init(&l); l_str(&l, "IDCT 64 BLOCKS "); l_dec(&l, idct_res[set].ticks, 1); l_str(&l, " OUT0 ");
    l_dec(&l, idct_out[0], 1); log_line(&l);
}

static void run_set(int set)
{
    set_hz[set] = rk_clk_sys_hz();
    for (unsigned i = 0; i < NIT; i++) {
        phase(0x20u + (uint32_t)set * 0x40u + i);
        run_item(set, i);
    }
    run_text(set);
    run_idct(set);
    log_set(set);
}

static int clk_rc;
static int b_rc[2] = { 99, 99 };
static void main_entry(void *arg)
{
    (void)arg;
    phase(0x08);
    dma_entry_state();                           /* first: nothing in this image touches a DMAC */
    log_msg("DMAC ENTRY STATE READ");
    k_sleep(400u * MS);                           /* the UI is up */
    timing_state = 1;
    phase(0x10);
    b_rc[0] = coreb_start(100000000u);           /* the PLL is off: core B runs at the boot clock (48 MHz) */
    run_set(0);
    phase(0x18);
    coreb_stop();
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    vop_quiet = 1;
    k_sleep(30u * MS);
    rk_vop_timing(4, 16, 4);                      /* the 200 MHz bus timing (M4D / M4N), drained first */
    uint32_t c = port_crit_enter();
    clk_rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    vop_quiet = 0;
    input_set_core_hz(rk_clk_sys_hz());
    struct line l; l_init(&l); l_str(&l, "200 MHZ SWITCH "); l_str(&l, clk_rc ? "FAILED " : "OK ");
    l_dec(&l, rk_clk_sys_hz() / 1000000u, 1); l_str(&l, " MHZ"); log_line(&l);
    timing_state = 2;
    b_rc[1] = coreb_start(200000000u);           /* 200 MHz, with the extra HIGHRAM response cycle */
    run_set(1);
    timing_state = 3;
    phase(0x80);
    rk_dmac1_init();                             /* first use of a DMAC in this image: after part 1 and the rows */
    card_run(1u);
    phase(0x90);
    audio_run(5u);
    phase(0xA0);
    for (;;) {
        if (gated_cmd && !gated_state) { gated_cmd = 0; gated_run(); }
        k_sleep(50u * MS);
    }
}

/* ---- part 5: a register with its pclk gated (key A on its page) ------------------------------------------------ */
/* I2C0 (no device on the AP30's bus 0; its pins are not muxed): CLKDIV written with the clock on, the pclk gated,
   a read and a write, the pclk back, a read. The stages go to PMU-SRAM before each step: a hang leaves the stage,
   the watchdog (started here, ~2.7 s, not stoppable) resets, and the next boot shows it. */
#define I2C0_CLKDIV (RK_I2C0_BASE + 0x04u)
static void gated_stage(uint32_t s) { persist->g_stage = s; cpu_dsb(); }
static void gated_run(void)
{
    gated_state = 1;
    rk_kport_wd_start(9u);
    cru_gate(CLK_PCLK_I2C(0), 0);
    cru_reset(RST_I2C(0), 0);
    REG32(I2C0_CLKDIV) = 0x00230023u;
    persist->g_before = REG32(I2C0_CLKDIV);
    gated_stage(1);
    cru_gate(CLK_PCLK_I2C(0), 1);                /* pclk off */
    cpu_dsb();
    gated_stage(2);                              /* the read */
    persist->g_read = REG32(I2C0_CLKDIV);
    gated_stage(3);                              /* the write */
    REG32(I2C0_CLKDIV) = 0x00470047u;
    cpu_dsb();
    gated_stage(4);
    cru_gate(CLK_PCLK_I2C(0), 0);                /* pclk on */
    cpu_dsb();
    persist->g_back = REG32(I2C0_CLKDIV);
    gated_stage(5);                              /* done */
    gated_state = 2;
}
static void draw_gated(void)
{
    struct line l;
    row_s("PART 5: I2C0 CLKDIV WITH ITS PCLK GATED", CYAN);
    row_s("WRITTEN 00230023 CLOCKED; GATED: READ, WRITE", GREY);
    row_s("00470047; CLOCKED AGAIN: READ", GREY);
    uint32_t st = gated_state == 2 ? persist->g_stage : prev_g_stage;
    int now = gated_state == 2;
    if (!now && !st) {
        row_s(gated_state == 1 ? "RUNNING..." : "A: RUN (LAST: PHOTOGRAPH THE OTHER PAGES FIRST)", YELLOW);
        row_s("IF IT HANGS THE WATCHDOG RESETS IN ~3 S;", GREY);
        row_s("THIS PAGE THEN SHOWS WHERE IT STOPPED", GREY);
        return;
    }
    uint32_t before = now ? persist->g_before : prev_g_before, rd = now ? persist->g_read : prev_g_read,
             back = now ? persist->g_back : prev_g_back;
    l_init(&l); l_str(&l, now ? "THIS BOOT: " : "LAST BOOT: ");
    l_str(&l, st == 5 ? "COMPLETED" : st == 2 ? "HUNG AT THE GATED READ" : st == 3 ? "HUNG AT THE GATED WRITE" :
              st == 4 ? "HUNG UNGATING" : "STOPPED EARLY"); row(&l, st == 5 ? GREEN : RED);
    l_init(&l); l_str(&l, "CLOCKED BEFORE "); l_hex(&l, before, 8); row(&l, WHITE);
    if (st >= 3) { l_init(&l); l_str(&l, "GATED READ     "); l_hex(&l, rd, 8); row(&l, WHITE); }
    if (st == 5) {
        l_init(&l); l_str(&l, "CLOCKED AFTER  "); l_hex(&l, back, 8);
        l_str(&l, back == 0x00470047u ? " (GATED WRITE LANDED)" : back == 0x00230023u ? " (GATED WRITE LOST)" : "");
        row(&l, WHITE);
    }
}

/* ---- drawing ---------------------------------------------------------------------------------------------- */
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

static void draw_dma(void)
{
    static const char *const names[2] = { "DMAC1 60000000", "DMAC2 01070000" };
    struct line l;
    row_s("PART 1: DMACS AS THE LOADER LEFT THEM", CYAN);
    row_s("TWO READS 100 MS APART; MOVED = STILL RUNNING", GREY);
    for (int d = 0; d < 2; d++) {
        const struct dma_view *v = &dmas[d];
        l_init(&l); l_str(&l, names[d]);
        if (!v->read) { l_str(&l, v->clk_off ? " CLOCK OFF" : " IN RESET"); row(&l, WHITE); continue; }
        l_str(&l, " CHEN "); l_hex(&l, v->chen[0], 4); l_str(&l, " "); l_hex(&l, v->chen[1], 4);
        row(&l, (v->chen[0] | v->chen[1]) & 0xFFu ? YELLOW : GREEN);
        for (unsigned c = 0; c < 8u; c++) {
            if (!((v->chen[0] | v->chen[1]) & (1u << c))) continue;
            const struct dma_ch *x = &v->ch[c];
            int moved = x->sar[0] != x->sar[1] || x->dar[0] != x->dar[1];
            l_init(&l); l_str(&l, " CH"); l_dec(&l, c, 1); l_str(&l, " SAR "); l_hex(&l, x->sar[0], 8); l_str(&l, " ");
            l_hex(&l, x->sar[1], 8); row(&l, moved ? RED : WHITE);
            l_init(&l); l_str(&l, "     DAR "); l_hex(&l, x->dar[0], 8); l_str(&l, " "); l_hex(&l, x->dar[1], 8);
            row(&l, moved ? RED : WHITE);
            l_init(&l); l_str(&l, "     LLP "); l_hex(&l, x->llp, 8); l_str(&l, " CTL "); l_hex(&l, x->ctl_hi, 8);
            l_hex(&l, x->ctl_lo, 8); row(&l, WHITE);
            l_init(&l); l_str(&l, "     CFG "); l_hex(&l, x->cfg_hi, 8); l_hex(&l, x->cfg_lo, 8); row(&l, WHITE);
        }
    }
}

static void draw_rows(int pg)
{
    struct line l;
    l_init(&l); l_str(&l, "CYCLES/OP, BEST OF 3"); l_to(&l, 24); l_dec(&l, set_hz[0] / 1000000u, 1); l_str(&l, " MHZ");
    l_to(&l, 34); l_dec(&l, set_hz[1] / 1000000u, 1); l_str(&l, " MHZ"); row(&l, CYAN);
    for (unsigned i = 0; i < NIT; i++) {
        if (items[i].page != pg) continue;
        l_init(&l); l_str(&l, items[i].id); l_to(&l, 5); l_str(&l, items[i].name);
        for (int s = 0; s < 2; s++) {
            l_to(&l, s ? 34 : 24);
            if (!res[s][i].done) l_str(&l, "-");
            else if (res[s][i].err) { l_str(&l, "ERR "); l_dec(&l, (uint32_t)-res[s][i].err, 1); }
            else l_c(&l, res[s][i].c100);
        }
        row(&l, WHITE);
    }
    if (pg == 5) {
        l_init(&l); l_str(&l, "CORE B "); l_dec(&l, res[0][B_FIRST].hz / 1000000u, 1); l_str(&l, " / ");
        l_dec(&l, res[1][B_FIRST].hz / 1000000u, 1); l_str(&l, " MHZ, START "); l_dec(&l, (uint32_t)-b_rc[0], 1);
        l_str(&l, "/"); l_dec(&l, (uint32_t)-b_rc[1], 1); row(&l, GREY);
    }
    if (pg == 4) {
        static const char *const tn[2] = { "TEXT PX VOP", "TEXT PX RAM" };
        for (int k = 0; k < 2; k++) {
            l_init(&l); l_str(&l, k ? "T2" : "T1"); l_to(&l, 5); l_str(&l, tn[k]);
            for (int s = 0; s < 2; s++) {
                l_to(&l, s ? 34 : 24);
                if (!txt[s][k].done) l_str(&l, "-"); else l_c(&l, txt[s][k].c100);
            }
            row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "I1"); l_to(&l, 5); l_str(&l, "IDCT 8X8 /BLOCK");
        for (int s = 0; s < 2; s++) {
            l_to(&l, s ? 34 : 24);
            if (!idct_res[s].done) l_str(&l, "-"); else l_c(&l, idct_res[s].c100);
        }
        row(&l, WHITE);
    }
    row_s(timing_state == 3 ? "DONE: PHOTOGRAPH THIS PAGE" : "RUNNING", timing_state == 3 ? GREEN : YELLOW);
}

static void draw_card(int raw)
{
    static const char *const pn[CARD_PATTERNS] = { "A CMD17 SEQ", "B SEQ + 1MIB", "C 1MIB APART", "D SAME SECT",
                                                   "E CMD18 SEQ" };
    const struct card_res *r = &card_res;
    struct line l;
    if (r->state < 2) {
        row_s(r->state == 0 ? "PART 3: AFTER THE TIMING SETS" : r->state == 1 ? "PART 3: READING..." :
              r->state == -1 ? "PART 3: NO CARD" : r->state == -2 ? "PART 3: THE CARD DOES NOT ANSWER" :
              "PART 3: CARD TOO SMALL", r->state < 0 ? RED : YELLOW);
        return;
    }
    l_init(&l); l_str(&l, "CID MID "); l_hex(&l, r->mid, 2); l_str(&l, " OID "); l_hex(&l, r->oid, 4);
    l_str(&l, " PNM "); l_str(&l, r->pnm); row(&l, CYAN);
    l_init(&l); l_dec(&l, r->sectors / 2048u, 1); l_str(&l, " MIB, "); l_dec(&l, r->clk_hz / 1000000u, 1);
    l_str(&l, " MHZ X"); l_dec(&l, r->width, 1); l_str(&l, r->hs ? " HS" : ""); l_str(&l, ", BASE ");
    l_dec(&l, r->base, 1); row(&l, GREY);
    if (!raw) {
        row_s("US: MIN P10 P50 P90 MAX MEAN", CYAN);
        for (int k = 0; k < CARD_PATTERNS; k++) {
            const struct card_pat *p = &r->pat[k];
            l_init(&l); l_str(&l, pn[k]); l_to(&l, 13);
            const uint16_t v[6] = { p->min, p->p10, p->p50, p->p90, p->max, p->mean };
            for (int j = 0; j < 6; j++) { l_dec(&l, v[j], 1); l_str(&l, " "); }
            if (p->err) { l_str(&l, "ERR "); l_dec(&l, (uint32_t)-p->err, 1); }
            row(&l, p->err ? RED : WHITE);
        }
        l_init(&l); l_str(&l, "B FAR READS MEAN "); l_dec(&l, r->pat[1].far_mean, 1); l_str(&l, " MAX ");
        l_dec(&l, r->pat[1].far_max, 1); row(&l, WHITE);
        for (int k = 0; k < 2; k++) {
            row_s(k ? "B MEAN BY LBA MOD 16 (0-7, 8-15):" : "A MEAN BY LBA MOD 16 (0-7, 8-15):", CYAN);
            for (int h = 0; h < 2; h++) {
                l_init(&l);
                for (int o = 8 * h; o < 8 * h + 8; o++) { l_dec(&l, r->pat[k].off_mean[o], 1); l_str(&l, " "); }
                row(&l, WHITE);
            }
        }
        return;
    }
    /* every command's own time: A's and B's first 64, then C's first 24 (us; the log keeps nothing more) */
    static const int show[3] = { 64, 64, 24 };
    for (int k = 0; k < 3; k++) {
        l_init(&l); l_str(&l, pn[k]); l_str(&l, ", EACH COMMAND US:"); row(&l, CYAN);
        for (int i = 0; i < show[k]; i += 8) {
            l_init(&l);
            for (int j = i; j < i + 8 && j < show[k]; j++) { l_dec(&l, r->pat[k].us[j], 4); l_str(&l, " "); }
            row(&l, WHITE);
        }
    }
}

static void l_pdn(struct line *l, const struct pdn_case *c)
{
    if (!c->done) { l_str(l, "-"); return; }
    if (c->err) { l_str(l, "ERR "); l_dec(l, (uint32_t)-c->err, 1); return; }
    if (c->us == 0xFFFFFFFFu) l_str(l, "NEVER");
    else { l_dec(l, c->us / 1000u, 1); l_str(l, "."); l_dec(l, c->us % 1000u / 100u, 1); l_str(l, " MS"); }
    if (c->restarted) { l_str(l, " (TX ON AT "); l_dec(l, c->restart_us / 1000u, 1); l_str(l, ")"); }
}
static void draw_audio(int pll)
{
    const struct audio_res *r = &audio_res;
    struct line l;
    if (r->state < 2) {
        row_s(r->state == 0 ? "PARTS 6: AFTER THE CARD READS" : r->state == 1 ? "PARTS 6: RUNNING (EARPHONES OUT)" :
              r->state == -1 ? "PARTS 6: NO CS43198" : "PARTS 6: DAC SET-UP FAILED", r->state < 0 ? RED : YELLOW);
        return;
    }
    if (!pll) {
        static const char *const cn[AUD_CASES] = { "TX OFF AT MUTE", "TX OFF AFTER RAMP", "TX 100MS OFF, ON" };
        row_s("PART 6: PDN_HP -> PDN_DONE (1 MS POLLS)", CYAN);
        for (int k = 0; k < AUD_CASES; k++) { l_init(&l); l_str(&l, cn[k]); l_to(&l, 19); l_pdn(&l, &r->c6[k]); row(&l, WHITE); }
        row_s("6A: 0XFF FROM -40 DB, PDN_HP AT ONCE:", CYAN);
        for (int k = 0; k < AUD_RATES; k++) {
            l_init(&l); l_dec(&l, audio_rates[k] / 100u, 1); l_str(&l, "00 HZ"); l_to(&l, 19); l_pdn(&l, &r->rate[k]);
            row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "48K FROM -20 DB"); l_to(&l, 19); l_pdn(&l, &r->from20); row(&l, WHITE);
        row_s("FROM -14 DB: +6 CODES / 3 MS, AGAINST ONE WRITE", CYAN);
        static const char *const fn[2] = { "48K", "44.1K" };
        for (int k = 0; k < 2; k++) {
            l_init(&l); l_str(&l, fn[k]); l_str(&l, " STEP "); l_to(&l, 12); l_pdn(&l, &r->step[k]); row(&l, WHITE);
            l_init(&l); l_str(&l, fn[k]); l_str(&l, " ONE "); l_to(&l, 12); l_pdn(&l, &r->single[k]); row(&l, WHITE);
        }
        return;
    }
    for (int k = 0; k < 2; k++) {
        const struct pll_scan *p = k ? &r->fam : &r->cold;
        l_init(&l); l_str(&l, k ? "6B: 44.1 -> 48 KHZ" : "6B: COLD START 44.1 KHZ"); l_str(&l, ", CALL ");
        l_dec(&l, p->set_us, 1); l_str(&l, " US"); row(&l, CYAN);
        int any = 0;
        for (unsigned w = 0; w < AUD_PLL_WORDS; w++) {
            if (p->first[w] == p->last[w]) continue;
            any = 1;
            l_init(&l); l_str(&l, " +"); l_hex(&l, 0x200u + 4u * w, 3); l_str(&l, " "); l_hex(&l, p->first[w], 8);
            l_str(&l, ">"); l_hex(&l, p->last[w], 8); l_str(&l, " AT "); l_dec(&l, p->changed_us[w], 1); l_str(&l, " US");
            row(&l, YELLOW);
        }
        if (!any) row_s(" NO BIT CHANGED IN 10 MS AFTER THE CALL", WHITE);
        l_init(&l); l_str(&l, " 200-21C:");
        for (unsigned w = 0; w < 8u; w++) { l_str(&l, " "); l_hex(&l, p->last[w] & 0xFFu, 2); }
        row(&l, GREY);
    }
    row_s("PART 7: DAC REG OVER I2C, US MIN/MEAN/MAX", CYAN);
    l_init(&l); l_str(&l, " WRITE "); l_dec(&l, r->w_min, 1); l_str(&l, "/"); l_dec(&l, r->w_mean, 1); l_str(&l, "/");
    l_dec(&l, r->w_max, 1); l_str(&l, "  READ "); l_dec(&l, r->r_min, 1); l_str(&l, "/"); l_dec(&l, r->r_mean, 1);
    l_str(&l, "/"); l_dec(&l, r->r_max, 1); row(&l, WHITE);
    l_init(&l); l_str(&l, " I2C1 CLKDIV "); l_hex(&l, r->i2c_clkdiv, 8); l_str(&l, " PCLK "); l_dec(&l, r->pclk_hz / 1000u, 1);
    l_str(&l, " KHZ"); row(&l, WHITE);
}

#define NPAGES 11
static int page;
static void draw_page(void)
{
    static const char *const names[NPAGES] = { "DMAC ENTRY", "K ROWS", "IRQ + DIV", "MIX + VOP", "CORE B", "CARD", "CARD RAW",
                                                 "DAC", "PLL", "GATED CLK", "LOG" };
    struct line l;
    /* no flicker (design review D5): the whole panel is cleared only when the page changes; otherwise the rows
       (padded to the full width, always at the same heights) draw over themselves and only what is below the
       last row is cleared */
    static int drawn = -1;
    if (page != drawn) panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    drawn = page;
    row_y = 4;
    l_init(&l); l_str(&l, "T22 "); l_str(&l, names[page]); l_str(&l, "  PAGE "); l_dec(&l, (uint32_t)page + 1u, 1);
    l_str(&l, "/11 FN: PAGE"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "PREV "); l_hex(&l, prev_code, 2); l_str(&l, " PH "); l_hex(&l, prev_phase, 2);
    l_str(&l, " BOOT "); l_dec(&l, boots, 1); l_str(&l, " CLK "); l_dec(&l, rk_clk_sys_hz() / 1000000u, 1);
    l_str(&l, " MHZ"); row(&l, prev_code ? RED : GREEN);
    if (page == 0) draw_dma();
    else if (page < 5) draw_rows(page + 1);
    else if (page < 7) draw_card(page == 6);
    else if (page < 9) draw_audio(page == 8);
    else if (page == 9) draw_gated();
    else {
        row_s("LOG:", CYAN);
        uint32_t nlog = log_head < LOG_N ? log_head : LOG_N;
        uint32_t fit = row_y < PANEL_H - 12 ? (uint32_t)(PANEL_H - 12 - row_y) / 9u : 0u;
        if (nlog > fit) nlog = fit;
        for (uint32_t i = log_head - nlog; i < log_head; i++) {
            l_init(&l); l_str(&l, logbuf[i % LOG_N]); row(&l, WHITE);
        }
    }
    if (row_y < PANEL_H) panel_fill(0, row_y, PANEL_W - 1, PANEL_H - 1, BLACK);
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
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 250u * MS, &got);
        struct input_event e;
        int force = 0;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            force = 1;
            if (e.key == KEY_SELECT) page = (page + 1) % NPAGES;
            if (e.key == KEY_A && page == 9 && timing_state == 3 && audio_res.state == 2 && !gated_state)
                gated_cmd = 1;
        }
        uint32_t t = (uint32_t)(port_now() / MS);
        if (!vop_quiet && (force || t - last >= 500u)) {
            draw_page();
            last = t;
        }
    }
}

/* ---- start ------------------------------------------------------------------------------------------------ */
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
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);   /* JTAG off: the LCD reset pin is a GPIO (as T10) */
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);       /* the card's pins as T11 */
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);

    if (persist->magic == PERSIST_MAGIC) {
        prev_code = persist->code;
        prev_phase = persist->phase;
        boots = ++persist->boots;
        prev_g_stage = persist->g_stage;
        prev_g_before = persist->g_before;
        prev_g_read = persist->g_read;
        prev_g_back = persist->g_back;
    } else {
        prev_code = prev_phase = 0;
        boots = persist->boots = 1;
        prev_g_stage = 0;
    }
    persist->g_stage = 0;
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

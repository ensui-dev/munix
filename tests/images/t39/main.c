/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T39: three questions the emulator has about the chip, by itself (docs/t39.md, docs/autorun.md).
 *   1  are register writes lost right after a clock change, and for how long?
 *   2  what does each kind of restart leave in the blocks, and do core B and a DMA copy run on over it?
 *   3  does the watchdog count on evenly over a restart, and how long is its second period?
 * It changes only registers of blocks that are off or idle, and puts them back. It writes its log to the internal flash.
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
#include "rknanod/timer.h"
#include "rknanod/wdt.h"
#include "rknanod/dmac.h"
#include "rknanod/vop.h"
#include "rknanod/mailbox.h"
#include "rknanod/usbotg.h"
#include "munix/autorun.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_coreb.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define WDT(r) REG32(RK_WDT_BASE + (r))
#define DMA(r) DMAC_REG(RK_DMAC1_BASE, r)
#define NOW()  REG32(TIMER_CH(1) + TIMER_CUR0)   /* 24 MHz, counts down, runs for ever: the kernel's clock */
#define DMACH  4u                                /* (the display, the cards and I2S have others) */

/* ---- kept over a restart ------------------------------------------------------------------------------------------------ */
#define MAGIC 0x54333931u                        /* "T391" */
#define NBLOCK 12u
#define NWAY 4u
#define NWD 700u
enum { P_IDLE, P_LEFT, P_OVER, P_OVER_DONE, P_PLAIN_DONE };      /* what the next start has to do */
struct left { uint32_t set[NBLOCK], got[NBLOCK], closed, tick, back, tctl, b0, b1, bn0, bn1, bset, bclosed, d0, d1, dset, chen, bheld; };
struct wd { uint32_t n, every, t[NWD], c[NWD]; };
struct persist { uint32_t magic, phase, way, tick, count, cr, lla[5], dma_word; struct left left[NWAY]; struct wd wd; };
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T39_PERSIST_BASE;
_Static_assert(sizeof(struct persist) <= CFG_BUF_T39_PERSIST_SIZE, "persist");

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

static int gated(unsigned id) { return (int)((CRU_REG(CRU_CLKGATE_CON(id >> 4)) >> (id & 15u)) & 1u); }
static int held(unsigned id) { return (int)((CRU_REG(CRU_SOFTRST_CON(id >> 4)) >> (id & 15u)) & 1u); }
static void wait_us(uint32_t us) { uint32_t t = NOW(); while (t - NOW() < us * 24u) { } }

/* ---- 1: register writes right after a clock change ------------------------------------------------------------------------ */
#define CYC()  REG32(SYST_CVR)                   /* the processor's own cycles, counts down; the kernel leaves SysTick alone */
#define TRIALS 20u
enum { C_ALL, C_MODE, C_APB, C_UP, C_HALF, CHANGES };
static const char *const change_name[CHANGES] = { "200>24, APB /8>2", "200>24", "APB 3>12 AT 24", "24>200", "200>100" };
static const uint8_t change_mhz[CHANGES] = { 24, 24, 24, 200, 100 };
enum { R_GRF, R_CRU, R_GPIO, R_TIMER, R_I2C, TARGETS };
static const char *const target_name[TARGETS] = { "GRF", "CRU", "GPIO", "TIMER", "I2C" };
static const uint8_t delay_us[8] = { 0, 1, 2, 5, 10, 20, 50, 100 };
static uint8_t lost[CHANGES][TARGETS][2][8];
#define PVTM   GRF_REG(GRF_PVTM_CON0)            /* a speed meter that is off: its divider, bits 10:4, is free */
#define SPIDIV CRU_REG(CRU_CLKSEL_CON(8))        /* the clock of SPI0, which the board doesn't use: bits 5:0 */
#define GPOL   REG32(RK_GPIO0_BASE + GPIO_INT_POLARITY)      /* no pin of this port may interrupt */
#define TLOAD  REG32(TIMER_CH(0) + TIMER_LOAD0)  /* the kernel's alarm: borrowed for single tries */
#define IDIV   REG32(RK_I2C0_BASE + 4u)          /* the bus is idle */

static void to_200(void)                         /* the PLL stays locked and the RAM's extra cycles stay on throughout */
{
    CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 0u);
    cpu_dsb();
    wait_us(20);
    CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(7u, 0u);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, 3u << 8);
    cpu_dsb();
    wait_us(20);
    CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 1u);
    cpu_dsb();
    wait_us(30);
}
static int trial(unsigned ch, unsigned tg, int dsb, unsigned d)
{
    uint32_t cycles = delay_us[d] * (uint32_t)change_mhz[ch];
    to_200();
    if (ch == C_APB || ch == C_UP) { CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 0u); cpu_dsb(); wait_us(20); }
    PVTM = RK_MASKED(0x7F0u, 0u); SPIDIV = RK_MASKED(0x3Fu, 7u); GPOL = 0; IDIV = 0x00060006u;
    if (tg == R_TIMER) { REG32(TIMER_CH(0) + TIMER_CTRL) = 0; TLOAD = 0; }
    cpu_dsb();
    wait_us(20);
    volatile uint32_t *reg = ch == C_APB ? &CRU_REG(CRU_CLKSEL_CON(1)) : ch == C_HALF ? &CRU_REG(CRU_CLKSEL_CON(0)) : &CRU_REG(CRU_MODE_CON);
    uint32_t val = ch == C_APB ? RK_MASKED(0x0300u, 1u << 8) : ch == C_HALF ? RK_MASKED(7u, 1u) : ch == C_UP ? RK_MASKED(1u, 1u) : RK_MASKED(1u, 0u);
    *reg = val;
    if (ch == C_ALL) { CRU_REG(CRU_CLKSEL_CON(0)) = RK_MASKED(7u, 0u); CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, 1u << 8); }
    if (dsb) cpu_dsb();
    if (cycles) { uint32_t t0 = CYC(); while (((t0 - CYC()) & 0xFFFFFFu) < cycles) { } }
    switch (tg) {
    case R_GRF:   PVTM = RK_MASKED(0x10u, 0x10u); PVTM = RK_MASKED(0x20u, 0x20u); PVTM = RK_MASKED(0x40u, 0x40u); break;
    case R_CRU:   SPIDIV = RK_MASKED(0x3Fu, 0x2Au); break;
    case R_GPIO:  GPOL = 0x5Au; break;
    case R_TIMER: TLOAD = 0x5A5A1234u; break;
    default:      IDIV = 0x00110022u; break;
    }
    cpu_dsb();
    wait_us(200);
    switch (tg) {
    case R_GRF:   { uint32_t v = ~PVTM; return (int)(((v >> 4) & 1u) + ((v >> 5) & 1u) + ((v >> 6) & 1u)); }      /* how many of the three */
    case R_CRU:   return (SPIDIV & 0x3Fu) != 0x2Au;
    case R_GPIO:  return (GPOL & 0xFFu) != 0x5Au;
    case R_TIMER: return TLOAD != 0x5A5A1234u;
    default:      return IDIV != 0x00110022u;
    }
}
/* the kernel's alarm rings at once: the kernel then sets its next one itself. Written until it reads back: these writes come
   30 us after a clock change too */
static uint32_t alarm_again;
static void alarm_back(void)
{
    for (unsigned i = 0; i < 20u; i++) {
        REG32(TIMER_CH(0) + TIMER_CTRL) = 0;
        REG32(TIMER_CH(0) + TIMER_INTSTATUS) = 1u;
        TLOAD = 2400u;
        REG32(TIMER_CH(0) + TIMER_LOAD1) = 0;
        cpu_dsb();
        if (TLOAD == 2400u && !REG32(TIMER_CH(0) + TIMER_LOAD1)) {
            REG32(TIMER_CH(0) + TIMER_CTRL) = TIMER_CTRL_EN | TIMER_CTRL_INT_UNMASK;
            cpu_dsb();
            if (REG32(TIMER_CH(0) + TIMER_CTRL) == (TIMER_CTRL_EN | TIMER_CTRL_INT_UNMASK)) return;
        }
        alarm_again++;
        wait_us(20);
    }
}
static int lost_writes(void)
{
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    tl_note("1 WRITES RIGHT AFTER A CLOCK CHANGE");
    k_sleep(30u * MS);
    rk_vop_timing(4, 16, 4);
    cru_gate(CLK_PCLK_I2C(0), 0); cru_gate(CLK_PCLK_GPIO0, 0); cru_gate(CLK_PCLK_TIMER, 0);
    cru_reset(RST_I2C(0), 0); cru_reset(RST_GPIO0, 0);
    REG32(SYST_RVR) = 0xFFFFFFu;
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_CLKSOURCE;
    uint32_t pvtm = PVTM, spidiv = SPIDIV, gpol = GPOL, idiv = IDIV;
    uint32_t c = port_crit_enter();
    int rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    if (rc) { tl_note("   200 MHZ: FAILED"); return 0; }
    unsigned sum = 0, n = 0;
    for (unsigned row = 0; row < CHANGES * TARGETS; row++) {     /* the alarm timer's rows last; each row goes into the log at once */
        unsigned last = CHANGES * (TARGETS - 1u), ch = row < last ? row / (TARGETS - 1u) : row - last;
        unsigned tg = row < last ? row % (TARGETS - 1u) : (unsigned)R_TIMER, any = 0;
        if (row < last && tg >= R_TIMER) tg++;
        for (unsigned i = 0; i < 16u; i++) {
            autorun_step(0x10000u | ch << 12 | tg << 8 | i);
            for (unsigned k = 0; k < TRIALS; k++, n++) {
                c = port_crit_enter();
                int l = trial(ch, tg, (int)(i >> 3), i & 7u);
                to_200();
                if (tg == R_TIMER) alarm_back();
                port_crit_exit(c);
                lost[ch][tg][i >> 3][i & 7u] = (uint8_t)(lost[ch][tg][i >> 3][i & 7u] + (unsigned)l);
                any += (unsigned)l;
            }
            port_wd_kick();                      /* not left to the kernel: nothing here waits for its alarm */
        }
        sum += any;
        for (unsigned b = 0; any && b < 2u; b++) {
            unsigned these = 0;
            for (unsigned d = 0; d < 8u; d++) these += lost[ch][tg][b][d];
            if (!these) continue;
            tl_line("   "); tl_str(change_name[ch]); tl_str(" "); tl_str(target_name[tg]); tl_str(b ? ", DSB" : ""); tl_end();
            tl_line("    "); for (unsigned d = 0; d < 8u; d++) { tl_str(" "); tl_dec(lost[ch][tg][b][d]); } tl_end();
        }
    }
    c = port_crit_enter();                       /* back to the crystal, and every register as it was */
    CRU_REG(CRU_MODE_CON) = RK_MASKED(1u, 0u);
    cpu_dsb(); wait_us(20);
    CRU_REG(CRU_CLKSEL_CON(1)) = RK_MASKED(0x0300u, 1u << 8);
    cpu_dsb(); wait_us(200);
    PVTM = RK_MASKED(0x7FFu, pvtm); SPIDIV = RK_MASKED(0x3Fu, spidiv); GPOL = gpol; IDIV = idiv;
    cpu_dsb();
    port_crit_exit(c);
    REG32(SYST_CSR) = 0;
    input_set_core_hz(rk_clk_sys_hz());
    tl_line("   LOST "); tl_dec(sum); tl_str(" IN "); tl_dec(n); tl_str(" TRIES"); tl_end();
    if (alarm_again) { tl_line("   THE ALARM WRITTEN AGAIN: "); tl_dec(alarm_again); tl_end(); }
    if (sum) tl_note("   (AFTER 0 1 2 5 10 20 50 100 US, 20 EACH)");
    return 1;
}

/* ---- 2: what a restart leaves ------------------------------------------------------------------------------------------------ */
#define NOID 0xFFu
static const struct block { const char *name; uint32_t addr, val; uint8_t gate, gate2, rst; } block[NBLOCK] = {
    { "GRF SPARE", RK_GRF_BASE + GRF_PVTM_CON0 + 4u, 0x00A55A00u, NOID, NOID, NOID },
    { "I2C0 CLKDIV", RK_I2C0_BASE + 4u, 0x00110022u, CLK_PCLK_I2C(0), NOID, RST_I2C(0) },
    { "UART0 SCR", RK_UART0_BASE + 0x1Cu, 0x5Au, 0x88u, 0x1Cu, 0x07u },
    { "SPI0 BAUD", RK_SPI0_BASE + 0x10u, 0x0124u, 0x86u, 0x1Au, 0x05u },
    { "PWM1 PERIOD", RK_PWM1_BASE + 0x34u, 0x1234u, 0x91u, NOID, 0x18u },
    { "I2S1 TXCR", RK_I2S1_BASE, 0x17u, CLK_PCLK_I2S1, NOID, RST_I2S1 },
    { "TIMER0 LOAD", TIMER_CH(0) + TIMER_LOAD0, 0x5A5AA5A5u, CLK_PCLK_TIMER, NOID, NOID },
    { "GPIO0 POL", RK_GPIO0_BASE + GPIO_INT_POLARITY, 0x5Au, CLK_PCLK_GPIO0, NOID, RST_GPIO0 },
    { "MAILBOX", RK_MAILBOX_BASE_ADDR + MBOX_A2B_DAT(3), 0x5A5A1234u, CLK_PCLK_MAILBOX, NOID, RST_MAILBOX },
    { "VOP TIMING", RK_VOP_BASE + VOP_MCU_TIMING, VOP_TIMING(7, 7, 7), CLK_HCLK_VOP, NOID, RST_LCDC },
    { "DMA CH3 SAR", RK_DMAC1_BASE + DMAC_CH(3) + DMAC_SAR, 0x03001000u, CLK_HCLK_DMA, NOID, RST_SYSDMA },
    { "USB DCFG", RK_USB_BASE + USB_DCFG, 0x55u << 4, CLK_HCLK_USBC, CLK_USBPHY, RST_USBOTG },
};
static const char *const way_name[NWAY] = { "SYSRESETREQ", "CRU GLOBAL", "WATCHDOG", "OUR USUAL RESTART" };

/* core B: the time into one word, its rounds into the next, for ever. A restart of core B would begin at round 1 */
__asm(".section .rodata.t39_b,\"a\"\n.balign 4\n.global t39_b_start\nt39_b_start:\n"
      ".word 0x01001800\n.rept 15\n.word 0x01000041\n.endr\n"
      ".thumb\n.syntax unified\n"
      "ldr r0, 2f\nldr r1, 3f\nmovs r2, #0\n"
      "1: ldr r3, [r0]\nstr r3, [r1]\nadds r2, r2, #1\nstr r2, [r1, #4]\nb 1b\n"
      ".balign 4\n2: .word 0x400E0028\n3: .word 0x01001000\n.global t39_b_end\nt39_b_end:\n.previous\n");
extern const uint32_t t39_b_start[], t39_b_end[];
#define BWORD(n) REG32(RK_HIGHRAM0_BASE + 0x1000u + 4u * (n))
static int high_open(void)                       /* may core A read HIGHRAM? with a clock off or a reset on the bus would hang */
{
    static const uint8_t clk[] = { CLK_HCLK_CAL_CORE, CLK_HIRAM(0), CLK_HIRAM_IF, CLK_HCLK_HIGH, CLK_HIGH_MATRIX, CLK_ASYNC_BRG };
    static const uint8_t rst[] = { RST_HIGH_MATRIX, RST_HIGHRAM0, RST_ASYNC_BRG };
    if (!rk_coreb_powered()) return 0;
    for (unsigned i = 0; i < sizeof clk; i++) if (gated(clk[i])) return 0;
    for (unsigned i = 0; i < sizeof rst; i++) if (held(rst[i])) return 0;
    return 1;
}
static void __attribute__((noreturn)) restart(unsigned way)
{
    volatile struct left *l = &pers->left[way];
    cpu_irq_disable();
    REG32(SYST_CSR) = 0;
    for (unsigned i = 0; i < sizeof *l / 4u; i++) ((volatile uint32_t *)l)[i] = 0;
    REG32(TIMER_CH(0) + TIMER_CTRL) = 0;         /* the alarm: its load register is one of the blocks' */
    for (unsigned i = 0; i < NBLOCK; i++) {
        const struct block *b = &block[i];
        if (b->gate != NOID) cru_gate(b->gate, 0);
        if (b->gate2 != NOID) cru_gate(b->gate2, 0);
        if (b->rst != NOID) cru_reset(b->rst, 0);
        if (i == NBLOCK - 1u) { cru_gate(CLK_USBPHY, 0); cru_reset(RST_USBPHY, 0); cru_reset(RST_USBGLB, 0); }
        cpu_dsb();
        wait_us(50);
        REG32(b->addr) = b->val;
        cpu_dsb();
        wait_us(5);
        l->set[i] = REG32(b->addr);
    }
    if (rk_coreb_power_on(24000u * 10u, 0) == 0) {
        const uint32_t *s = t39_b_start;
        for (unsigned i = 0; &s[i] < t39_b_end; i++) REG32(RK_HIGHRAM0_BASE + 4u * i) = s[i];
        BWORD(0) = BWORD(1) = 0;
        rk_coreb_release();
        wait_us(1000);
        l->bset = BWORD(1);
    }
    /* a DMA chain that points to itself: the time, again and again, into one word that no one else uses */
    DMA(DMAC_CFG_REG) = 1u;
    DMA(DMAC_CHEN_REG) = 0x100u << DMACH;
    uint32_t lo = DMAC_CTL_DST_WIDTH(2) | DMAC_CTL_SRC_WIDTH(2) | DMAC_CTL_DINC_FIXED | DMAC_CTL_SINC_FIXED | DMAC_CTL_TT_M2M
                | DMAC_CTL_LLP_DST_EN | DMAC_CTL_LLP_SRC_EN;
    pers->lla[0] = TIMER_CH(1) + TIMER_CUR0;
    pers->lla[1] = (uint32_t)(uintptr_t)&pers->dma_word;
    pers->lla[2] = (uint32_t)(uintptr_t)&pers->lla[0];
    pers->lla[3] = lo;
    pers->lla[4] = DMAC_CTL_HI_BLOCK_TS(64);
    pers->dma_word = 0;
    cpu_dsb();
    DMA(DMAC_CH(DMACH) + DMAC_SAR) = pers->lla[0];
    DMA(DMAC_CH(DMACH) + DMAC_DAR) = pers->lla[1];
    DMA(DMAC_CH(DMACH) + DMAC_LLP) = pers->lla[2];
    DMA(DMAC_CH(DMACH) + DMAC_CTL_LO) = lo;
    DMA(DMAC_CH(DMACH) + DMAC_CTL_HI) = pers->lla[4];
    DMA(DMAC_CH(DMACH) + DMAC_CFG_LO) = DMAC_CFG_HS_SEL_DST | DMAC_CFG_HS_SEL_SRC;       /* (the lowest priority) */
    DMA(DMAC_CH(DMACH) + DMAC_CFG_HI) = 0;
    DMA(DMAC_CHEN_REG) = 0x101u << DMACH;
    cpu_dsb();
    wait_us(1000);
    uint32_t a = pers->dma_word;
    wait_us(100);
    l->dset = a && pers->dma_word != a;
    WDT(WDT_TORR) = way == 2u ? 0u : 12u;        /* (a restart that hangs ends by itself) */
    WDT(WDT_CR) = WDT_CR_PULSE(7u) | WDT_CR_EN;
    WDT(WDT_CRR) = WDT_KICK;
    pers->way = way;
    pers->phase = P_LEFT;
    autorun_planned();
    l->tick = NOW();
    cpu_dsb();
    if (way == 1u) { CRU_REG(CRU_GLB_SRST_FST) = CRU_GLB_SRST_MAGIC; cpu_dsb(); }
    if (way == 3u) rk_reboot(0);
    if (way == 0u) cpu_system_reset();           /* nothing prepared: no block's own reset before it */
    for (;;) { }
}
/* the next start, before anything is set up */
static void found(volatile struct left *l)
{
    l->back = NOW();
    l->tctl = REG32(TIMER_CH(1) + TIMER_CTRL);
    l->bheld = (uint32_t)held(RST_CAL_CORE);
    if (!high_open()) l->bclosed = 1;
    else { l->b0 = BWORD(0); l->bn0 = BWORD(1); for (volatile unsigned i = 0; i < 1000u; i++) { } l->b1 = BWORD(0); l->bn1 = BWORD(1); }
    l->chen = gated(CLK_HCLK_DMA) || held(RST_SYSDMA) ? 0xFFFFu : DMA(DMAC_CHEN_REG);
    l->d0 = pers->dma_word;
    for (volatile unsigned i = 0; i < 1000u; i++) { }
    l->d1 = pers->dma_word;
    for (unsigned i = 0; i < NBLOCK; i++) {
        const struct block *b = &block[i];
        int shut = (b->gate != NOID && gated(b->gate)) || (b->gate2 != NOID && gated(b->gate2)) || (b->rst != NOID && held(b->rst));
        if (i == NBLOCK - 1u) shut |= held(RST_USBGLB) || held(RST_USBPHY);
        if (shut) l->closed |= 1u << i; else l->got[i] = REG32(b->addr);
    }
}
static void stop_all(void)                       /* core B and the DMA, however the start found them */
{
    cru_gate(CLK_HCLK_DMA, 0);
    cru_reset(RST_SYSDMA, 1);
    cru_reset(RST_CAL_CORE, 1);
    cpu_dsb();
    for (volatile unsigned i = 0; i < 100u; i++) { }
    cru_reset(RST_SYSDMA, 0);
    for (unsigned i = 1; i < NBLOCK; i++)        /* each block back to its reset values, the timers excepted */
        if (block[i].rst != NOID && block[i].rst != RST_SYSDMA && block[i].rst != RST_GPIO0) {
            cru_reset(block[i].rst, 1); cpu_dsb(); for (volatile unsigned k = 0; k < 50u; k++) { } cru_reset(block[i].rst, 0);
        }
    if (!gated(CLK_PCLK_GPIO0) && !held(RST_GPIO0)) GPOL = 0;
    GRF_REG(GRF_PVTM_CON0 + 4u) = 0;
    TLOAD = 0;
    cpu_dsb();
}
static int log_left(unsigned way)
{
    volatile struct left *l = &pers->left[way];
    int ran = (l->tctl & TIMER_CTRL_EN) && l->back < l->tick;
    tl_line("2 "); tl_str(way_name[way]); tl_str(": "); if (ran) { tl_dec((l->tick - l->back) / 24000u); tl_str(" MS"); } else tl_str("TIMER CLEARED"); tl_end();
    for (unsigned i = 0; i < NBLOCK; i++) {
        tl_line("   "); tl_str(block[i].name); tl_str(" ");
        if (l->set[i] != block[i].val) { tl_str("DIDN'T TAKE "); tl_hex(l->set[i], 8); }
        else if (l->closed >> i & 1u) tl_str("CLOSED");
        else if (l->got[i] == l->set[i]) tl_str("KEPT");
        else tl_hex(l->got[i], 8);
        tl_end();
    }
    tl_line("   CORE B "); tl_dec(l->bset);
    if (l->bclosed) tl_str(" CLOSED"); else { tl_str(" THEN "); tl_dec(l->bn0); tl_str(" "); tl_dec(l->bn1); }
    tl_str(l->bheld ? " HELD" : " FREE"); tl_end();
    if (!l->bclosed) { tl_line("   ITS LAST TIME "); tl_hex(l->b0, 8); tl_str(" "); tl_hex(l->b1, 8); tl_end(); }
    tl_line("   DMA "); tl_str(l->dset ? "RAN" : "DIDN'T RUN"); tl_str(" CHEN "); tl_hex(l->chen & 0xFFFFu, 4); tl_end();
    tl_line("   ITS LAST TIME "); tl_hex(l->d0, 8); tl_str(" "); tl_hex(l->d1, 8); tl_end();
    tl_line("   RESET AT "); tl_hex(l->tick, 8); tl_str(" START AT "); tl_hex(l->back, 8); tl_end();
    return l->bset && l->dset;
}

/* ---- 3: the watchdog ------------------------------------------------------------------------------------------------------------ */
static void watch(uint32_t t0)                   /* interrupts off, no kick: its count every 10 ms until it resets the chip */
{
    volatile struct wd *w = &pers->wd;
    w->n = 0;
    for (uint32_t i = 0; i < NWD; i++) {
        uint32_t c = WDT(WDT_CCVR), t = NOW();
        w->t[i] = t0 - t;
        w->c[i] = c;
        w->n = i + 1u;
        while (t0 - NOW() < (i + 1u) * 240000u) { }
    }
}
static void wd_arm(void)
{
    cpu_irq_disable();
    REG32(SYST_CSR) = 0;
    WDT(WDT_TORR) = 9u;
    WDT(WDT_CR) = WDT_CR_PULSE(7u) | WDT_CR_RMOD_IRQ | WDT_CR_EN;
    WDT(WDT_CRR) = WDT_KICK;
    (void)WDT(WDT_EOI);
    autorun_planned();
    cpu_dsb();
    pers->cr = WDT(WDT_CR);
    pers->count = WDT(WDT_CCVR);
    pers->tick = NOW();
}
static uint32_t khz(unsigned a, unsigned b)      /* how fast it counted between two entries */
{
    volatile struct wd *w = &pers->wd;
    uint32_t dt = w->t[b] - w->t[a], dc = w->c[a] - w->c[b];
    return dt ? (uint32_t)((uint64_t)dc * 24000u / dt) : 0;
}
static int log_wd(int over)
{
    volatile struct wd *w = &pers->wd;
    unsigned n = w->n > NWD ? 0 : w->n, up = 0, turns = 0;
    tl_note(over ? "3 WATCHDOG OVER A RESTART" : "3 WATCHDOG, NO RESTART");
    tl_line("   CR "); tl_hex(pers->cr, 2); tl_str(" COUNT "); tl_hex(pers->count, 8); tl_str(" AT THE START"); tl_end();
    if (!n) { tl_note("   NO ENTRIES"); return 0; }
    tl_line("   FIRST "); tl_hex(w->c[0], 8); tl_str(" AFTER "); tl_dec(w->t[0] / 24u); tl_str(" US"); tl_end();
    for (unsigned i = 1; i < n; i++)
        if (w->c[i] > w->c[i - 1u]) {            /* it began its period anew */
            tl_line("   "); tl_dec(khz(up, i - 1u)); tl_str(" KHZ, ANEW AT "); tl_dec(w->t[i] / 24000u); tl_str(" MS: "); tl_hex(w->c[i], 8); tl_end();
            up = i;
            if (++turns > 6u) break;
        }
    tl_line("   "); tl_dec(khz(up, n - 1u)); tl_str(" KHZ, LAST "); tl_hex(w->c[n - 1u], 8); tl_str(" AT "); tl_dec(w->t[n - 1u] / 24000u); tl_str(" MS"); tl_end();
    return n < NWD;
}

/* ---- all of it --------------------------------------------------------------------------------------------------------------------- */
static struct k_task t_test;
static uint32_t s_test[1024] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("IT RUNS BY ITSELF");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    uint32_t was = pers->phase, way = pers->way;
    static int good;
    pers->phase = P_IDLE;
    if (was == P_LEFT && way < NWAY) {
        autorun_step(2u + way);
        (void)log_left(way);
        k_sleep(300u * MS);
        if (way + 1u < NWAY) restart(way + 1u);
        autorun_step(6);                         /* the watchdog, over our usual restart, which into an image leaves it on */
        pers->phase = P_OVER;
        wd_arm();
        rk_reboot(0);
    }
    if (was == P_OVER_DONE) {
        autorun_step(7);
        pers->way = (uint32_t)log_wd(1);
        k_sleep(300u * MS);
        pers->phase = P_PLAIN_DONE;
        wd_arm();
        watch(pers->tick);
        pers->phase = P_IDLE;
        tl_note("3 THE WATCHDOG DIDN'T RESET");
        autorun_end(0, "THE WATCHDOG DIDN'T RESET");
    }
    if (was == P_PLAIN_DONE) {
        good = log_wd(0) && way;
        for (unsigned i = 0; i < NWAY; i++) good &= pers->left[i].bset && pers->left[i].dset && pers->left[i].tick;
        if (pers->left[3].bn1 != pers->left[3].bn0 || pers->left[3].d1 != pers->left[3].d0 || !pers->left[3].bheld) { good = 0; tl_note("OUR RESTART LEFT SOMETHING RUNNING"); }
        autorun_end(good, good ? "ALL OF IT MEASURED, SEE THE PAGES" : "PARTS ARE MISSING, SEE THE PAGES");
    } else {
        autorun_begin();
        autorun_step(1);
        (void)lost_writes();
        k_sleep(300u * MS);
        restart(0);
    }
    for (;;) k_sleep(1000u * MS);                /* (no USB power: the pages stay) */
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    cru_gate(CLK_PMU_RAM_IF, 0);
    cru_gate(CLK_PMU_RAM0, 0);
    cru_gate(CLK_PMU_RAM1, 0);
    cpu_dsb();
    REG32(SYST_CSR) = 0;
    if (pers->magic == MAGIC && pers->phase == P_LEFT && pers->way < NWAY) { found(&pers->left[pers->way]); stop_all(); }
    if (pers->magic == MAGIC && pers->phase == P_OVER) {
        gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
        pers->phase = P_OVER_DONE;
        watch(pers->tick);                       /* (returns only if nothing resets the chip: the log says so) */
    }
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    int goes_on = autorun_open("T39", 40000u);
    if (!goes_on || pers->magic != MAGIC) {
        for (uint32_t i = 0; i < sizeof(struct persist) / 4u; i++) ((volatile uint32_t *)pers)[i] = 0;
        pers->magic = MAGIC;
    }
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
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

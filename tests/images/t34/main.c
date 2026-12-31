/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T34: which blocks of the chip refuse an access without privilege, as an app makes it? The core tells the bus whether an
 * access is privileged; whether a block cares is the chip maker's choice, and no document says. One harmless register per
 * block is read with privilege and without. Where it changes nothing, its own value is written back without privilege;
 * a scratch byte of the UART gets another value and then its own again. Never written: the storage controllers, the power
 * unit, the clock unit, the watchdog's setting, a pin. docs/t34.md.
 *
 * Every access can be answered with a fault (the handler goes on behind it) or never (the watchdog resets, the next start
 * names it and leaves it out). It all runs once before the kernel starts; then pages, and the same as text on a small
 * read-only USB disk. Leave with tools/usbreboot.py (loader mode), D-pad Right + Power, or the 8 s Power hold.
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
#include "rknanod/wdt.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_usbd.h"
#include "munix/usbmsc.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_USB   2u

#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define LINE_CH 43
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v) { char b[12]; l_str(l, con_dec(b, v, 1)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static void l_to(struct line *l, int col) { while (l->n < col && l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }


/* ---- the accesses ------------------------------------------------------------------------------------------------- */
#define EMPTY     0x02000000u                    /* nothing there: a store ends in a bus fault (T32) */
#define ACTLR_DISDEFWBUF (1u << 1)               /* no write buffer: a store's fault belongs to that store */
#define ITM_TER   0xE0000E00u
#define ITM_TPR   0xE0000E40u
#define ITM_TCR   0xE0000E80u
#define ROM_TABLE 0xE00FF000u

uint32_t pv_r(uint32_t a);
uint32_t np_r(uint32_t a, uint32_t v, uint32_t icer);
uint32_t np_w(uint32_t a, uint32_t v, uint32_t icer);
uint32_t np_x(uint32_t a, uint32_t v, uint32_t icer);
void late(uint32_t a, uint32_t nops);
extern const uint16_t pv_r_i[], np_r_i[], np_r_back[], np_w_i[], np_w_back[], np_x_i[], np_x_back[], late_i[], late_nops[],
    late_end[];
void SVC_Handler(void);

/* the two storage controllers' user register, behind no other name (mkimage --storage-in) */
static __attribute__((noinline)) uint32_t t34_host(unsigned n)
{
    return n ? 0x60030068u : 0x60020068u;
}
#define A_SDMMC 1u                               /* stand for t34_host(0) and (1), and for a word of RAM */
#define A_EMMC  2u
#define A_RAM   3u

enum { W_NO, W_SAME, W_NOP, W_FLIP };            /* written back: nothing, its value, its value without write bits, another */
enum { LIVE = 1, FAULTS = 2, BIT = 4 };          /* the register counts; the control that must be refused; one bit of `is` */
#define NONE 0xFFu
static const struct step {
    const char *name;
    uint32_t addr, is;                           /* is: the value it must have, 0 = unknown */
    uint8_t clk, clk2, rst, write, flags;
    uint32_t cond, cmask;                        /* written only while these bits of that register are 0 */
} steps[] = {
    { "CONTROL: RAM",     A_RAM,                    0x5A5A5A5Au, NONE, NONE, NONE, W_FLIP, 0, 0, 0 },
    { "CONTROL: NVIC",    NVIC_ISER(0),             0, NONE, NONE, NONE, W_NO, FAULTS, 0, 0 },
    { "GRF ID",           RK_GRF_BASE + 0xF8u,      0xDDDDDDDDu, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "GRF PIN MUX",      RK_GRF_BASE + 0x2Cu,      0, NONE, NONE, NONE, W_NOP, 0, 0, 0 },
    { "GRF BUS SETTING",  RK_GRF_BASE + 0xC4u,      0, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "PMU OSC COUNT",    RK_PMU_BASE + 0x1Cu,      0, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "PMU POWER STATE",  RK_PMU_BASE + 0x10u,      0, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "CRU PLL",          RK_CRU_BASE + 0x04u,      0, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "CRU DIVIDER",      RK_CRU_BASE + 0x18u,      0, NONE, NONE, NONE, W_NO, 0, 0, 0 },
    { "GPIO0 PINS",       RK_GPIO0_BASE + 0x50u,    0, CLK_PCLK_GPIO0, NONE, RST_GPIO0, W_NO, 0, 0, 0 },
    { "GPIO0 DEBOUNCE",   RK_GPIO0_BASE + 0x48u,    0, CLK_PCLK_GPIO0, NONE, RST_GPIO0, W_SAME, 0, 0, 0 },
    { "GPIO1 DEBOUNCE",   RK_GPIO1_BASE + 0x48u,    0, CLK_PCLK_GPIO1, NONE, RST_GPIO1, W_SAME, 0, 0, 0 },
    { "GPIO2 PINS",       RK_GPIO2_BASE + 0x50u,    0, CLK_PCLK_GPIO2, NONE, NONE, W_NO, 0, 0, 0 },
    { "GPIO2 DEBOUNCE",   RK_GPIO2_BASE + 0x48u,    0, CLK_PCLK_GPIO2, NONE, NONE, W_SAME, 0, 0, 0 },
    { "TIMER 1 COUNT",    RK_TIMER_BASE + 0x28u,    0, CLK_PCLK_TIMER, CLK_TIMER1, RST_TIMER1, W_NO, LIVE, 0, 0 },
    { "WATCHDOG COUNT",   RK_WDT_BASE + WDT_CCVR,   0, CLK_PCLK_WDT, NONE, NONE, W_NO, LIVE, 0, 0 },
    { "KEY ADC STATE",    RK_SARADC_BASE + 0x00u,   0, CLK_PCLK_SARADC, NONE, RST_SARADC, W_NO, 0, 0, 0 },
#define PAGE1 17u
    { "I2C1 DIVIDER",     RK_I2C1_BASE + 0x04u,     0, CLK_PCLK_I2C(1), NONE, RST_I2C(1), W_SAME, 0, RK_I2C1_BASE, 1u },
    { "UART1 ID",         RK_UART1_BASE + 0xFCu,    0x44570110u, CLK_PCLK_UART1, CLK_UART1, RST_UART1, W_NO, 0, 0, 0 },
    { "UART1 SCRATCH",    RK_UART1_BASE + 0x1Cu,    0, CLK_PCLK_UART1, CLK_UART1, RST_UART1, W_FLIP, 0, 0, 0 },
    { "UART1 ID BIT 4",   0x42000000u + 0xB00FCu * 32u + 16u, 1u, CLK_PCLK_UART1, CLK_UART1, RST_UART1, W_NO, BIT, 0, 0 },
    { "UART1 ID BIT 3",   0x42000000u + 0xB00FCu * 32u + 12u, 0u, CLK_PCLK_UART1, CLK_UART1, RST_UART1, W_NO, BIT, 0, 0 },
    { "I2S1 DIVIDER",     RK_I2S1_BASE + 0x08u,     0, CLK_PCLK_I2S1, NONE, RST_I2S1, W_SAME, 0, RK_I2S1_BASE + 0x1Cu, 3u },
    { "I2S0 DIVIDER",     RK_I2S0_BASE + 0x08u,     0, CLK_PCLK_I2S0, NONE, RST_I2S0, W_SAME, 0, RK_I2S0_BASE + 0x1Cu, 3u },
    { "PWM0 CHANNEL 3",   RK_PWM0_BASE + 0x34u,     0, CLK_PCLK_PWM0, NONE, RST_PWM0, W_SAME, 0, RK_PWM0_BASE + 0x3Cu, 1u },
    { "PWM1 CHANNEL 3",   RK_PWM1_BASE + 0x34u,     0, 0x91u, NONE, 0x18u, W_SAME, 0, RK_PWM1_BASE + 0x3Cu, 1u },
    { "SCREEN VERSION",   RK_VOP_BASE + 0x04u,      0, CLK_HCLK_VOP, NONE, RST_LCDC, W_NO, 0, 0, 0 },
    { "USB ID",           0x60080040u,              0x4F54291Au, CLK_HCLK_USBC, CLK_USBPHY, RST_USBOTG, W_NO, 0, 0, 0 },
    { "DMA1 CHANNELS",    RK_DMAC1_BASE + 0x3A0u,   0, CLK_HCLK_DMA, NONE, RST_SYSDMA, W_NO, 0, 0, 0 },
    { "DMA1 SOURCE 5",    RK_DMAC1_BASE + 0x1B8u,   0, CLK_HCLK_DMA, NONE, RST_SYSDMA, W_NO, 0, 0, 0 },
    { "CARD HOST USER",   A_SDMMC,                  0, CLK_HCLK_SDMMC, CLK_SDMMC, RST_SDMMC, W_NO, 0, 0, 0 },
    { "FLASH HOST USER",  A_EMMC,                   0, CLK_HCLK_EMMC, CLK_EMMC, RST_SDMMC, W_NO, 0, 0, 0 },
};
#define NSTEPS (sizeof steps / sizeof steps[0])
_Static_assert(NSTEPS == 32u, "a bit per step");
enum { S_FETCH = 32, S_ITM, S_LATE, S_ALL };     /* the steps after the table */
#define LATES 6u
static const uint8_t late_gap[LATES] = { 0, 1, 2, 4, 8, 16 };       /* instructions between the store and the call */
#define ROMS 6u

/* kept over a reset */
#define PERSIST_MAGIC 0x54333431u                /* "T341" */
struct persist {
    uint32_t magic, boots;
    uint32_t step;                               /* 1 + the step under way, 0 = none */
    uint32_t lost[2];                            /* a bit per step that never came back */
    uint32_t odd_pc, odd_cfsr, odd_ipsr, odd_n;  /* a fault nobody asked for */
};
#define ODD_MAX 3u
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T34_PERSIST_BASE;

struct result {
    uint32_t pv, np, after;                      /* read with privilege, without, with privilege after the write */
    uint32_t rcfsr, wcfsr, rbfar, wbfar, pcfsr;  /* the faults of the read, the write, the privileged read */
    uint8_t done, wrote;
};
static struct result res[NSTEPS];
static uint32_t ram_word, actlr_was, ccr_was, fetch_cfsr, fetch_got, itm[3], itm_cfsr, rom[ROMS], rom_cfsr;
static uint32_t late_cfsr[LATES], late_pc[LATES];
static uint8_t late_where[LATES];                /* 1 = in the thread, 2 = in the system call's handler */

/* the handler's side of a step */
static volatile struct {
    uint32_t on, at, back, target, late;
    uint32_t faults, cfsr, bfar, pc, handler;
} arm;

static uint32_t pc_of(const uint16_t *p) { return (uint32_t)(uintptr_t)p & ~1u; }
static uint32_t at_of(void (*f)(void)) { return (uint32_t)(uintptr_t)f & ~1u; }

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    uint32_t cfsr = REG32(SCB_CFSR), hfsr = REG32(SCB_HFSR), bfar = REG32(SCB_BFAR), pc = frame[FRAME_PC] & ~1u;
    int mine = 0;
    if (arm.on && pc == arm.back) {              /* the way back to privilege */
        frame[FRAME_PC] = pc + 2u;
        mine = 1;
    } else if (arm.on && arm.faults < 4u) {
        int in_late = arm.late && (cfsr & CFSR_BFSR_IMPRECISERR) &&
                      ((pc >= pc_of(late_i) && pc <= pc_of(late_end)) || (pc >= at_of(SVC_Handler) && pc < at_of(SVC_Handler) + 110u));
        if (pc == arm.at || (arm.target && pc == arm.target) || in_late) {
            if (!arm.faults++) {
                arm.cfsr = cfsr;
                arm.bfar = bfar;
                arm.pc = pc;
                arm.handler = !(exc_return & 8u);
            }
            if (!in_late) frame[FRAME_PC] = pc == arm.at ? pc + 2u : frame[FRAME_LR] & ~1u;
            mine = 1;
        }
    }
    if (mine) {
        uint32_t c;
        __asm volatile("mrs %0, control" : "=r"(c));
        if (!arm.late) __asm volatile("msr control, %0\n isb" ::"r"(c & ~1u));
        REG32(SCB_CFSR) = cfsr;                  /* write 1 to clear */
        REG32(SCB_HFSR) = hfsr;
        cpu_dsb();
        return;
    }
    pers->odd_pc = pc;
    pers->odd_cfsr = cfsr;
    pers->odd_ipsr = ipsr;
    pers->odd_n++;
    cpu_dsb();
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    pers->odd_pc = 0;
    pers->odd_cfsr = 0;
    pers->odd_ipsr = ipsr;
    pers->odd_n++;
    cpu_dsb();
    cpu_system_reset();
}

static void aim(const uint16_t *at, const uint16_t *back)
{
    arm.faults = arm.cfsr = arm.bfar = arm.pc = arm.handler = arm.target = arm.late = 0;
    arm.at = pc_of(at);
    arm.back = back ? pc_of(back) : 1u;
    REG32(SCB_CFSR) = 0xFFFFFFFFu;
    REG32(SCB_HFSR) = 0xFFFFFFFFu;
    cpu_dsb();
    arm.on = 1;
}
static uint32_t read_priv(uint32_t a, uint32_t *cfsr)
{
    aim(pv_r_i, 0);
    uint32_t v = pv_r(a);
    arm.on = 0;
    *cfsr = arm.cfsr;
    return arm.faults ? 0 : v;
}
static void begin(unsigned i)
{
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    pers->step = i + 1u;
    cpu_dsb();
}
static void end(void) { pers->step = 0; cpu_dsb(); }
#define ICER NVIC_ICER(7)                        /* a 0 there does nothing */

static uint32_t addr_of(const struct step *s)
{
    return s->addr == A_RAM ? (uint32_t)(uintptr_t)&ram_word : s->addr == A_SDMMC ? t34_host(0) : s->addr == A_EMMC ? t34_host(1) : s->addr;
}

static void run_step(unsigned i)
{
    const struct step *s = &steps[i];
    struct result *r = &res[i];
    uint32_t a = addr_of(s), c;
    begin(i);
    ram_word = 0x5A5A5A5Au;
    if (s->clk != NONE) cru_gate(s->clk, 0);
    if (s->clk2 != NONE) cru_gate(s->clk2, 0);
    if (s->rst != NONE) cru_reset(s->rst, 0);
    cpu_dsb();
    r->pv = read_priv(a, &r->pcfsr);
    aim(np_r_i, np_r_back);
    r->np = np_r(a, 0, ICER);
    arm.on = 0;
    r->rcfsr = arm.cfsr;
    r->rbfar = arm.bfar;
    if (s->write != W_NO && !r->pcfsr && (!s->cond || !(REG32(s->cond) & s->cmask))) {
        uint32_t v = s->write == W_NOP ? r->pv & 0xFFFFu : s->write == W_FLIP ? r->pv ^ 0xFFu : r->pv;
        aim(np_w_i, np_w_back);
        (void)np_w(a, v, ICER);
        arm.on = 0;
        r->wrote = 1;
        r->wcfsr = arm.cfsr;
        r->wbfar = arm.bfar;
        r->after = read_priv(a, &c);
        if (s->write == W_FLIP) REG32(a) = r->pv;
    }
    r->done = 1;
    end();
}

/* a function of two bytes in SYSRAM0, where an app's memory is, called without privilege */
static void run_fetch(void)
{
    static uint16_t *const code = (uint16_t *)0x03020000u;
    begin(S_FETCH);
    code[0] = 0x2077u;                           /* movs r0, #0x77 */
    code[1] = 0x4770u;                           /* bx lr */
    cpu_dsb();
    cpu_isb();
    aim(np_x_i, np_x_back);
    arm.target = (uint32_t)(uintptr_t)code;
    fetch_got = np_x((uint32_t)(uintptr_t)code | 1u, 0, ICER);
    arm.on = 0;
    fetch_cfsr = arm.cfsr;
    end();
}

/* the core's own trace unit and the table that names its parts: only read, with privilege */
static void run_itm(void)
{
    static const uint32_t reg[3] = { ITM_TER, ITM_TPR, ITM_TCR };
    uint32_t c, demcr = REG32(SCB_DEMCR);
    begin(S_ITM);
    REG32(SCB_DEMCR) = demcr | DEMCR_TRCENA;
    cpu_dsb();
    for (unsigned i = 0; i < 3u; i++) { itm[i] = read_priv(reg[i], &c); itm_cfsr |= c; }
    for (unsigned i = 0; i < ROMS; i++) { rom[i] = read_priv(ROM_TABLE + 4u * i, &c); rom_cfsr |= c; }
    REG32(SCB_DEMCR) = demcr;
    end();
}

/* a store to nowhere through the write buffer, then a system call: does its fault come in the thread or in the call? */
static void run_late(void)
{
    begin(S_LATE);
    REG32(SCS_ACTLR) = actlr_was & ~ACTLR_DISDEFWBUF;
    cpu_dsb();
    for (unsigned i = 0; i < LATES; i++) {
        aim(late_i, 0);
        arm.late = 1;
        late(EMPTY, (pc_of(late_nops) + 2u * (16u - late_gap[i])) | 1u);
        arm.on = 0;
        late_cfsr[i] = arm.cfsr;
        late_pc[i] = arm.pc;
        late_where[i] = arm.faults ? (uint8_t)(1u + arm.handler) : 0;
    }
    REG32(SCS_ACTLR) = actlr_was | ACTLR_DISDEFWBUF;
    cpu_dsb();
    end();
}

static int was_lost(unsigned i) { return pers->lost[i >> 5] >> (i & 31u) & 1u; }

static void run_all(void)
{
    ccr_was = REG32(SCB_CCR);
    cru_gate(CLK_PMU_RAM_IF, 0);
    cru_gate(CLK_PMU_RAM0, 0);
    cpu_dsb();
    if (pers->magic != PERSIST_MAGIC) {
        for (uint32_t i = 0; i < sizeof(struct persist) / 4u; i++) ((volatile uint32_t *)pers)[i] = 0;
        pers->magic = PERSIST_MAGIC;
    }
    pers->boots++;
    if (pers->step && pers->step <= S_ALL) pers->lost[(pers->step - 1u) >> 5] |= 1u << ((pers->step - 1u) & 31u);
    pers->step = 0;
    actlr_was = REG32(SCS_ACTLR);
    REG32(SCS_ACTLR) = actlr_was | ACTLR_DISDEFWBUF;
    REG32(SCB_ICSR) = 1u << 27 | 1u << 25;       /* no PendSV, no SysTick waiting: interrupts go on below */
    REG32(SCB_SHPR2) = 0xC0000000u;              /* the system call below every fault */
    cpu_dsb();
    /* an access that never ends: reset directly after 2^24 pclk cycles, under a second */
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    REG32(RK_WDT_BASE + WDT_TORR) = 8u;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(2u) | WDT_CR_EN;
    __asm volatile("cpsie i\n isb" ::: "memory");
    for (unsigned i = 0; i < S_ALL; i++) {
        if (was_lost(i)) continue;
        if (pers->odd_n >= ODD_MAX) break;       /* no endless restarts: the page shows what is known */
        if (i < NSTEPS) run_step(i);
        else if (i == S_FETCH) run_fetch();
        else if (i == S_ITM) run_itm();
        else run_late();
    }
    cpu_irq_disable();
    REG32(SCS_ACTLR) = actlr_was;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
}

static void restart(void)
{
    pers->lost[0] = pers->lost[1] = 0;
    pers->odd_n = 0;
    cpu_dsb();
    cpu_system_reset();
}

/* ---- what it means ------------------------------------------------------------------------------------------------- */
enum { R_NONE, R_LOST, R_SILENT, R_REFUSED, R_DIFFERS, R_ZERO, R_READS, R_WREFUSED, R_WIGNORED, R_WRITES, R_NOPV };
static int outcome(unsigned i)
{
    const struct step *s = &steps[i];
    const struct result *r = &res[i];
    if (was_lost(i)) return R_LOST;
    if (!r->done) return R_NONE;
    if (r->pcfsr) return R_NOPV;                 /* not even with privilege: says nothing */
    if (r->rcfsr) return R_REFUSED;
    if (s->flags & LIVE ? !r->np != !r->pv || r->pv - r->np > 1000000u : r->np != r->pv) return R_DIFFERS;
    if (r->wrote) {
        if (r->wcfsr) return R_WREFUSED;
        if (s->write == W_FLIP) return r->after == r->pv ? R_WIGNORED : R_WRITES;
    }
    return r->pv || s->flags & BIT ? R_READS : R_ZERO;
}
static void step_line(struct line *l, unsigned i)
{
    static const char *const what[] = { "NOT RUN", "NEVER CAME BACK", "", "REFUSED", "ANOTHER VALUE", "READS 0", "READS",
                                        "READS, WRITE REFUSED", "READS, WRITE IGNORED", "READS AND WRITES", "NO ANSWER AT ALL" };
    const struct result *r = &res[i];
    int o = outcome(i);
    l_init(l);
    l_str(l, steps[i].name);
    l_to(l, 18);
    l_str(l, what[o]);
    if ((o == R_READS || o == R_ZERO) && r->wrote) l_str(l, ", WRITE NO FAULT");
}
static void raw_line(struct line *l, unsigned i)
{
    const struct result *r = &res[i];
    l_init(l);
    l_str(l, " "); l_hex(l, r->pv, 8); l_str(l, " "); l_hex(l, r->np, 8); l_str(l, " "); l_hex(l, r->wrote ? r->after : 0, 8);
    l_str(l, " R"); l_hex(l, r->rcfsr, 4); l_str(l, " W"); l_hex(l, r->wcfsr, 4);
}
/* the fault's address must be the register's */
static int bfar_ok(unsigned i)
{
    const struct result *r = &res[i];
    return (!r->rcfsr || ((r->rcfsr & CFSR_BFSR_BFARVALID) && r->rbfar == addr_of(&steps[i]))) &&
           (!r->wcfsr || ((r->wcfsr & CFSR_BFSR_BFARVALID) && r->wbfar == addr_of(&steps[i])));
}
static int control_ok(unsigned i) { return outcome(i) == (steps[i].flags & FAULTS ? R_REFUSED : R_WRITES) && bfar_ok(i); }
static uint16_t step_colour(unsigned i)
{
    int o = outcome(i);
    if (i < 2u) return control_ok(i) ? GREEN : RED;
    if (o == R_NONE) return GREY;
    if (o == R_LOST || o == R_NOPV || !bfar_ok(i)) return RED;
    if (steps[i].is || steps[i].flags & BIT) { if (res[i].pv != steps[i].is) return YELLOW; }
    return o == R_REFUSED || o == R_WREFUSED || o == R_WIGNORED || o == R_DIFFERS ? CYAN : WHITE;
}
static uint16_t verdict(struct line *l)
{
    unsigned open = 0, shut = 0, zero = 0;
    l_init(l);
    if (!control_ok(0) || !control_ok(1)) { l_str(l, "UNKNOWN, A CONTROL FAILED"); return RED; }
    for (unsigned i = 2; i < NSTEPS; i++) {
        int o = outcome(i);
        shut += o == R_REFUSED || o == R_WREFUSED || o == R_WIGNORED || o == R_DIFFERS;
        open += o == R_READS || o == R_WRITES;
        zero += o == R_ZERO;
    }
    l_str(l, "OPEN "); l_dec(l, open); l_str(l, "  REFUSED "); l_dec(l, shut); l_str(l, "  READS 0 "); l_dec(l, zero);
    l_str(l, "  OF "); l_dec(l, NSTEPS - 2u);
    return shut ? CYAN : WHITE;
}
static void fetch_line(struct line *l)
{
    l_init(l);
    l_str(l, "RUN CODE IN RAM   ");
    l_str(l, was_lost(S_FETCH) ? "NEVER CAME BACK" : fetch_cfsr ? "REFUSED" : fetch_got == 0x77u ? "RUNS" : "NOT RUN");
}
static void ccr_line(struct line *l)
{
    l_init(l);
    l_str(l, "AT START: CCR "); l_hex(l, ccr_was, 8); l_str(l, ccr_was & 2u ? " STIR OPEN" : " STIR SHUT");
    if (ccr_was & 1u) l_str(l, " BIT 0");
}
static void itm_line(struct line *l)
{
    l_init(l);
    l_str(l, "ITM ");
    if (was_lost(S_ITM)) { l_str(l, "NEVER CAME BACK"); return; }
    if (itm_cfsr) { l_str(l, "NO ANSWER"); return; }
    l_str(l, "TER "); l_hex(l, itm[0], 8); l_str(l, " TPR "); l_hex(l, itm[1], 2); l_str(l, " TCR "); l_hex(l, itm[2], 8);
}
static void rom_line(struct line *l, unsigned half)
{
    l_init(l);
    l_str(l, half ? "      " : "PARTS ");
    if (rom_cfsr) { l_str(l, "NO ANSWER"); return; }
    for (unsigned i = 0; i < 3u; i++) { l_hex(l, rom[3u * half + i], 8); l_str(l, " "); }
}
static void late_line(struct line *l)
{
    l_init(l);
    l_str(l, "LATE FAULT, CALL AFTER");
    if (was_lost(S_LATE)) { l_str(l, " LOST"); return; }
    for (unsigned i = 0; i < LATES; i++) {
        l_str(l, " "); l_dec(l, late_gap[i]);
        l_str(l, late_where[i] == 0 ? "-" : late_where[i] == 1u ? "T" : "C");
    }
}
static void boot_line(struct line *l)
{
    l_init(l);
    l_str(l, "STARTS "); l_dec(l, pers->boots);
    if (pers->odd_n) {
        l_str(l, " ODD "); l_dec(l, pers->odd_n); l_str(l, ": "); l_hex(l, pers->odd_ipsr, 2); l_str(l, " ");
        l_hex(l, pers->odd_pc, 8); l_str(l, " "); l_hex(l, pers->odd_cfsr, 8);
    }
}

/* ---- the USB disk: the pages as text -------------------------------------------------------------------------------- */
#define DISK_BLOCKS 8u
static char text[DISK_BLOCKS * 512u] __attribute__((aligned(4)));
static uint32_t text_n;
static void text_line(const struct line *l)
{
    if (text_n + (uint32_t)l->n + 1u > sizeof text) return;
    for (int i = 0; i < l->n; i++) text[text_n++] = l->s[i];
    text[text_n++] = '\n';
}
static void make_text(void)
{
    struct line l;
    l_init(&l); l_str(&l, "MUNIX T34"); text_line(&l);
    (void)verdict(&l); text_line(&l);
    fetch_line(&l); text_line(&l);
    ccr_line(&l); text_line(&l);
    itm_line(&l); text_line(&l);
    rom_line(&l, 0); text_line(&l);
    rom_line(&l, 1); text_line(&l);
    late_line(&l); text_line(&l);
    for (unsigned i = 0; i < LATES; i++) {
        l_init(&l); l_str(&l, " "); l_dec(&l, late_gap[i]); l_str(&l, " "); l_hex(&l, late_pc[i], 8); l_str(&l, " ");
        l_hex(&l, late_cfsr[i], 8); text_line(&l);
    }
    boot_line(&l); text_line(&l);
    for (unsigned i = 0; i < NSTEPS; i++) {
        step_line(&l, i); text_line(&l);
        raw_line(&l, i); text_line(&l);
    }
    l_init(&l); l_str(&l, "END"); text_line(&l);
}
static int disk_read(void *ctx, uint32_t lba, uint32_t n, void *buf)
{
    (void)ctx;
    uint8_t *d = buf;
    if (lba >= DISK_BLOCKS || n > DISK_BLOCKS - lba) return -1;
    for (uint32_t i = 0; i < n * 512u; i++) d[i] = (uint8_t)text[lba * 512u + i];
    return 0;
}

/* ---- USB ----------------------------------------------------------------------------------------------------------- */
static struct usbmsc msc_state;
static struct usbmsc *const mscp = &msc_state;
_Static_assert(2u * USBMSC_CHUNK * 512u <= CFG_BUF_T34_MSC_SIZE, "two transfer buffers");
static struct usbmsc_lun luns[1] = { { "AP30 T34", DISK_BLOCKS, 1, disk_read, 0 } };
static struct k_task t_usb, t_ui;
static struct usbmsc_io io = {
    rk_usbd_ep0_in, rk_usbd_ep0_status, rk_usbd_ep0_stall, rk_usbd_set_address, rk_usbd_ep_open,
    rk_usbd_ep_close_all, rk_usbd_ep_write, rk_usbd_ep_arm, rk_usbd_ep_stall, rk_usbd_ep_stalled, rk_usbd_ep_flush,
    0, USBMSC_CHUNK * 512u, 0,
};
static const struct usbd_ops ops = {
    usbmsc_reset, usbmsc_enum_done, usbmsc_setup, usbmsc_out, usbmsc_in_done, usbmsc_suspend,
};
static volatile int usb_on;
#define VBUS_STABLE_MS 100u
static void usb_entry(void *arg)
{
    (void)arg;
    usbmsc_init(mscp, &io, luns, 1, "T34");
    (void)usbmsc_buffers(mscp, (void *)CFG_BUF_T34_MSC_BASE);
    int vbus = 0;
    uint32_t since = 0;
    for (;;) {
        uint32_t got = 0;
        (void)k_wait(BIT_USB, (mscp->retry ? 2u : 20u) * MS, &got);
        uint32_t t = (uint32_t)(k_now() / MS);
        if (got & BIT_USB) rk_usbd_service();
        (void)usbmsc_retry(mscp);
        if (mscp->reboot_loader && mscp->state == MSC_IDLE) {
            k_sleep(100u * MS);                  /* the host has its answer */
            rk_usbd_stop();
            gpio_write(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
            k_sleep(50u * MS);
            rk_reboot(PMU_MARK_LOADER_REQ);
        }
        int v = rk_usbd_vbus();
        if (v != vbus) { vbus = v; since = t; }
        if (v && !usb_on && t - since >= VBUS_STABLE_MS) {
            rk_usbd_start(&ops, mscp, &t_usb, BIT_USB);
            usb_on = 1;
        } else if (!v && usb_on) {
            rk_usbd_stop();
            mscp->config = 0;
            mscp->state = MSC_OFF;
            usb_on = 0;
        }
    }
}

/* ---- the page ------------------------------------------------------------------------------------------------------- */
static int row_y;
static void row(const struct line *in, uint16_t fg)
{
    struct line l = *in;
    l_to(&l, LINE_CH);
    con_text(20, row_y, l.s, fg, BLACK, 1);
    row_y += 9;
}
static int page;
static void title(const char *t, const char *n)
{
    char b[4] = { n[0], n[1], n[2], 0 };
    row_y = 11;
    con_text(56, row_y, t, WHITE, BLACK, 1);     /* clear of the glass's round corners */
    con_text(224, row_y, b, GREY, BLACK, 1);
    row_y += 12;
}
static void draw(void)
{
    struct line l;
    uint16_t c;
    title(page ? "T34: THE REST" : "T34: WITHOUT PRIVILEGE", page ? "2/2" : "1/2");
    if (!page) { c = verdict(&l); row(&l, c); row_y += 3; }
    for (unsigned i = page ? PAGE1 : 0; i < (page ? NSTEPS : PAGE1); i++) { step_line(&l, i); row(&l, step_colour(i)); }
    row_y += 3;
    if (page) {
        fetch_line(&l); row(&l, WHITE);
        ccr_line(&l); row(&l, GREY);
        itm_line(&l); row(&l, GREY);
        late_line(&l); row(&l, WHITE);
    }
    boot_line(&l);
    if (!pers->odd_n) l_str(&l, usb_on ? "  USB ON" : "  USB OFF");
    row(&l, pers->odd_n ? RED : GREY);
    l_init(&l); l_str(&l, page ? "  LEFT: PAGE 1   A: ONCE MORE" : "  RIGHT: PAGE 2   A: ONCE MORE"); row(&l, GREY);
}
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    draw();
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 500u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {
            if ((e.type == INPUT_SHORT_RELEASE || e.type == INPUT_LONG_RELEASE) && e.key == KEY_A)
                restart();                       /* not at the press: it would still be held at the start */
            if (e.type != INPUT_PRESS) continue;
            if (e.key != KEY_LEFT && e.key != KEY_RIGHT) continue;
            page = e.key == KEY_RIGHT;
            panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
        }
        draw();
    }
}

static uint32_t s_usb[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def usb_def = { "usb", usb_entry, 0, s_usb, 1024, 12 };
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };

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

    run_all();                                   /* first: the registers above are all that has been touched */
    make_text();

    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO2, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_usb, &usb_def);
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

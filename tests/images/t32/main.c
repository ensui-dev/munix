/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T32: do the core's data watchpoints catch a store through a null pointer? The chip ignores such a store (T31): it
 * goes to the boot ROM at address 0. The Cortex-M3's DWT can compare every data address with a range and raise the
 * DebugMonitor exception. Is it built into this chip, does it answer for the ROM's 16 KiB, how late, at which
 * interrupt levels, and does its setting live on over a reset? All of it runs once, before the kernel starts; then
 * two pages and a small read-only USB disk with the same text show what happened. docs/t32.md.
 *
 * No flash and no card (mkimage --forbid-storage). The ROM is a mask ROM: a store cannot change it. An access that
 * never comes back ends in a watchdog reset; the next start names it and leaves it out.
 * Leave with tools/usbreboot.py (loader mode), D-pad Right + Power, or the 8 s Power hold.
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
#define ROM       RK_BOOTROM_BASE
#define ROM_BITS  14u                            /* 16 KiB */
#define EMPTY     0x02000000u                    /* nothing there: reserved from 0x01080000 to 0x02FFFFFF */
#define ACTLR_DISDEFWBUF (1u << 1)               /* no write buffer: a store's fault belongs to that store */
#define BASEPRI_KERNEL 0x40u                     /* the kernel's critical sections (arch/armv7m/src/port.c) */
_Static_assert(RK_BOOTROM_SIZE == 1u << ROM_BITS, "the watch covers the ROM");

void poke_w(uint32_t a, uint32_t v);
void poke_h(uint32_t a, uint32_t v);
void poke_b(uint32_t a, uint32_t v);
uint32_t poke_r(uint32_t a, uint32_t v);
void poke_run(uint32_t a, uint32_t v);
void poke_div(uint32_t a, uint32_t v);
void poke_np(uint32_t a, uint32_t v, uint32_t icer);
void poke_loop(uint32_t a, uint32_t v);
extern const uint16_t poke_w_i[], poke_h_i[], poke_b_i[], poke_r_i[], poke_run_i[], poke_run_end[], poke_div_i[],
    poke_div_end[], poke_np_i[], poke_np_back[];

enum { K_WORD, K_HALF, K_BYTE, K_READ, K_RUN, K_DIV, K_NP, K_KINDS };
enum { F_NO = DWT_FN_OFF, F_WR = DWT_FN_WRITE, F_RW = DWT_FN_RW };     /* what is watched */
enum { L_ALL, L_KERNEL, L_OFF };                 /* interrupts: all on, a critical section of the kernel, all off */
enum { X_WATCH, X_QUIET, X_OPEN };               /* a control's answer; X_OPEN = that is the question */
static uint32_t ram_word[2];
#define A_RAM0 1u                                /* stand for &ram_word[0] and [1] */
#define A_RAM1 2u
static const struct step { const char *name; uint32_t addr; uint8_t kind, watch, level, want; } steps[] = {
    { "CONTROL: WATCHED RAM",  A_RAM0,        K_WORD, F_WR, L_ALL,    X_WATCH },   /* these three watch one word of RAM */
    { "CONTROL: BESIDE IT",    A_RAM1,        K_WORD, F_WR, L_ALL,    X_QUIET },
    { "CONTROL: WATCH OFF",    A_RAM0,        K_WORD, F_NO, L_ALL,    X_QUIET },
    { "NULL 0000 WORD",        ROM,           K_WORD, F_WR, L_ALL,    X_OPEN },    /* these the whole ROM */
    { "NULL 0000 HALF",        ROM,           K_HALF, F_WR, L_ALL,    X_OPEN },
    { "NULL 0000 BYTE",        ROM,           K_BYTE, F_WR, L_ALL,    X_OPEN },
    { "NULL 008C WORD",        ROM + 0x8Cu,   K_WORD, F_WR, L_ALL,    X_OPEN },
    { "NULL 3FFC WORD",        ROM + 0x3FFCu, K_WORD, F_WR, L_ALL,    X_OPEN },
    { "NULL 0000 BUFFERED",    ROM,           K_RUN,  F_WR, L_ALL,    X_OPEN },
    { "NULL NO PRIVILEGE",     ROM,           K_NP,   F_WR, L_ALL,    X_OPEN },
    { "NULL IN KERNEL LOCK",   ROM,           K_WORD, F_WR, L_KERNEL, X_OPEN },
    { "NULL INTERRUPTS OFF",   ROM,           K_WORD, F_WR, L_OFF,    X_OPEN },
    { "NULL READ",             ROM,           K_READ, F_WR, L_ALL,    X_QUIET },
    { "NULL READ, WATCHED",    ROM,           K_READ, F_RW, L_ALL,    X_OPEN },
#define PAGE1 14u
    { "STORE 4000",            0x4000u,       K_WORD, F_NO, L_ALL,    X_OPEN },    /* behind the ROM: no watch */
    { "STORE 4000 BUFFERED",   0x4000u,       K_RUN,  F_NO, L_ALL,    X_OPEN },
    { "STORE FFFC",            0xFFFCu,       K_WORD, F_NO, L_ALL,    X_OPEN },
    { "STORE FFFC BUFFERED",   0xFFFCu,       K_RUN,  F_NO, L_ALL,    X_OPEN },
    { "NO MEMORY, ADDS",       EMPTY,         K_RUN,  F_NO, L_ALL,    X_OPEN },    /* fast instructions behind it */
    { "NO MEMORY, SDIV",       EMPTY,         K_DIV,  F_NO, L_ALL,    X_OPEN },    /* slow ones */
};
#define NSTEPS (sizeof steps / sizeof steps[0])
_Static_assert(NSTEPS <= 32u, "a bit per step");

/* kept over a reset */
#define PERSIST_MAGIC 0x54333231u                /* "T321" */
struct persist {
    uint32_t magic, boots;
    uint32_t step;                               /* 1 + the step under way, 0 = none */
    uint32_t lost;                               /* a bit per step that never came back */
    uint32_t odd_pc, odd_cfsr, odd_ipsr, odd_n;  /* a fault nobody asked for */
    uint32_t armed;                              /* the watch was left on before this reset */
};
#define ODD_MAX 3u
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T32_PERSIST_BASE;

struct result { uint32_t done, faults, mons, cfsr, hfsr, dfsr, late, pc_off; };
static struct result res[NSTEPS];
static uint32_t con0, gate_was, rst_was, actlr_was, was_armed;
static uint32_t demcr_was, dhcsr_was, ctrl, comp_was, fn_was, mask_max, cost_off, cost_on;
static int rom_ok, unit_ok;

/* the handler's side of a step */
static volatile struct {
    uint32_t on, first, last, back;              /* the addresses a fault may name */
    uint32_t faults, mons, cfsr, hfsr, dfsr, pc;
} arm;

static uint32_t pc_of(const uint16_t *p) { return (uint32_t)(uintptr_t)p & ~1u; }

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return;
    uint32_t cfsr = REG32(SCB_CFSR), hfsr = REG32(SCB_HFSR), dfsr = REG32(SCB_DFSR), pc = frame[FRAME_PC] & ~1u;
    if (ipsr == 12u && arm.on) {                 /* DebugMonitor: the watch */
        if (!arm.mons++) {
            arm.dfsr = dfsr;
            arm.pc = pc;
        }
        REG32(DWT_FUNCTION(0)) = DWT_FN_OFF;     /* once is enough */
        REG32(SCB_DFSR) = dfsr;
        cpu_dsb();
        return;
    }
    if (arm.on && pc >= arm.first && pc <= arm.last && arm.faults < 4u) {
        if (pc == arm.back) {                    /* poke_np's way back to privilege */
            frame[FRAME_PC] = pc + 2u;
        } else {
            if (!arm.faults++) {
                arm.cfsr = cfsr;
                arm.hfsr = hfsr;
                arm.pc = pc;
            }
            if (pc == arm.first && !(cfsr & CFSR_BFSR_IMPRECISERR)) frame[FRAME_PC] = pc + 2u;  /* go on behind it */
        }
        uint32_t c;
        __asm volatile("mrs %0, control" : "=r"(c));
        __asm volatile("msr control, %0\n isb" ::"r"(c & ~1u));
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

static void watch(uint32_t addr, uint32_t bits, uint32_t fn)
{
    REG32(DWT_FUNCTION(0)) = DWT_FN_OFF;
    cpu_dsb();
    REG32(DWT_COMP(0)) = addr & ~((1u << bits) - 1u);
    REG32(DWT_MASK(0)) = bits;
    (void)REG32(DWT_FUNCTION(0));                /* clears MATCHED */
    REG32(DWT_FUNCTION(0)) = fn;
    cpu_dsb();
    cpu_isb();
}
static void set_basepri(uint32_t v) { __asm volatile("msr basepri, %0\n isb" ::"r"(v) : "memory"); }

/* which instruction behind the access was next when the exception came: 1 = the very next one */
static uint32_t behind(unsigned kind, uint32_t pc, uint32_t first)
{
    if (pc <= first) return 0;
    return kind == K_DIV ? 1u + (pc - first - 2u) / 4u : (pc - first) / 2u;
}

static void run_step(unsigned i)
{
    const struct step *s = &steps[i];
    static const uint16_t *const first[K_KINDS] = { poke_w_i, poke_h_i, poke_b_i, poke_r_i, poke_run_i, poke_div_i, poke_np_i };
    uint32_t addr = s->addr == A_RAM0 || s->addr == A_RAM1 ? (uint32_t)(uintptr_t)&ram_word[s->addr - A_RAM0] : s->addr;
    int late_kind = s->kind == K_RUN || s->kind == K_DIV;
    struct result *r = &res[i];
    ram_word[0] = ram_word[1] = 0x5A5A5A5Au;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    pers->step = i + 1u;
    REG32(SCS_ACTLR) = late_kind ? actlr_was & ~ACTLR_DISDEFWBUF : actlr_was | ACTLR_DISDEFWBUF;
    REG32(SCB_CFSR) = 0xFFFFFFFFu;
    REG32(SCB_HFSR) = 0xFFFFFFFFu;
    REG32(SCB_DFSR) = 0xFFFFFFFFu;
    arm.faults = arm.mons = arm.cfsr = arm.hfsr = arm.dfsr = arm.pc = 0;
    arm.first = pc_of(first[s->kind]);
    arm.last = s->kind == K_RUN ? pc_of(poke_run_end) : s->kind == K_DIV ? pc_of(poke_div_end)
             : s->kind == K_NP ? pc_of(poke_np_back) : arm.first + 10u;          /* the access, dsb, isb, bx */
    arm.back = s->kind == K_NP ? pc_of(poke_np_back) : 1u;
    arm.on = 1;
    if (unit_ok) watch(s->addr < A_RAM0 || s->addr > A_RAM1 ? ROM : (uint32_t)(uintptr_t)ram_word,
                       s->addr < A_RAM0 || s->addr > A_RAM1 ? ROM_BITS : 2u, s->watch);
    if (s->level == L_KERNEL) set_basepri(BASEPRI_KERNEL);
    if (s->level != L_OFF) __asm volatile("cpsie i\n isb" ::: "memory");
    cpu_dsb();
    switch (s->kind) {
    case K_WORD: poke_w(addr, 0); break;
    case K_HALF: poke_h(addr, 0); break;
    case K_BYTE: poke_b(addr, 0); break;
    case K_READ: (void)poke_r(addr, 0); break;
    case K_RUN:  poke_run(addr, 0); break;
    case K_DIV:  poke_div(addr, 0); break;
    default:     poke_np(addr, 0, NVIC_ICER(7)); break;    /* 0 to an "interrupt off" register: no effect */
    }
    uint32_t mons = arm.mons;
    if (s->level == L_OFF) __asm volatile("cpsie i\n isb\n nop\n nop" ::: "memory");      /* does it come now? */
    cpu_irq_disable();
    set_basepri(0);
    r->dfsr = arm.mons ? arm.dfsr : REG32(SCB_DFSR);
    if (unit_ok) {
        if (!arm.mons) r->dfsr |= REG32(DWT_FUNCTION(0)) & DWT_FN_MATCHED;      /* seen, but no exception */
        REG32(DWT_FUNCTION(0)) = DWT_FN_OFF;
        REG32(SCB_DEMCR) = REG32(SCB_DEMCR) & ~DEMCR_MON_PEND;
    }
    arm.on = 0;
    REG32(SCS_ACTLR) = actlr_was;
    cpu_dsb();
    r->faults = arm.faults;
    r->mons = arm.mons;
    r->late = !mons && arm.mons;
    r->cfsr = arm.cfsr;
    r->hfsr = arm.hfsr;
    r->pc_off = r->late ? 0 : behind(s->kind, arm.pc, arm.first);
    if ((s->addr == A_RAM0 && ram_word[0]) || (s->addr == A_RAM1 && ram_word[1])) r->cfsr |= 1u << 31;  /* not arrived */
    r->done = 1;
    pers->step = 0;
    cpu_dsb();
}

/* the comparators' register, or 0 when the chip has no such unit and answers with a fault */
static uint32_t probe_ctrl(void)
{
    arm.faults = arm.mons = 0;
    arm.first = pc_of(poke_r_i);
    arm.last = arm.first + 10u;
    arm.back = 1u;
    arm.on = 1;
    uint32_t v = poke_r(DWT_CTRL, 0);
    arm.on = 0;
    return arm.faults ? 0 : v;
}

static uint32_t cost(void)
{
    REG32(SYST_RVR) = 0xFFFFFFu;
    REG32(SYST_CVR) = 0;
    REG32(SYST_CSR) = SYST_CSR_ENABLE | SYST_CSR_CLKSOURCE;
    cpu_isb();
    uint32_t a = REG32(SYST_CVR);
    poke_loop((uint32_t)(uintptr_t)ram_word, 0);
    uint32_t b = REG32(SYST_CVR);
    REG32(SYST_CSR) = 0;
    return (a - b) & 0xFFFFFFu;
}

static void run_all(void)
{
    cru_gate(CLK_PMU_RAM_IF, 0);
    cru_gate(CLK_PMU_RAM0, 0);
    cpu_dsb();
    if (pers->magic != PERSIST_MAGIC) {
        for (uint32_t i = 0; i < sizeof(struct persist) / 4u; i++) ((volatile uint32_t *)pers)[i] = 0;
        pers->magic = PERSIST_MAGIC;
    }
    pers->boots++;
    was_armed = pers->armed;
    pers->armed = 0;
    if (pers->step && pers->step <= NSTEPS) pers->lost |= 1u << (pers->step - 1u);
    pers->step = 0;

    con0 = GRF_REG(GRF_INTER_CON0);
    gate_was = CRU_REG(CRU_CLKGATE_CON(CLK_HCLK_BOOTROM >> 4)) >> (CLK_HCLK_BOOTROM & 15u) & 1u;
    rst_was = CRU_REG(CRU_SOFTRST_CON(RST_BOOTROM >> 4)) >> (RST_BOOTROM & 15u) & 1u;
    actlr_was = REG32(SCS_ACTLR);
    rom_ok = !(con0 & 0x100u) && !gate_was && !rst_was;      /* the ROM at 0, clocked, out of reset: else not touched */

    demcr_was = REG32(SCB_DEMCR);                /* before anything here changes it */
    dhcsr_was = REG32(SCB_DHCSR);
    REG32(SCB_ICSR) = 1u << 27 | 1u << 25;       /* no PendSV, no SysTick waiting: interrupts go on below */
    REG32(SCB_SHPR3) = 0;                        /* DebugMonitor above every interrupt */
    REG32(SCB_DEMCR) = (demcr_was & ~DEMCR_MON_PEND) | DEMCR_TRCENA;
    cpu_dsb();
    ctrl = probe_ctrl();
    if (ctrl >> 28) {
        comp_was = REG32(DWT_COMP(0));
        fn_was = REG32(DWT_FUNCTION(0));
        REG32(DWT_FUNCTION(0)) = DWT_FN_OFF;
        REG32(DWT_MASK(0)) = 0x1Fu;
        mask_max = REG32(DWT_MASK(0)) & 0x1Fu;
        unit_ok = mask_max >= ROM_BITS && !(dhcsr_was & DHCSR_C_DEBUGEN);        /* with a debugger the core would halt */
    }
    if (unit_ok) REG32(SCB_DEMCR) = REG32(SCB_DEMCR) | DEMCR_MON_EN;
    cpu_dsb();
    cpu_isb();

    /* an access that never ends: reset directly after 2^24 pclk cycles, under a second */
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    REG32(RK_WDT_BASE + WDT_TORR) = 8u;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(2u) | WDT_CR_EN;
    for (unsigned i = 0; i < NSTEPS; i++) {
        if (pers->lost & 1u << i) continue;
        if (pers->odd_n >= ODD_MAX) break;       /* no endless restarts: the page shows what is known */
        if (i < PAGE1 && !unit_ok) continue;
        if (!rom_ok && steps[i].addr < RK_BOOTROM_SIZE && steps[i].addr != A_RAM0 && steps[i].addr != A_RAM1) continue;
        run_step(i);
    }
    cost_off = cost();
    if (unit_ok) {
        watch(ROM, ROM_BITS, DWT_FN_WRITE);
        cost_on = cost();
        REG32(DWT_FUNCTION(0)) = DWT_FN_OFF;
    }
    REG32(SCB_DEMCR) = REG32(SCB_DEMCR) & ~(DEMCR_MON_EN | DEMCR_TRCENA);
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
}

/* A: once more from the start, with the watch left on over the reset. It watches a place without memory, which the
 * loader has no reason to store to */
#define KEPT_COMP EMPTY
static void restart(void)
{
    pers->lost = 0;
    pers->odd_n = 0;
    if (unit_ok) {
        REG32(SCB_DEMCR) = REG32(SCB_DEMCR) | DEMCR_TRCENA | DEMCR_MON_EN;
        cpu_dsb();
        watch(KEPT_COMP, 2u, DWT_FN_WRITE);
        pers->armed = 1;
    }
    cpu_dsb();
    cpu_system_reset();
}

/* ---- what it means ------------------------------------------------------------------------------------------------- */
enum { R_NONE, R_LOST, R_QUIET, R_WATCH, R_LATER, R_SEEN, R_PRECISE, R_IMPRECISE, R_OTHER };
static int outcome(unsigned i)
{
    const struct result *r = &res[i];
    if (pers->lost & 1u << i) return R_LOST;
    if (!r->done) return R_NONE;
    if (r->cfsr & CFSR_BFSR_PRECISERR) return R_PRECISE;
    if (r->cfsr & CFSR_BFSR_IMPRECISERR) return R_IMPRECISE;
    if (r->faults || r->cfsr) return R_OTHER;
    if (r->mons) return r->late ? R_LATER : R_WATCH;
    return r->dfsr & (DWT_FN_MATCHED | DFSR_DWTTRAP) ? R_SEEN : R_QUIET;
}
static void step_line(struct line *l, unsigned i)
{
    static const char *const what[] = { "NOT RUN", "NEVER CAME BACK", "NOTHING", "CAUGHT", "CAUGHT AFTERWARDS",
                                        "SEEN, NOT CAUGHT", "BUS FAULT", "BUS FAULT LATE", "OTHER FAULT" };
    const struct result *r = &res[i];
    int o = outcome(i);
    l_init(l);
    l_str(l, steps[i].name);
    l_to(l, 21);
    l_str(l, what[o]);
    if (o == R_WATCH || o == R_IMPRECISE) { l_str(l, " +"); l_dec(l, r->pc_off); }
    if (o == R_OTHER) { l_str(l, " "); l_hex(l, r->cfsr, 8); }
}
/* the raw words: CFSR HFSR DFSR, faults and watch exceptions taken, instructions behind the access */
static void raw_line(struct line *l, unsigned i)
{
    const struct result *r = &res[i];
    l_init(l);
    l_str(l, " "); l_hex(l, r->cfsr, 8); l_str(l, " "); l_hex(l, r->hfsr, 8); l_str(l, " "); l_hex(l, r->dfsr, 8);
    l_str(l, " F"); l_dec(l, r->faults); l_str(l, " W"); l_dec(l, r->mons); l_str(l, " +"); l_dec(l, r->pc_off);
}
static uint16_t step_colour(unsigned i)
{
    int o = outcome(i);
    if (o == R_LOST || o == R_OTHER) return RED;
    if (o == R_NONE) return GREY;
    if (steps[i].want == X_OPEN) return WHITE;
    return o == (steps[i].want == X_WATCH ? R_WATCH : R_QUIET) ? GREEN : RED;
}
static uint16_t verdict(struct line *l)
{
    l_init(l);
    l_str(l, "NULL STORE: ");
    if (!(ctrl >> 28)) { l_str(l, "NO WATCH UNIT IN THE CHIP"); return YELLOW; }
    if (dhcsr_was & DHCSR_C_DEBUGEN) { l_str(l, "NOT RUN, A DEBUGGER"); return RED; }
    if (!unit_ok) { l_str(l, "THE WATCH IS TOO SMALL"); return YELLOW; }
    if (!rom_ok) { l_str(l, "NOT RUN, ROM NOT AT 0"); return RED; }
    unsigned all = 0, caught = 0;
    for (unsigned i = 0; i < PAGE1; i++) {
        if (steps[i].want != X_OPEN && step_colour(i) != GREEN) { l_str(l, "UNKNOWN, CONTROL FAILED"); return RED; }
        if (steps[i].want == X_OPEN && steps[i].watch == F_WR && steps[i].level != L_OFF) {
            all++;
            caught += outcome(i) == R_WATCH;
        }
    }
    l_str(l, caught == all ? "CAUGHT, " : caught ? "SOMETIMES CAUGHT, " : "NOT CAUGHT, ");
    l_dec(l, caught); l_str(l, " OF "); l_dec(l, all);
    return caught == all ? CYAN : YELLOW;
}
static void unit_line(struct line *l)
{
    l_init(l);
    l_str(l, "WATCHES "); l_dec(l, ctrl >> 28); l_str(l, "  LARGEST 2^"); l_dec(l, mask_max); l_str(l, "  CTRL ");
    l_hex(l, ctrl, 8);
}
static void cost_line(struct line *l)
{
    l_init(l);
    l_str(l, "1000 STORES: OFF "); l_dec(l, cost_off); l_str(l, " ON "); l_dec(l, cost_on); l_str(l, " CYCLES");
}
static void left_line(struct line *l, int second)
{
    l_init(l);
    if (!second) {
        l_str(l, "AT START: DEMCR "); l_hex(l, demcr_was, 8); l_str(l, " DHCSR "); l_hex(l, dhcsr_was, 8);
    } else {
        l_str(l, "AT START: COMP "); l_hex(l, comp_was, 8); l_str(l, " FN "); l_hex(l, fn_was, 8);
    }
}
static uint16_t kept_line(struct line *l)
{
    l_init(l);
    l_str(l, "OVER A RESET: ");
    if (!was_armed) { l_str(l, "PRESS A TO SEE"); return GREY; }
    l_str(l, comp_was == KEPT_COMP && (fn_was & 15u) == DWT_FN_WRITE ? "WATCH KEPT, " : "WATCH GONE, ");
    l_str(l, demcr_was & DEMCR_MON_EN ? "STILL ON" : "OFF");
    return CYAN;
}
static void state_line(struct line *l)
{
    l_init(l);
    l_str(l, "REMAP "); l_dec(l, con0 >> 8 & 1u); l_str(l, "  ROM GATE "); l_dec(l, gate_was); l_str(l, " RESET ");
    l_dec(l, rst_was); l_str(l, "  ACTLR "); l_hex(l, actlr_was, 1);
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

/* ---- the USB disk: both pages as text -------------------------------------------------------------------------------- */
#define DISK_BLOCKS 6u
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
    l_init(&l); l_str(&l, "MUNIX T32"); text_line(&l);
    (void)verdict(&l); text_line(&l);
    unit_line(&l); text_line(&l);
    (void)kept_line(&l); text_line(&l);
    left_line(&l, 0); text_line(&l);
    left_line(&l, 1); text_line(&l);
    cost_line(&l); text_line(&l);
    state_line(&l); text_line(&l);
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
_Static_assert(2u * USBMSC_CHUNK * 512u <= CFG_BUF_T32_MSC_SIZE, "two transfer buffers");
static struct usbmsc_lun luns[1] = { { "AP30 T32", DISK_BLOCKS, 1, disk_read, 0 } };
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
    usbmsc_init(mscp, &io, luns, 1, "T32");
    (void)usbmsc_buffers(mscp, (void *)CFG_BUF_T32_MSC_BASE);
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
static int page;                                 /* 0: the watch, 1: the rest */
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
    if (!page) {
        title("T32: NULL STORES, WATCHED", "1/2");
        c = verdict(&l); row(&l, c);
        unit_line(&l); row(&l, GREY);
        row_y += 4;
        for (unsigned i = 0; i < PAGE1; i++) { step_line(&l, i); row(&l, step_colour(i)); }
        row_y += 4;
        c = kept_line(&l); row(&l, c);
        boot_line(&l);
        if (!pers->odd_n) l_str(&l, usb_on ? "  USB ON" : "  USB OFF");
        row(&l, pers->odd_n ? RED : GREY);
        l_init(&l); l_str(&l, "  RIGHT: PAGE 2   A: ONCE MORE"); row(&l, GREY);
    } else {
        title("T32: THE REST", "2/2");
        for (unsigned i = PAGE1; i < NSTEPS; i++) { step_line(&l, i); row(&l, step_colour(i)); }
        row_y += 4;
        cost_line(&l); row(&l, WHITE);
        row_y += 4;
        c = kept_line(&l); row(&l, c);
        left_line(&l, 0); row(&l, GREY);
        left_line(&l, 1); row(&l, GREY);
        state_line(&l); row(&l, GREY);
        row_y += 4;
        l_init(&l); l_str(&l, "LEFT: PAGE 1   A: ONCE MORE"); row(&l, GREY);
    }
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

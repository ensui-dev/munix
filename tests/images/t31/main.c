/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T31: what the chip does with a store to its boot ROM. The ROM lies at address 0, so this is what a store through a
 * null pointer does: a bus fault, or nothing at all. The stores run once, before the kernel starts, with interrupts
 * off; then a page and a small read-only USB disk with the same text show what happened. docs/t31.md.
 *
 * No flash and no card (mkimage --forbid-storage). The ROM is a mask ROM: a store cannot change it, and the image
 * checks that. A store that never comes back ends in a watchdog reset; the next start names it and leaves it out.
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

/* ---- the stores --------------------------------------------------------------------------------------------------- */
#ifndef T31_ROM                                  /* for checks in the emulator only: the same steps on other memory */
#define T31_ROM   RK_BOOTROM_BASE
#endif
#define ROM_WORDS (RK_BOOTROM_SIZE / 4u)
#define EMPTY     0x02000000u                    /* nothing there: reserved from 0x01080000 to 0x02FFFFFF */
#define ACTLR_DISDEFWBUF (1u << 1)               /* no write buffer: a store's fault belongs to that store */

void poke_w(uint32_t a, uint32_t v);
void poke_h(uint32_t a, uint32_t v);
void poke_b(uint32_t a, uint32_t v);
uint32_t poke_r(uint32_t a, uint32_t v);
void poke_run(uint32_t a, uint32_t v);
void poke_np(uint32_t a, uint32_t v);
extern const uint16_t poke_w_i[], poke_h_i[], poke_b_i[], poke_r_i[], poke_run_i[], poke_run_end[], poke_np_i[];

enum { K_NP, K_READ, K_WORD, K_HALF, K_BYTE, K_RUN };
enum { W_CONTROL, W_RAM, W_ROM, W_PAST, W_EMPTY };
static uint32_t ram_word;
#define A_RAM 1u                                 /* stands for &ram_word */
static const struct step { const char *name; uint32_t addr; uint8_t kind, where; } steps[] = {
    { "CONTROL: MUST FAULT", NVIC_ICER(7),     K_NP,   W_CONTROL },
    { "CONTROL: MUST NOT",   A_RAM,            K_WORD, W_RAM },
    { "ROM 0000 WORD",       T31_ROM,          K_WORD, W_ROM },
    { "ROM 0000 HALF",       T31_ROM,          K_HALF, W_ROM },
    { "ROM 0000 BYTE",       T31_ROM,          K_BYTE, W_ROM },
    { "ROM 008C WORD",       T31_ROM + 0x8Cu,  K_WORD, W_ROM },
    { "ROM 008C HALF",       T31_ROM + 0x8Cu,  K_HALF, W_ROM },
    { "ROM 008C BYTE",       T31_ROM + 0x8Cu,  K_BYTE, W_ROM },
    { "ROM 3FFC WORD",       T31_ROM + 0x3FFCu, K_WORD, W_ROM },
    { "ROM 3FFC HALF",       T31_ROM + 0x3FFCu, K_HALF, W_ROM },
    { "ROM 3FFC BYTE",       T31_ROM + 0x3FFCu, K_BYTE, W_ROM },
    { "ROM 0000 BUFFERED",   T31_ROM,          K_RUN,  W_ROM },
    { "PAST ROM, READ 4000", 0x4000u,          K_READ, W_PAST },      /* the ROM again, or nothing? */
    { "PAST ROM, READ FFFC", 0xFFFCu,          K_READ, W_PAST },
    { "NO MEMORY, READ",     EMPTY,            K_READ, W_EMPTY },
    { "NO MEMORY, WORD",     EMPTY,            K_WORD, W_EMPTY },
    { "NO MEMORY, BUFFERED", EMPTY,            K_RUN,  W_EMPTY },
};
#define NSTEPS (sizeof steps / sizeof steps[0])

/* kept over a watchdog reset */
#define PERSIST_MAGIC 0x54333131u                /* "T311" */
struct persist {
    uint32_t magic, boots;
    uint32_t step;                               /* 1 + the step under way, 0 = none */
    uint32_t lost;                               /* a bit per step that never came back */
    uint32_t odd_pc, odd_cfsr, odd_ipsr, odd_n;  /* a fault nobody asked for */
};
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T31_PERSIST_BASE;

struct result { uint32_t done, faults, cfsr, hfsr, bfar, pc_off, changed, same; };
static struct result res[NSTEPS];
static uint32_t con0, gate_was, rst_was, rom_sum_a, rom_sum_b, rom_diff, actlr_was, actlr_on;
static int rom_ok;

/* the handler's side of a step */
static volatile struct {
    uint32_t on, first, last;                    /* the addresses a fault may name */
    uint32_t faults, cfsr, hfsr, bfar, pc_off;
} arm;

static uint32_t pc_of(const uint16_t *p) { return (uint32_t)(uintptr_t)p & ~1u; }

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return;
    uint32_t cfsr = REG32(SCB_CFSR), hfsr = REG32(SCB_HFSR), bfar = REG32(SCB_BFAR), pc = frame[FRAME_PC] & ~1u;
    if (arm.on && pc >= arm.first && pc <= arm.last && arm.faults < 4u) {
        if (!arm.faults++) {
            arm.cfsr = cfsr;
            arm.hfsr = hfsr;
            arm.bfar = bfar;
            arm.pc_off = (pc - arm.first) / 2u;
        }
        if (pc == arm.first && !(cfsr & CFSR_BFSR_IMPRECISERR)) frame[FRAME_PC] = pc + 2u;  /* go on behind it */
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

static uint32_t rom_word(uint32_t a)             /* asm: address 0 is a null pointer to the compiler */
{
    uint32_t v;
    __asm volatile("ldr %0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
}
static uint32_t rom_sum(void)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < ROM_WORDS; i++) s = (s << 1 | s >> 31) ^ rom_word(T31_ROM + 4u * i);
    return s;
}

static void run_step(unsigned i)
{
    const struct step *s = &steps[i];
    static const uint16_t *const first[] = { poke_np_i, poke_r_i, poke_w_i, poke_h_i, poke_b_i, poke_run_i };
    uint32_t before = 0, addr = s->addr == A_RAM ? (uint32_t)(uintptr_t)&ram_word : s->addr, got = 0;
    ram_word = 0x5A5A5A5Au;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    pers->step = i + 1u;
    cpu_dsb();
    if (s->where == W_ROM) before = rom_word(s->addr & ~3u);
    REG32(SCS_ACTLR) = s->kind == K_RUN ? actlr_was & ~ACTLR_DISDEFWBUF : actlr_was | ACTLR_DISDEFWBUF;
    cpu_dsb();
    cpu_isb();
    if (s->kind != K_RUN) actlr_on = REG32(SCS_ACTLR);
    REG32(SCB_CFSR) = 0xFFFFFFFFu;
    REG32(SCB_HFSR) = 0xFFFFFFFFu;
    arm.faults = arm.cfsr = arm.hfsr = arm.bfar = arm.pc_off = 0;
    arm.first = pc_of(first[s->kind]);
    arm.last = s->kind == K_RUN ? pc_of(poke_run_end) : arm.first + 10u;    /* the store, dsb, isb, bx */
    arm.on = 1;
    cpu_dsb();
    switch (s->kind) {
    case K_NP:   poke_np(s->addr, 0); break;     /* 0 to an "interrupt off" register: no effect even if it went through */
    case K_READ: got = poke_r(addr, 0); break;
    case K_WORD: poke_w(addr, 0); break;
    case K_HALF: poke_h(s->addr, 0); break;
    case K_BYTE: poke_b(s->addr, 0); break;
    default:     poke_run(s->addr, 0); break;
    }
    arm.on = 0;
    REG32(SCS_ACTLR) = actlr_was;
    cpu_dsb();
    struct result *r = &res[i];
    r->faults = arm.faults;
    r->cfsr = arm.faults ? arm.cfsr : REG32(SCB_CFSR);
    r->hfsr = arm.hfsr;
    r->bfar = arm.bfar;
    r->pc_off = arm.pc_off;
    if (s->where == W_ROM && rom_word(s->addr & ~3u) != before) {
        r->changed = 1;                          /* not a ROM after all: put the word back */
        poke_w(s->addr & ~3u, before);
    }
    if (s->where == W_RAM && *(volatile uint32_t *)&ram_word) r->cfsr |= 1u << 31;     /* it didn't arrive */
    r->same = s->where == W_PAST && rom_ok && !r->faults && got == rom_word(T31_ROM + (s->addr & 0x3FFFu));
    r->done = 1;
    pers->step = 0;
    cpu_dsb();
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
    if (pers->step && pers->step <= NSTEPS) pers->lost |= 1u << (pers->step - 1u);
    pers->step = 0;

    con0 = GRF_REG(GRF_INTER_CON0);
    gate_was = CRU_REG(CRU_CLKGATE_CON(CLK_HCLK_BOOTROM >> 4)) >> (CLK_HCLK_BOOTROM & 15u) & 1u;
    rst_was = CRU_REG(CRU_SOFTRST_CON(RST_BOOTROM >> 4)) >> (RST_BOOTROM & 15u) & 1u;
    actlr_was = REG32(SCS_ACTLR);
    rom_ok = !(con0 & 0x100u) && !gate_was && !rst_was;      /* the ROM at 0, clocked, out of reset: else not touched */
    /* a store that never ends: reset directly after 2^24 pclk cycles, under a second */
    cru_gate(CLK_PCLK_WDT, 0);
    cru_reset(RST_WDT, 0);
    REG32(RK_WDT_BASE + WDT_TORR) = 8u;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
    REG32(RK_WDT_BASE + WDT_CR) = WDT_CR_PULSE(2u) | WDT_CR_EN;
    if (rom_ok) rom_sum_a = rom_sum();
    for (unsigned i = 0; i < NSTEPS; i++)
        if (!(pers->lost & 1u << i) && (rom_ok || steps[i].where != W_ROM)) run_step(i);
    if (rom_ok) rom_sum_b = rom_sum();
    rom_diff = rom_sum_a != rom_sum_b;
    REG32(RK_WDT_BASE + WDT_CRR) = WDT_KICK;
}

/* ---- what it means ------------------------------------------------------------------------------------------------- */
enum { R_NONE, R_LOST, R_QUIET, R_PRECISE, R_LATE, R_OTHER };
static int outcome(unsigned i)
{
    const struct result *r = &res[i];
    if (pers->lost & 1u << i) return R_LOST;
    if (!r->done) return R_NONE;
    if (r->cfsr & CFSR_BFSR_PRECISERR) return R_PRECISE;
    if (r->cfsr & CFSR_BFSR_IMPRECISERR) return R_LATE;
    return r->faults || r->cfsr ? R_OTHER : R_QUIET;
}
static void step_line(struct line *l, unsigned i)
{
    static const char *const what[] = { "NOT RUN", "NEVER CAME BACK", "NO FAULT", "BUS FAULT", "BUS FAULT, LATE", "OTHER FAULT" };
    const struct result *r = &res[i];
    int o = outcome(i);
    l_init(l);
    l_str(l, steps[i].name);
    l_to(l, 21);
    l_str(l, what[o]);
    if (o == R_LATE) { l_str(l, " +"); l_dec(l, r->pc_off); }
    if (o == R_OTHER) { l_str(l, " "); l_hex(l, r->cfsr, 8); }
    if (r->changed) l_str(l, " CHANGED");
    if (steps[i].where == W_PAST && o == R_QUIET) l_str(l, r->same ? ", THE ROM" : ", NOT THE ROM");
}
/* the raw words: CFSR HFSR BFAR, faults taken, instructions between the store and the stacked PC */
static void raw_line(struct line *l, unsigned i)
{
    const struct result *r = &res[i];
    l_init(l);
    l_str(l, "  "); l_hex(l, r->cfsr, 8); l_str(l, " "); l_hex(l, r->hfsr, 8); l_str(l, " "); l_hex(l, r->bfar, 8);
    l_str(l, " N "); l_dec(l, r->faults); l_str(l, " PC+"); l_dec(l, r->pc_off);
}
/* the answer for the ROM's stores of one sort: the outcome all share, or R_NONE = they differ or one is missing */
static int rom_outcome(int buffered)
{
    int o = -1;
    for (unsigned i = 0; i < NSTEPS; i++) {
        if (steps[i].where != W_ROM || (steps[i].kind == K_RUN) != buffered) continue;
        if (o >= 0 && outcome(i) != o) return R_NONE;
        o = outcome(i);
    }
    return o;
}
static uint16_t verdict(struct line *l, int buffered)
{
    l_init(l);
    l_str(l, buffered ? "BUFFERED STORE: " : "STORE TO ROM: ");
    int o = rom_outcome(buffered);
    if (outcome(0) != R_PRECISE || outcome(1) != R_QUIET) { l_str(l, "UNKNOWN, CONTROL FAILED"); return RED; }
    if (!rom_ok) { l_str(l, "NOT RUN, ROM NOT AT 0"); return RED; }
    for (unsigned i = 0; i < NSTEPS; i++)
        if (res[i].changed || rom_diff) { l_str(l, "IT CHANGED, SEE BELOW"); return RED; }
    if (o == R_QUIET) { l_str(l, "IGNORED"); return CYAN; }
    if (o == R_PRECISE || o == R_LATE) { l_str(l, "BUS FAULT"); return YELLOW; }
    if (o == R_LOST) { l_str(l, "THE CHIP HANGS"); return RED; }
    l_str(l, "SEE THE ROWS");
    return RED;
}
static void state_line(struct line *l)
{
    l_init(l);
    l_str(l, "REMAP "); l_dec(l, con0 >> 8 & 1u); l_str(l, "  ROM GATE "); l_dec(l, gate_was); l_str(l, " RESET ");
    l_dec(l, rst_was); l_str(l, "  ACTLR "); l_hex(l, actlr_was, 1); l_str(l, " "); l_hex(l, actlr_on, 1);
}
static uint16_t rom_line(struct line *l)
{
    l_init(l);
    l_str(l, "WHOLE ROM AFTERWARDS: ");
    l_str(l, !rom_ok ? "NOT READ" : rom_diff ? "CHANGED" : "THE SAME");
    return !rom_ok || rom_diff ? RED : GREEN;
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

/* ---- the USB disk: the page as text -------------------------------------------------------------------------------- */
#define DISK_BLOCKS 4u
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
    l_init(&l); l_str(&l, "MUNIX T31"); text_line(&l);
    (void)verdict(&l, 0); text_line(&l);
    (void)verdict(&l, 1); text_line(&l);
    state_line(&l); text_line(&l);
    (void)rom_line(&l); text_line(&l);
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
_Static_assert(2u * USBMSC_CHUNK * 512u <= CFG_BUF_T31_MSC_SIZE, "two transfer buffers");
static struct usbmsc_lun luns[1] = { { "AP30 T31", DISK_BLOCKS, 1, disk_read, 0 } };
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
    usbmsc_init(mscp, &io, luns, 1, "T31");
    (void)usbmsc_buffers(mscp, (void *)CFG_BUF_T31_MSC_BASE);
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
static void draw(void)
{
    struct line l;
    row_y = 11;
    l_init(&l); l_str(&l, "T31: A STORE TO THE BOOT ROM"); row(&l, WHITE);
    uint16_t c = verdict(&l, 0); row(&l, c);
    c = verdict(&l, 1); row(&l, c);
    row_y += 4;
    for (unsigned i = 0; i < NSTEPS; i++) {
        int o = outcome(i);
        step_line(&l, i);
        row(&l, i < 2 ? (o == (i ? R_QUIET : R_PRECISE) ? GREEN : RED) : res[i].changed || o == R_LOST || o == R_OTHER ? RED : WHITE);
    }
    row_y += 4;
    c = rom_line(&l); row(&l, c);
    state_line(&l); row(&l, GREY);
    boot_line(&l);
    if (!pers->odd_n) { l_str(&l, usb_on ? "  USB ON" : "  USB OFF"); l_str(&l, "  A: ONCE MORE"); }
    row(&l, pers->odd_n ? RED : GREY);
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
        while (input_get(&e))
            if (e.type == INPUT_PRESS && e.key == KEY_A) {
                pers->magic = 0;                 /* forget what never came back */
                cpu_dsb();
                cpu_system_reset();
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

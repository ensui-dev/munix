/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T35: what does an access of core A to core B's side of the chip do while that side's power domain (PD_HIGH) is off, and
 * does the watchdog end it if it never comes back? One access per press of A. Before it, the power unit must report the
 * domain off; a mark in PMU-SRAM says that the access is under way, and it is taken back when it has returned. What the
 * next start finds there is the answer. Interrupts are off around the access, so only the watchdog's reset can end a
 * hang. Nothing here touches a storage controller or a pin beyond screen, keys and power. docs/t35.md.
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
#include "rknanod/mailbox.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"

#define MS K_TICKS_PER_MS
#define US (K_TICKS_PER_MS / 1000u)
#define BIT_INPUT 1u
#define PD_HIGH 2u                               /* PMU_PWRDN_CON / _ST: 1 = off */
#define ACTLR_DISDEFWBUF (1u << 1)               /* no write buffer: a store's fault belongs to that store */
#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define PATTERN 0xA5C33C5Au

uint32_t t35_read(uint32_t a);
void t35_write(uint32_t a, uint32_t v);
extern const uint16_t t35_read_i[], t35_write_i[];

enum { ON = 1, WRITE = 2, GATED = 4 };           /* the domain stays on; a store; its clocks off as well */
static const struct step { const char *name; uint32_t addr; uint32_t flags; } steps[] = {
    { "CONTROL: POWER ON, MAILBOX READ",  RK_MAILBOX_BASE + MBOX_A2B_STATUS, ON },
    { "CONTROL: POWER ON, MEMORY STORE",  RK_HIGHRAM0_BASE, ON | WRITE },
    { "OFF: MAILBOX READ",                RK_MAILBOX_BASE + MBOX_A2B_STATUS, 0 },
    { "OFF: MEMORY 0 STORE",              RK_HIGHRAM0_BASE, WRITE },
    { "OFF: MEMORY 1 STORE",              RK_HIGHRAM1_BASE, WRITE },
    { "OFF, NO CLOCK: MAILBOX READ",      RK_MAILBOX_BASE + MBOX_A2B_STATUS, GATED },
    { "OFF, NO CLOCK: MEMORY 0 STORE",    RK_HIGHRAM0_BASE, WRITE | GATED },
};
#define NSTEPS (sizeof steps / sizeof steps[0])

enum { R_NONE, R_BACK, R_FAULT, R_RESET, R_NOT_OFF };
#define MAGIC 0x54333531u                        /* "T351" */
struct persist {
    uint32_t magic, boots;
    uint32_t under;                              /* 1 + the access under way, 0 = none */
    uint32_t sel, odd;
    struct { uint32_t how, value, st, cfsr; } r[NSTEPS];
};
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T35_PERSIST_BASE;
_Static_assert(sizeof(struct persist) <= CFG_BUF_T35_PERSIST_SIZE, "persist");
static uint32_t st_entry;                        /* PWRDN_ST as the boot loader left it */

static volatile uint32_t armed, cfsr_got;
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)exc_return;
    uint32_t pc = frame[FRAME_PC] & ~1u;
    if (armed && (pc == ((uint32_t)(uintptr_t)t35_read_i & ~1u) || pc == ((uint32_t)(uintptr_t)t35_write_i & ~1u))) {
        armed = 0;
        cfsr_got = REG32(SCB_CFSR);
        REG32(SCB_CFSR) = cfsr_got;
        REG32(SCB_HFSR) = REG32(SCB_HFSR);
        frame[FRAME_PC] = pc + 2u;
        cpu_dsb();
        return;
    }
    pers->odd = 0x100u | ipsr;
    cpu_dsb();
    cpu_system_reset();
}
void irq_unexpected(uint32_t ipsr)
{
    pers->odd = 0x200u | ipsr;
    cpu_dsb();
    cpu_system_reset();
}

/* ---- core B's side: everything but its core, which stays in reset --------------------------------------------------- */
static const uint8_t clks[] = {
    CLK_ASYNC_BRG, CLK_HDRAM_IF, CLK_HIRAM_IF, CLK_HCLK_HIGH, CLK_HIGH_MATRIX, CLK_HCLK_CAL_CORE,
    CLK_HDRAM(0), CLK_HDRAM(1), CLK_HDRAM(2), CLK_HDRAM(3), CLK_HDRAM(4), CLK_HDRAM(5), CLK_HDRAM(6), CLK_HDRAM(7),
    CLK_HIRAM(0), CLK_HIRAM(1), CLK_HIRAM(2), CLK_HIRAM(3),
};
static const uint8_t rsts[] = { RST_ASYNC_BRG, RST_HIGH_MATRIX, RST_HIGHRAM1, RST_HIGHRAM0 };
static void wait_us(uint32_t us) { for (k_time_t t0 = port_now(); port_now() - t0 < us * US;) { } }
static void clocks(int off)
{
    for (unsigned i = 0; i < sizeof clks; i++) cru_gate(clks[i], off);
    cru_gate(CLK_PCLK_MAILBOX, off);
    cpu_dsb();
}
static int power(int on)                         /* 1 = the power unit reports it */
{
    if (on) PMU_REG(PMU_PWRDN_CON) &= ~PD_HIGH;
    else PMU_REG(PMU_PWRDN_CON) |= PD_HIGH;
    cpu_dsb();
    for (unsigned i = 0; i < 1000u; i++) {
        if (!(PMU_REG(PMU_PWRDN_ST) & PD_HIGH) == !!on) return 1;
        wait_us(1);
    }
    return 0;
}
static void side_on(void)
{
    cru_reset(RST_CAL_CORE, 1);
    for (unsigned i = 0; i < sizeof rsts; i++) cru_reset(rsts[i], 1);
    cru_reset(RST_MAILBOX, 1);
    (void)power(1);
    clocks(0);
    wait_us(10);
    for (unsigned i = 0; i < sizeof rsts; i++) cru_reset(rsts[i], 0);
    cru_reset(RST_MAILBOX, 0);
    cpu_dsb();
    wait_us(10);
}

static void run(unsigned i)
{
    const struct step *s = &steps[i];
    uint32_t how = R_BACK, v = 0;
    __asm volatile("cpsid i" ::: "memory");
    side_on();
    if (s->flags & WRITE && s->flags & ON) t35_write(s->addr, 0);
    if (s->flags & GATED) clocks(1);
    int ok = power(!!(s->flags & ON));
    wait_us(100);
    pers->r[i].st = PMU_REG(PMU_PWRDN_ST);
    if (!ok) how = R_NOT_OFF;                    /* then the access would prove nothing */
    else {
        pers->under = i + 1u;
        cpu_dsb();
        cfsr_got = 0;
        armed = 1;
        if (s->flags & WRITE) t35_write(s->addr, PATTERN);
        else v = t35_read(s->addr);
        armed = 0;
        pers->under = 0;
        cpu_dsb();
        if (cfsr_got) how = R_FAULT;
        else if (s->flags & WRITE && s->flags & ON) v = t35_read(s->addr);
    }
    pers->r[i].value = v;
    pers->r[i].cfsr = cfsr_got;
    pers->r[i].how = how;
    cpu_dsb();
    side_on();
    __asm volatile("cpsie i" ::: "memory");
}

/* ---- the page ------------------------------------------------------------------------------------------------------- */
#define LINE_CH 43
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v) { char b[12]; l_str(l, con_dec(b, v, 1)); }
static void l_hex(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_hex(b, v, w)); }
static int row_y;
static void row(struct line *l, uint16_t fg)
{
    while (l->n < LINE_CH) l->s[l->n++] = ' ';
    l->s[l->n] = 0;
    con_text(20, row_y, l->s, fg, BLACK, 1);
    row_y += 9;
    l_init(l);
}
static void text(const char *s, uint16_t fg) { struct line l; l_init(&l); l_str(&l, s); row(&l, fg); }

static void draw(int running)
{
    struct line l;
    l_init(&l);
    row_y = 11;
    con_text(56, row_y, "T35: CORE B'S POWER OFF", WHITE, BLACK, 1);
    row_y += 15;
    for (unsigned i = 0; i < NSTEPS; i++) {
        uint32_t how = pers->r[i].how;
        l_str(&l, i == pers->sel ? ">" : " ");
        l_dec(&l, i + 1u);
        l_str(&l, " ");
        l_str(&l, steps[i].name);
        row(&l, i == pers->sel ? YELLOW : WHITE);
        static const char *const word[] = { "-", "CAME BACK ", "BUS FAULT ", "ENDED BY A RESET", "POWER DID NOT GO OFF " };
        l_str(&l, "    ");
        l_str(&l, running && i == pers->sel ? "RUNNING NOW" : word[how <= R_NOT_OFF ? how : 0]);
        if (how == R_BACK) l_hex(&l, pers->r[i].value, 8);
        if (how == R_FAULT) l_hex(&l, pers->r[i].cfsr, 8);
        if (how != R_NONE) { l_str(&l, " ST "); l_hex(&l, pers->r[i].st, 2); }
        int good = !(steps[i].flags & ON) || (how == R_BACK && (!(steps[i].flags & WRITE) || pers->r[i].value == PATTERN));
        row(&l, how == R_NONE ? GREY : good ? GREEN : RED);
    }
    row_y += 4;
    l_str(&l, "STARTS "); l_dec(&l, pers->boots); l_str(&l, "  POWER AT START ");
    l_str(&l, st_entry & PD_HIGH ? "OFF" : "ON");
    if (pers->odd) { l_str(&l, "  ODD "); l_hex(&l, pers->odd, 3); }
    row(&l, pers->odd ? RED : GREY);
    row_y += 4;
    if (running) {
        text("IF THIS STAYS FOR 30 SECONDS, IT HANGS:", RED);
        text("TAKE A PHOTO, THEN HOLD POWER FOR 8 S", RED);
    } else {
        text("UP / DOWN: CHOOSE   A: RUN IT", GREY);
        text("", GREY);
    }
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    draw(0);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 500u * MS, &got);
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_UP && pers->sel) pers->sel--;
            if (e.key == KEY_DOWN && pers->sel + 1u < NSTEPS) pers->sel++;
            if (e.key != KEY_A) continue;
            draw(1);
            k_sleep(1000u * MS);                 /* time to read it: a hang leaves it there */
            run(pers->sel);
            if (pers->sel + 1u < NSTEPS) pers->sel++;
        }
        draw(0);
    }
}
static struct k_task t_ui;
static uint32_t s_ui[768] __attribute__((aligned(8)));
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
    REG32(0xE000E008u) |= ACTLR_DISDEFWBUF;
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    st_entry = PMU_REG(PMU_PWRDN_ST);
    if (pers->magic != MAGIC || pers->sel >= NSTEPS || pers->under > NSTEPS) {
        for (volatile uint32_t *p = (volatile uint32_t *)pers; p < (volatile uint32_t *)(pers + 1); p++) *p = 0;
        pers->magic = MAGIC;
    }
    pers->boots++;
    if (pers->under) {                           /* it never came back; the watchdog's reset, unless Power was held */
        pers->r[pers->under - 1u].how = R_RESET;
        pers->sel = pers->under < NSTEPS ? pers->under : NSTEPS - 1u;
        pers->under = 0;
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

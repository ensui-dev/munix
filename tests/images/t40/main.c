/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T40: five ways to restart the chip, from a quiet state and from a busy one. Which come back, how soon, and what does
 * each clear? Then the same ways into the boot loader's USB mode. docs/t40.md.
 * The watchdog is left running over a restart: a hang behind it should end by itself after some seconds.
 * It reads the card and the internal flash. It writes its log to the internal flash, in the test logs' own place.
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
#include "rknanod/usbotg.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_clk.h"
#include "munix/rk_dmac.h"
#include "munix/rk_mshc.h"
#include "munix/rk_usbd.h"
#include "munix/rk_vop.h"
#include "munix/sdcard.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/testlog.h"
#if CFG_T40_AUTO
#include "munix/autorun.h"                       /* T40A: steps 1 to 5 by itself, then into the loader (docs/autorun.md) */
#endif

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_USB   2u
#define WDT(r) REG32(RK_WDT_BASE + (r))
#define AIRCR_LOADER 0x05FA0007u                 /* as the boot loader restarts itself; bits 0 and 1 are for debuggers only */

/* ---- the steps ----------------------------------------------------------------------------------------------------------- */
enum { W_PLAIN, W_OURS, W_LOADERS, W_CRU, W_WDT };
static const char *const way_name[5] = { "PLAIN", "OURS", "LOADER'S", "CRU", "WATCHDOG" };
#define S_STORE 1u                               /* card and internal flash set up and read, with DMA */
#define S_CLOCK 2u                               /* core A at 200 MHz */
#define S_USB   4u                               /* the USB controller on the cable until the computer has asked, 16 s at most */
#define S_ALL   7u
struct step { uint8_t way, state, loader; };
static const struct step steps[] = {
    { W_OURS, S_USB, 0 }, { W_OURS, S_ALL, 0 }, { W_CRU, S_USB, 0 }, { W_WDT, S_USB, 0 }, { W_OURS, S_USB, 0 },
    { W_OURS, 0, 1 }, { W_OURS, S_USB, 1 }, { W_OURS, S_ALL, 1 }, { W_CRU, S_ALL, 1 },
};
#define NSTEP (sizeof steps / sizeof steps[0])
#define FIRST_LOADER 5u
#define WD_SHORT 12u                             /* 2^28 pclk: 22 s at 12 MHz, 11 s at the loader's 24 MHz */
#define WD_LONG  14u                             /* 2^30: 45 s at 24 MHz, time to talk to the loader */

/* ---- kept over a restart --------------------------------------------------------------------------------------------------- */
#define MAGIC 0x54343033u                        /* "T403" */
enum { AT_REST, AT_SETUP, AT_RESTART };
#define NREG 96u
struct persist { uint32_t magic, step, at, tick, back, came_late, lost, usb_ok, cold; uint32_t first[NREG]; };
static volatile struct persist *const pers = (volatile struct persist *)CFG_BUF_T40_PERSIST_BASE;
_Static_assert(sizeof(struct persist) <= CFG_BUF_T40_PERSIST_SIZE, "persist");

#if CFG_T40_AUTO
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }
#else
void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)frame; (void)exc_return; (void)ipsr; cpu_system_reset(); for (;;) { } }
void irq_unexpected(uint32_t ipsr) { (void)ipsr; cpu_system_reset(); for (;;) { } }
#endif

/* ---- what the start finds, read before anything else ------------------------------------------------------------------------ */
static struct found { uint32_t reg[4], mode, sel0, sel1, pll0, pll1, inter0, gate8, rst[4], wdt, wdt_now, chen, pull20, usbphy0, dctl, dsts, tick, tctl; } f;
/* the clock unit's and the system registers' (GRF) readable words: what a power-on gives, and what a restart leaves different */
static const struct { uint8_t grf, from, to; } range[] = {
    { 0, 0x00, 0x08 }, { 0, 0x10, 0x44 }, { 0, 0x50, 0x54 }, { 0, 0x80, 0xA4 }, { 0, 0xC0, 0xCC }, { 0, 0xE0, 0xE4 }, { 0, 0xF4, 0xF8 },
    { 1, 0x80, 0xBC }, { 1, 0xC4, 0xC4 }, { 1, 0xCC, 0xCC }, { 1, 0xE0, 0xE8 }, { 1, 0x60, 0x70 },
    { 2, 0, 8 }, { 3, 0, 8 }, { 4, 0, 8 },       /* the pins: level set, direction, level read */
    { 1, 0x00, 0x5C },                           /* (last: the pins, which this image itself sets) */
};
static uint32_t now_reg[NREG];
static unsigned each_reg(void (*fn)(unsigned k, unsigned grf, unsigned off))
{
    unsigned k = 0;
    for (unsigned r = 0; r < sizeof range / sizeof range[0]; r++)
        for (unsigned o = range[r].from; o <= range[r].to; o += 4u, k++) if (k < NREG) fn(k, range[r].grf, o);
    return k;
}
static int gated(unsigned id);
static void snap(unsigned k, unsigned grf, unsigned off)
{
    static const uint32_t bank[3] = { RK_GPIO0_BASE, RK_GPIO1_BASE, RK_GPIO2_BASE };
    static const uint8_t clk[3] = { CLK_PCLK_GPIO0, CLK_PCLK_GPIO1, CLK_PCLK_GPIO2 };
    if (grf < 2u) now_reg[k] = grf ? GRF_REG(off) : CRU_REG(off);
    else now_reg[k] = gated(clk[grf - 2u]) ? 0xFFFFFFFFu : REG32(bank[grf - 2u] + (off == 8u ? GPIO_EXT_PORT : off));
}
static int gated(unsigned id) { return (int)((CRU_REG(CRU_CLKGATE_CON(id >> 4)) >> (id & 15u)) & 1u); }
static int held(unsigned id) { return (int)((CRU_REG(CRU_SOFTRST_CON(id >> 4)) >> (id & 15u)) & 1u); }
static void look(void)
{
    f.tick = REG32(TIMER_CH(0) + TIMER_CUR0);
    f.tctl = REG32(TIMER_CH(0) + TIMER_CTRL);
    (void)each_reg(snap);
    for (unsigned i = 0; i < 4; i++) { f.reg[i] = PMU_REG(PMU_SYS_REG(i)); f.rst[i] = CRU_REG(CRU_SOFTRST_CON(i)); }
    f.mode = CRU_REG(CRU_MODE_CON);
    f.sel0 = CRU_REG(CRU_CLKSEL_CON(0));
    f.sel1 = CRU_REG(CRU_CLKSEL_CON(1));
    f.pll0 = CRU_REG(CRU_APLL_CON0);
    f.pll1 = CRU_REG(CRU_APLL_CON1);
    f.inter0 = GRF_REG(GRF_INTER_CON0);
    f.gate8 = CRU_REG(CRU_CLKGATE_CON(8));
    f.pull20 = GRF_REG(GRF_PULL(2, 0));
    f.usbphy0 = GRF_REG(GRF_USBPHY_CON(0));
    f.wdt = gated(CLK_PCLK_WDT) ? 0xFFFFu : WDT(WDT_CR);
    f.wdt_now = gated(CLK_PCLK_WDT) ? 0 : WDT(WDT_CCVR);
    f.chen = REG32(RK_DMAC1_BASE + DMAC_CHEN_REG);
    f.dctl = f.dsts = 0xFFFFFFFFu;               /* not read: its clock is off or it is held in reset */
    if (!gated(CLK_HCLK_USBC) && !held(RST_USBOTG) && !held(RST_USBGLB)) { f.dctl = USB_REG(USB_DCTL); f.dsts = USB_REG(USB_DSTS); }
}

/* ---- the states ---------------------------------------------------------------------------------------------------------------- */
static struct k_task t_ui;
static struct sd_card card, flash;
static uint32_t buf[128u * 8u] __attribute__((aligned(8)));
static void storage_on(void)
{
    rk_dmac1_init();
    mshc_use_dma_for(MSHC_EMMC, 1);
    mshc_use_dma_for(MSHC_SDMMC, 2);
    struct sd_card *c[2] = { &flash, &card };
    for (unsigned i = 0; i < 2; i++) {
        if (i && gpio_read(BOARD_PIN_CARD_DETECT) != 0) { tl_note("   NO CARD IN"); break; }
        if (sd_identify(c[i], i ? MSHC_SDMMC : MSHC_EMMC)) { tl_note(i ? "   THE CARD DOESN'T ANSWER" : "   THE FLASH DOESN'T ANSWER"); continue; }
        if (c[i]->is_sd && sd_set_width4(c[i]) == 0) {
            sd_set_clock(c[i], 25000000u);
            if (sd_set_high_speed(c[i]) == 0) sd_set_clock(c[i], 50000000u);
        }
        c[i]->dma = 1;
        for (uint32_t k = 0; k < 32u; k++) if (sd_read_multi(c[i], k * 8u, 8, buf)) { tl_note("   A READ FAILED"); break; }
    }
}
static void fast(void)
{
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1, .apb_log2 = 3 };
    k_sleep(30u * MS);
    rk_vop_timing(4, 16, 4);
    uint32_t c = port_crit_enter();
    int rc = rk_clk_set(&c200, 0);
    port_crit_exit(c);
    input_set_core_hz(rk_clk_sys_hz());
    if (rc) tl_note("   200 MHZ: FAILED");
}
/* the computer sees a device that refuses every question: enough to have the controller and the PHY in use */
static unsigned usb_resets, usb_setups;
static int usb_speed;
static void u_reset(void *c) { (void)c; usb_resets++; }
static void u_enum(void *c, unsigned v) { (void)c; usb_speed = (int)v; }
static void u_setup(void *c, const uint8_t r[8]) { (void)c; (void)r; usb_setups++; rk_usbd_ep0_stall(); }
static void u_out(void *c, unsigned e, const uint8_t *d, unsigned n) { (void)c; (void)e; (void)d; (void)n; }
static void u_in(void *c, unsigned e) { (void)c; (void)e; }
static void u_susp(void *c, int v) { (void)c; (void)v; }
static void usb_on(void)
{
    static const struct usbd_ops ops = { u_reset, u_enum, u_setup, u_out, u_in, u_susp };
    usb_resets = usb_setups = 0;
    usb_speed = -1;
    uint32_t t0 = (uint32_t)(k_now() / MS), first = 0, sts = 0, dsts = 0, tries = 0, st_or = 0, st_and = 0xFFFFFFFFu;
    rk_usbd_start(&ops, 0, &t_ui, BIT_USB);
    for (uint32_t t; (t = (uint32_t)(k_now() / MS) - t0) < 16000u && !(first && t - first > 2000u); ) {
        /* the computer may have been busy with the slow device it saw during the start: off the cable for 2 s, and once more */
        if (!tries && !first && t > 6000u) { tries = 1; USB_REG(USB_DCTL) |= DCTL_SFTDISCON; }
        if (tries == 1u && t > 8000u) { tries = 2; USB_REG(USB_DCTL) &= ~DCTL_SFTDISCON; }
        uint32_t got = 0;
        (void)k_wait(BIT_USB, 2u * MS, &got);
        sts |= USB_REG(USB_GINTSTS);
        dsts |= USB_REG(USB_DSTS);
        uint32_t v = GRF_REG(GRF_SOC_USB_STATUS);
        st_or |= v; st_and &= v;
        if (got & BIT_USB) rk_usbd_service();
        if (usb_setups && !first) first = t ? t : 1u;
    }
    if (usb_setups) pers->usb_ok |= 1u << pers->step;
    tl_line("   USB: RESETS "); tl_dec(usb_resets); tl_str(" ASKED "); tl_dec(usb_setups); tl_str(usb_speed < 0 ? " SPEED -" : usb_speed == 0 ? " HIGH" : " FULL"); tl_end();
    tl_line("   FIRST AT "); tl_dec(first); tl_str(tries ? " MS, 2ND TRY" : " MS"); tl_str(" VBUS "); tl_hex(st_or & 0xFFFFu, 4); tl_str(" "); tl_hex(st_and & 0xFFFFu, 4); tl_end();
    tl_line("   INT "); tl_hex(sts, 8); tl_str(" DSTS "); tl_hex(dsts, 8); tl_str(" OTG "); tl_hex(USB_REG(0), 8); tl_end();
}

/* ---- the ways ------------------------------------------------------------------------------------------------------------------- */
static void wait_us(uint32_t us)                 /* without interrupts: channel 0 counts 24 MHz down */
{
    uint32_t t = REG32(TIMER_CH(0) + TIMER_CUR0);
    while (t - REG32(TIMER_CH(0) + TIMER_CUR0) < us * 24u) { }
}
static void __attribute__((noreturn)) go(const struct step *s)
{
    if ((s->state & S_USB) && s->way != W_LOADERS) { rk_usbd_stop(); k_sleep(50u * MS); }       /* as M13a; the loader only disconnects */
    gpio_write(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    cpu_irq_disable();
    REG32(SYST_CSR) = 0;
    for (unsigned i = 0; i < 3; i++) PMU_REG(PMU_SYS_REG(i)) = 0xFFFF0000u | 0xA500u | pers->step;     /* marks: are they kept? */
    REG32(TIMER_CH(0) + TIMER_CTRL) = 0;
    REG32(TIMER_CH(0) + TIMER_LOAD0) = 0xFFFFFFFFu;
    REG32(TIMER_CH(0) + TIMER_LOAD1) = 0xFFFFFFFFu;
    REG32(TIMER_CH(0) + TIMER_CTRL) = TIMER_CTRL_EN;
    /* the watchdog resets at once when its time is over, without a warning first */
    WDT(WDT_TORR) = s->way == W_WDT ? 0u : s->loader ? WD_LONG : WD_SHORT;
    WDT(WDT_CR) = WDT_CR_PULSE(7u) | WDT_CR_EN;
    WDT(WDT_CRR) = WDT_KICK;
    uint32_t mark = s->loader ? PMU_MARK_LOADER_REQ : 0u;
    pers->at = AT_RESTART;
#if CFG_T40_AUTO
    autorun_planned();
#endif
    cpu_dsb();
    wait_us(10);
    pers->tick = REG32(TIMER_CH(0) + TIMER_CUR0);
    cpu_dsb();
    if (s->way == W_OURS) rk_reboot(mark);
    if (mark) PMU_REG(PMU_SYS_REG(3)) = 0xFFFF0000u | mark;
    cpu_dsb();
    switch (s->way) {
    case W_LOADERS:                              /* step by step what the loader does on its DEVICE_RESET */
        CRU_REG(CRU_SOFTRST_CON(1)) = RK_MASKED(2u, 2u);
        wait_us(100);
        CRU_REG(CRU_SOFTRST_CON(1)) = RK_MASKED(2u, 0u);
        if (s->state & S_USB) USB_REG(USB_DCTL) |= DCTL_SFTDISCON;
        wait_us(200000);
        for (unsigned i = 0; i < NVIC_REG_COUNT; i++) REG32(NVIC_ICER(i)) = 0xFFFFFFFFu;
        REG32(SCB_VTOR) = 0;
        cpu_dsb();
        REG32(SCB_AIRCR) = AIRCR_LOADER;
        cpu_dsb();
        break;
    case W_CRU:                                  /* everything but the GRF and the pins (TRM ch3.4) */
        CRU_REG(CRU_MODE_CON) = RK_MASKED(0x3F01u, 0u);
        cpu_dsb();
        wait_us(10);
        CRU_REG(CRU_GLB_SRST_FST) = CRU_GLB_SRST_MAGIC;
        cpu_dsb();
        break;
    case W_WDT:
        break;
    default:
        cpu_system_reset();
    }
    for (;;) { }
}

/* ---- the log -------------------------------------------------------------------------------------------------------------------------- */
static void step_name(unsigned n)
{
    const struct step *s = &steps[n];
    tl_dec(n + 1u); tl_str(s->loader ? " LOADER BY " : " "); tl_str(way_name[s->way]);
    tl_str(!s->state ? ", QUIET" : s->state == S_ALL ? ", ALL ON" : s->state == S_STORE ? ", STORAGE" : s->state == S_CLOCK ? ", 200 MHZ" : ", USB");
}
static unsigned shown;
static void diff(unsigned k, unsigned grf, unsigned off)
{
    if (now_reg[k] == pers->first[k] || (!grf && off == 0xE0u) || (!grf && off == 0xE4u)) return;
    if (++shown > 22u) return;                    /* (the log has room) */
    static const char *const unit[5] = { "   CRU ", "   GRF ", "   GPIO0 ", "   GPIO1 ", "   GPIO2 " };
    tl_line(unit[grf]); tl_hex(off, 2); tl_str(" "); tl_hex(pers->first[k], 8); tl_str(" NOW "); tl_hex(now_reg[k], 8); tl_end();
}
static void differs(void)
{
    shown = 0;
    if (!pers->cold) { tl_note("   NO POWER-ON TO COMPARE WITH"); return; }
    (void)each_reg(diff);
    tl_line("   DIFFERENT FROM POWER-ON: "); tl_dec(shown); tl_end();
}
static void came_back(void)
{
    unsigned n = pers->step;
    const struct step *s = &steps[n];
    if (pers->at == AT_SETUP) { tl_line(""); step_name(n); tl_str(": STOPPED"); tl_end(); pers->lost++; return; }
    /* the timer runs on over a reset of the processor alone: its time tells a start from one the watchdog had to help */
    int ran = (f.tctl & TIMER_CTRL_EN) && f.tick < pers->tick;
    uint32_t ms = ran ? (pers->tick - f.tick) / 24000u : 0;
    int late = s->way == W_PLAIN || s->way == W_OURS || s->way == W_LOADERS ? !ran : 0;
    tl_line(""); step_name(n); tl_end();
    tl_line("   BACK "); if (ran) { tl_dec(ms); tl_str(" MS"); } else tl_str("TIMER CLEARED"); if (late) tl_str(", BY THE WATCHDOG?"); tl_end();
    tl_line("   REG0-3"); for (unsigned i = 0; i < 4; i++) { tl_str(" "); tl_hex(f.reg[i] & 0xFFFFu, 4); } tl_end();
    tl_line("   MODE "); tl_hex(f.mode & 0xFFFFu, 4); tl_str(" SEL "); tl_hex(f.sel0 & 0xFFFFu, 4); tl_str(" "); tl_hex(f.sel1 & 0xFFFFu, 4); tl_str(" PLL "); tl_hex(f.pll0 & 0xFFFFu, 4); tl_str(" "); tl_hex(f.pll1 & 0xFFFFu, 4); tl_end();
    tl_line("   RST"); for (unsigned i = 0; i < 4; i++) { tl_str(" "); tl_hex(f.rst[i] & 0xFFFFu, 4); } tl_str(" G8 "); tl_hex(f.gate8 & 0xFFFFu, 4); tl_end();
    tl_line("   WDT "); tl_hex(f.wdt & 0xFFFFu, 4); tl_str(" "); tl_hex(f.wdt_now, 8); tl_str(" DMA "); tl_hex(f.chen & 0xFFFFu, 4); tl_str(" PULL "); tl_hex(f.pull20 & 0xFFFFu, 4); tl_end();
    tl_line("   USB "); tl_hex(f.dctl, 8); tl_str(" "); tl_hex(f.dsts, 8); tl_str(" PHY "); tl_hex(f.usbphy0 & 0xFFFFu, 4); tl_str(" I "); tl_hex(f.inter0 & 0xFFFFu, 4); tl_end();
    differs();
    if (late) pers->came_late |= 1u << n;
    pers->back |= 1u << n;
}
static void result(unsigned done)
{
    uint32_t all = (1u << done) - 1u, b = pers->back & all, l = pers->came_late, u = pers->usb_ok & all;
    tl_line("BACK "); tl_hex(b, 3); tl_str(" OF "); tl_hex(all, 3); tl_str(" LATE "); tl_hex(l, 3); tl_str(" USB "); tl_hex(u, 3); tl_end();
    tl_result(b == all && !l && u == all, b == all && !l ? (u == all ? "ALL CAME BACK, USB ANSWERED EACH TIME" : "ALL CAME BACK, USB NOT EACH TIME") : "NOT ALL CAME BACK, SEE THE PAGES");
}

/* ---- all of it ------------------------------------------------------------------------------------------------------------------------ */
static int key_wait(void)
{
    struct input_event e;
    for (;;) {
        while (input_get(&e))                    /* A counts when it is let go: one held over a restart starts nothing */
            if (e.type == (e.key == KEY_A ? INPUT_SHORT_RELEASE : INPUT_PRESS)) return e.key;
        uint32_t got;
        (void)k_wait(BIT_INPUT, K_FOREVER, &got);
    }
}
static void text(int y, const char *t, uint16_t c) { (void)con_text(18, y, t, c, 0, 1); }
static void num2(char *s, unsigned v) { s[0] = (char)('0' + v / 10u); s[1] = (char)('0' + v % 10u); }
static void first_page(const char *more, int go_on)
{
    tl_draw(0);
    panel_fill(0, 136, PANEL_W - 1, 146, 0);     /* the shared page says "A: once more" here */
    text(138, go_on ? more : "ALL STEPS DONE", go_on ? RGB565(255, 255, 0) : RGB565(150, 150, 150));
}
static void __attribute__((noreturn)) run(unsigned n)
{
    static char t[] = "  STEP 00 OF 00";
    num2(t + 7, n + 1u); num2(t + 13, NSTEP);
    tl_busy(t);
    pers->step = n;
    pers->at = AT_SETUP;
#if CFG_T40_AUTO
    autorun_step(n + 1u);
#endif
    cpu_dsb();
    k_sleep(700u * MS);
    const struct step *s = &steps[n];
    if (s->state & S_STORE) storage_on();
    if (s->state & S_CLOCK) fast();
    if (s->state & S_USB) usb_on();
    go(s);
}
static uint32_t s_ui[1024] __attribute__((aligned(8)));
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    unsigned next;
    if (pers->at != AT_REST) {
        came_back();
        next = pers->step + 1u;
        pers->at = AT_REST;
        if (next < FIRST_LOADER) run(next);
        result(next);
#if CFG_T40_AUTO
        uint32_t want = (1u << next) - 1u;
        int ok = (pers->back & want) == want && !pers->came_late && (pers->usb_ok & want) == want;
        autorun_end(ok, ok ? "ALL CAME BACK, USB ANSWERED EACH TIME" : "NOT AS EXPECTED, SEE THE PAGES");
#else
        (void)tl_save();
#endif
    } else {                                     /* a fresh start: A begins, LEFT and RIGHT choose the step to begin with */
        static char t[] = "A: START AT STEP 01";
        next = pers->step < NSTEP ? pers->step : 0;
#if CFG_T40_AUTO
        autorun_begin();
        run(0);
#endif
        for (;;) {
            num2(t + 17, next + 1u);
            panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, 0);
            text(60, "T40 C: RESTARTS AND USB", RGB565(255, 255, 255));
            text(90, t, RGB565(255, 255, 0));
            text(102, "LEFT, RIGHT: ANOTHER STEP", RGB565(150, 150, 150));
            text(126, "1 TO 5 RUN BY THEMSELVES, ABOUT A MINUTE.", RGB565(150, 150, 150));
            text(138, "6 TO 9 GO INTO THE LOADER, ONE AT A TIME.", RGB565(150, 150, 150));
            int k = key_wait();
            if (k == KEY_A) run(next);
            if (k == KEY_RIGHT && next + 1u < NSTEP) next++;
            if (k == KEY_LEFT && next) next--;
        }
    }
    int page = 0, pages = tl_pages();
    static char more[] = "A: STEP 00, INTO THE LOADER";
    num2(more + 8, next + 1u);
    first_page(more, next < NSTEP);
    for (;;) {                                   /* the pages; A goes on with the next way into the loader */
        int k = key_wait();
        if (k == KEY_A && next < NSTEP) run(next);
        if (k == KEY_LEFT || k == KEY_RIGHT) { page = (page + (k == KEY_RIGHT ? 1 : pages - 1)) % pages; if (page) tl_draw(page); else first_page(more, next < NSTEP); }
    }
}
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 1024, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    look();
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
#if CFG_T40_AUTO
    int goes_on = autorun_open("T40A", 30000u);
#else
    int goes_on = tl_open("T40");
#endif
    if (!goes_on || pers->magic != MAGIC || pers->step >= NSTEP || pers->at > AT_RESTART) {
        for (uint32_t i = 0; i < sizeof(struct persist) / 4u; i++) ((volatile uint32_t *)pers)[i] = 0;
        pers->magic = MAGIC;
    }
    if (!((f.reg[0] | f.reg[1] | f.reg[2]) & 0xFFFFu) && pers->at == AT_REST) {    /* (no mark of ours: a power-on) */
        for (unsigned k = 0; k < NREG; k++) pers->first[k] = now_reg[k];
        pers->cold = 1;
    }
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);      /* the card's pins, as T38 */
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
#if CFG_T40_AUTO
    if (!autorun_start())
#endif
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T13: the display service (services/display; docs/design_review.md D4): a full frame buffer in the panel's native
 * order, drawn by the CPU, sent by DMAC1 at most once per panel period. The page animates: a frame counter and a
 * moving bar redrawn every frame. A switches between the service (frame buffer + DMA) and direct drawing
 * (panel windows, as the test pages so far), so the free CPU time of the two can be compared: a lowest-priority task
 * counts loop rounds per second (FREE). B shows a full-screen bar sweeping across the scan, for a 240 fps video
 * (tearing). Nothing touches storage; no undocumented register bits.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_vop.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_dmac.h"
#include "munix/disp.h"
#include "munix/rk_clk.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u

#define BLACK  RGB565(0, 0, 0)
#define WHITE  RGB565(255, 255, 255)
#define YELLOW RGB565(255, 255, 0)
#define CYAN   RGB565(0, 255, 255)
#define GREEN  RGB565(0, 255, 0)
#define RED    RGB565(255, 64, 64)
#define GREY   RGB565(150, 150, 150)
#define LINE_CH 49
struct line { char s[LINE_CH + 1]; int n; };
static void l_init(struct line *l) { l->n = 0; l->s[0] = 0; }
static void l_str(struct line *l, const char *s) { while (*s && l->n < LINE_CH) l->s[l->n++] = *s++; l->s[l->n] = 0; }
static void l_dec(struct line *l, uint32_t v, int w) { char b[12]; l_str(l, con_dec(b, v, w)); }
static void l_pad(struct line *l) { while (l->n < LINE_CH) l->s[l->n++] = ' '; l->s[l->n] = 0; }



static volatile int use_disp = 1, sweep;
static volatile uint32_t spins, free_per_s, fps;
static uint16_t *const fbuf = (uint16_t *)CFG_BUF_T13_FB_BASE;
_Static_assert(CFG_BUF_T13_FB_SIZE >= DISP_FB_BYTES, "frame buffer");

static void spin_entry(void *arg)                /* lowest priority: counts what the others leave */
{
    (void)arg;
    for (;;)
        spins++;
}

static void txt(int x, int y, const char *s, uint16_t fg)
{
    if (use_disp) disp_text(x, y, s, fg, BLACK, 1);
    else con_text(x, y, s, fg, BLACK, 1);
}
static void fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    if (use_disp) disp_fill(x0, y0, x1, y1, c);
    else panel_fill(x0, y0, x1, y1, c);
}

static void frame(uint32_t n)
{
    struct line l;
    struct disp_stats ds;
    disp_get_stats(&ds);
    l_init(&l); l_str(&l, "T13 DISPLAY SERVICE   (A) "); l_str(&l, use_disp ? "FRAME BUFFER + DMA" : "DIRECT"); l_pad(&l);
    l.s[47] = 0; txt(4, 4, l.s, YELLOW);
    l_init(&l); l_str(&l, "FRAME "); l_dec(&l, n, 6); l_str(&l, "  FPS "); l_dec(&l, fps, 3); l_str(&l, "  FREE "); l_dec(&l, free_per_s / 1000u, 6); l_str(&l, "K"); l_pad(&l);
    l.s[47] = 0; txt(4, 20, l.s, WHITE);
    l_init(&l); l_str(&l, "FLUSHES "); l_dec(&l, ds.flushes, 1); l_str(&l, "  LAST "); l_dec(&l, ds.last_us, 1); l_str(&l, " US  MAX "); l_dec(&l, ds.max_us, 1); l_str(&l, " US"); l_pad(&l);
    l.s[47] = 0; txt(4, 32, l.s, CYAN);
    for (int r = 0; r < 12; r++) {               /* a block of changing text */
        l_init(&l); l_str(&l, "ROW "); l_dec(&l, (uint32_t)r, 2); l_str(&l, " VALUE "); l_dec(&l, n * 7u + (uint32_t)r * 13u, 8); l_pad(&l);
        l.s[40] = 0; txt(4, 52 + r * 10, l.s, r & 1 ? GREY : WHITE);
    }
    int bx = (int)(n * 4u % (DISP_W - 20));      /* a moving bar */
    fill(0, 176, DISP_W - 1, 196, BLACK);
    fill(bx, 176, bx + 19, 196, GREEN);
}

static void sweep_frame(uint32_t n)              /* B: a vertical bar across the whole screen */
{
    int bx = (int)(n * 6u % DISP_W);
    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, BLACK);
    disp_fill(bx, 0, bx + 9 < DISP_W ? bx + 9 : DISP_W - 1, DISP_H - 1, WHITE);
}

static struct k_task t_ui, t_spin;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    rk_dmac1_init();
    disp_init(fbuf, 0, 11);
    k_time_t sec = port_now() + 1000u * MS;
    uint32_t n = 0, frames = 0, sp0 = spins;
    for (;;) {
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            if (e.key == KEY_A) {
                disp_wait();
                use_disp = !use_disp;
                if (use_disp) {                  /* back to the service: native orientation, whole screen */
                    rk_vop_mode(RK_VOP_BYTE); rk_vop_cmd(0x36); rk_vop_data(0x00); rk_vop_mode(RK_VOP_PIX16);
                    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, BLACK);
                } else {                         /* direct drawing uses the landscape orientation */
                    rk_vop_mode(RK_VOP_BYTE); rk_vop_cmd(0x36); rk_vop_data(0xA0); rk_vop_mode(RK_VOP_PIX16);
                    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
                }
            }
            if (e.key == KEY_B && use_disp) {
                sweep = !sweep;
                if (!sweep)                      /* the page redraws only its own cells: clear the sweep's bar */
                    disp_fill(0, 0, DISP_W - 1, DISP_H - 1, BLACK);
            }
        }
        if (sweep && use_disp) sweep_frame(n); else frame(n);
        if (use_disp) {
            disp_flush();
            disp_wait();
        } else {                                 /* the same pace as the service: one frame per panel period */
            static k_time_t next;
            k_time_t now = port_now();
            if (!next || now > next + 16680u * K_TICKS_PER_US) next = now;
            next += 16680u * K_TICKS_PER_US;
            if (next > now) k_sleep((uint32_t)(next - now));
        }
        n++;
        frames++;
        if (port_now() >= sec) {
            fps = frames; frames = 0;
            free_per_s = spins - sp0; sp0 = spins;
            sec += 1000u * MS;
        }
    }
}

static uint32_t s_ui[768] __attribute__((aligned(8)));
static uint32_t s_spin[128] __attribute__((aligned(8)));
static const struct k_task_def ui_def = { "ui", ui_entry, 0, s_ui, 768, 10 };
static const struct k_task_def spin_def = { "spin", spin_entry, 0, s_spin, 128, 1 };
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
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
    /* as M5b: GPIO2 port A pins 0 (wheel A), 5 (PLAYON) and port B pin 9 (wheel B) as GPIO, their pulls off */
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    /* 200 MHz, as the player images (the M4D / M4N setting; SRAM response cycles on) */
    static const struct rk_clk_cfg c200 = { .refdiv = 6, .postdiv1 = 1, .postdiv2 = 2, .fbdiv = 100, .core_div = 1,
                                            .apb_log2 = 3 };
    uint32_t hz = rk_clk_set(&c200, 0) == 0 ? rk_clk_sys_hz() : 48000000u;
    k_init();
    k_task_create(&t_ui, &ui_def);
    k_task_create(&t_spin, &spin_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(hz, 24, &tm, &t_ui, BIT_INPUT);
    k_start();
}

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr)
{
    (void)frame; (void)exc_return; (void)ipsr;
    cpu_system_reset();
}

void irq_unexpected(uint32_t ipsr)
{
    (void)ipsr;
    cpu_system_reset();
}

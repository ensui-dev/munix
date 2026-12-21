/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T12: input wake-ups (docs/design_review.md I2). The input service as M5 proved it samples the wheel at 10 kHz and
 * the key ladder every 1 ms, so the CPU wakes > 11,000 times a second while nothing is touched. Its low-wake mode
 * samples the wheel only while it moves (a GPIO2 edge interrupt starts the 10 kHz sampling, 50 quiet ms stop it)
 * and the ladder every 10 ms at rest. This image shows, per second: task switches, wheel samples, edge interrupts,
 * slow ladder ticks; and the wheel's detent count and invalid samples, so the same turns can be compared in both
 * modes. A switches the mode at once. The page redraws on events and once a second only.
 * Nothing touches storage; no undocumented register bits.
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


static volatile int lowwake;
static volatile uint32_t per_s[4];               /* switches, wheel samples, edge irqs, slow ticks: last second */
static volatile int32_t wheel_pos;
static volatile uint32_t presses;
static char last_key[24] = "-";

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 12;
}

static void draw(void)
{
    struct line l;
    struct input_stats st;
    input_get_stats(&st);
    row_y = 8;
    l_init(&l); l_str(&l, "T12 INPUT WAKE-UPS"); row(&l, YELLOW);
    l_init(&l); l_str(&l, "MODE "); l_str(&l, lowwake ? "LOW-WAKE" : "FIXED 10 KHZ / 1 MS"); l_str(&l, "  (A)");
    row(&l, lowwake ? GREEN : WHITE);
    row_y += 6;
    l_init(&l); l_str(&l, "TASK SWITCHES/S "); l_dec(&l, per_s[0], 1); row(&l, CYAN);
    l_init(&l); l_str(&l, "WHEEL SAMPLES/S "); l_dec(&l, per_s[1], 1); row(&l, CYAN);
    l_init(&l); l_str(&l, "EDGE IRQS/S     "); l_dec(&l, per_s[2], 1); row(&l, CYAN);
    l_init(&l); l_str(&l, "SLOW TICKS/S    "); l_dec(&l, per_s[3], 1); row(&l, CYAN);
    row_y += 6;
    l_init(&l); l_str(&l, "WHEEL DETENTS ");
    if (wheel_pos < 0) { l_str(&l, "-"); l_dec(&l, (uint32_t)-wheel_pos, 1); } else l_dec(&l, (uint32_t)wheel_pos, 1);
    l_str(&l, "  INVALID "); l_dec(&l, st.wheel_invalid, 1); row(&l, WHITE);
    l_init(&l); l_str(&l, "SAMPLING RUNS "); l_dec(&l, st.wheel_runs, 1); l_str(&l, "  EDGE IRQS "); l_dec(&l, st.wheel_irqs, 1);
    row(&l, GREY);
    l_init(&l); l_str(&l, "KEYS "); l_dec(&l, presses, 1); l_str(&l, "  LAST "); l_str(&l, last_key); row(&l, WHITE);
    row_y += 6;
    l_init(&l); l_str(&l, "TURN ONE FULL TURN (15) EACH WAY, SLOW"); row(&l, GREY);
    l_init(&l); l_str(&l, "THEN FAST, IN BOTH MODES. B: COUNT TO 0"); row(&l, GREY);
}

static struct k_task t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    struct input_stats st;
    input_get_stats(&st);
    uint32_t sw0 = k_switch_count, sm0 = st.wheel_samples, ir0 = st.wheel_irqs, sl0 = st.slow_ticks;
    k_time_t sec = port_now() + 1000u * MS;
    for (;;) {
        uint32_t got;
        k_time_t now = port_now();
        (void)k_wait(BIT_INPUT, now < sec ? (uint32_t)(sec - now) : 1u, &got);
        int changed = 0;
        struct input_event e;
        while (input_get(&e)) {
            if (e.type != INPUT_PRESS) continue;
            presses++;
            changed = 1;
            const char *n = input_key_name(e.key);
            unsigned i = 0;
            for (; n[i] && i < sizeof last_key - 1u; i++) last_key[i] = n[i];
            last_key[i] = 0;
            if (e.key == KEY_A) { lowwake = !lowwake; input_set_lowwake(lowwake); }
            if (e.key == KEY_B) wheel_pos = 0;
        }
        int32_t d = input_wheel_take();
        if (d) { wheel_pos += d; changed = 1; }
        if (port_now() >= sec) {
            input_get_stats(&st);
            per_s[0] = k_switch_count - sw0; sw0 = k_switch_count;
            per_s[1] = st.wheel_samples - sm0; sm0 = st.wheel_samples;
            per_s[2] = st.wheel_irqs - ir0; ir0 = st.wheel_irqs;
            per_s[3] = st.slow_ticks - sl0; sl0 = st.slow_ticks;
            sec += 1000u * MS;
            changed = 1;
        }
        if (changed)
            draw();
    }
}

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
    k_init();
    k_task_create(&t_ui, &ui_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_ui, BIT_INPUT);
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

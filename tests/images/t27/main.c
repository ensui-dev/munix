/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T27: the talk with the Bluetooth module (services/bt, soc/rknanod/uart; specs peripherals.md § 3), without music.
 * A switches the module on and starts a search; UP / DOWN choose a device, A connects to it, B leaves it (or stops the
 * search), FUNCTION switches the module off, PLAY says "the music runs / rests" to it. The page shows the state, the
 * devices found, the counts, and the last bursts as they came (hex and text, with their time): what the module really
 * says is what this test is for. The raw lines contain addresses and names: photos of the page are private.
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
#include "munix/rk_uart.h"
#include "munix/bt.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define BIT_UART  2u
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
static void l_hex2(struct line *l, uint32_t v) { const char *h = "0123456789ABCDEF"; char b[3] = { h[(v >> 4) & 15], h[v & 15], 0 }; l_str(l, b); }


#define NLOG 9
struct rec { uint32_t ms; uint8_t n, tx, b[12]; };           /* the first 12 bytes; n: all of them */
static struct rec logs[NLOG];
static uint32_t nlog, bauds, keys[4];
static struct bt bt;
static int sel, dirty = 1;
static struct k_task t_ui;

static uint32_t now_ms(void) { return (uint32_t)(port_now() / MS); }
static void rec(const uint8_t *b, uint32_t n, int tx)
{
    struct rec *r = &logs[nlog++ % NLOG];
    r->ms = now_ms(); r->n = (uint8_t)n; r->tx = (uint8_t)tx;
    for (uint32_t i = 0; i < 12u; i++) r->b[i] = i < n ? b[i] : 0;
    dirty = 1;
}
static void power(int on)
{
    if (on) {
        bauds = rk_uart1_on(115200u, &t_ui, BIT_UART);
        gpio_set_output(BOARD_PIN_BT_POWER, BOARD_BT_POWER_ACTIVE_HIGH);
        return;
    }
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_CONSOLE_TX, 0);                 /* all three low: nothing driven into it while it is off */
    gpio_set_output(BOARD_PIN_BT_UART_RX, 0);
    rk_uart1_off();
}
static void send(const uint8_t *b, uint32_t n) { (void)rk_uart1_send(b, n); rec(b, n, 1); }
static void changed(void) { dirty = 1; }
static void key(unsigned k) { keys[k & 3u]++; dirty = 1; }
static const struct bt_ops ops = { power, send, changed, key, rk_uart1_again };

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}
static void l_txt(struct line *l, const char *s) { for (; *s; s++) l_str(l, (char[2]){ *s >= 32 && *s < 127 ? *s : '.', 0 }); }

static void draw(void)
{
    static const char *const st[] = { "OFF", "RESET", "STARTING", "READY", "SEARCHING", "CONNECTING", "CONNECTED", "LEAVING" };
    static const char *const why[] = { "", "NO ANSWER", "SEARCH FAILED", "CONNECT FAILED", "TIMED OUT", "LOST" };
    struct line l;
    row_y = 6;
    l_init(&l); l_str(&l, "T27 BLUETOOTH, THE TALK"); row(&l, YELLOW);
    l_init(&l); l_str(&l, st[bt.state]); l_str(&l, "  "); l_str(&l, why[bt.fail]);
    if (bt.state == BT_CONNECTING || bt.state == BT_CONNECTED) l_txt(&l, bt.dev.name);
    row(&l, bt.fail ? RED : bt.state == BT_CONNECTED ? GREEN : CYAN);
    const struct rk_uart_stats *u = rk_uart1_stats();
    l_init(&l); l_str(&l, "BYTES "); l_dec(&l, u->bytes, 0); l_str(&l, " LOST "); l_dec(&l, u->lost, 0); l_str(&l, " ERR ");
    l_dec(&l, u->errors, 0); l_str(&l, " ODD "); l_dec(&l, bt.bad, 0); l_str(&l, " BAUD "); l_dec(&l, bauds, 0); row(&l, GREY);
    l_init(&l); l_str(&l, "KEYS: PLAY "); l_dec(&l, keys[1], 0); l_str(&l, " NEXT "); l_dec(&l, keys[2], 0); l_str(&l, " PREV ");
    l_dec(&l, keys[3], 0); l_str(&l, bt.playing ? "  MUSIC RUNS" : "  MUSIC RESTS"); row(&l, GREY);
    row_y += 3;
    for (int i = 0; i < (int)BT_FOUND_MAX; i++) {
        l_init(&l);
        if (i < bt.nfound) { l_str(&l, i == sel ? "> " : "  "); l_txt(&l, bt.found[i].name[0] ? bt.found[i].name : "(NO NAME)"); }
        row(&l, i == sel ? CYAN : WHITE);
    }
    row_y += 3;
    for (uint32_t i = 0; i < NLOG; i++) {
        l_init(&l);
        if (i < nlog) {
            const struct rec *r = &logs[(nlog - 1u - i) % NLOG];
            uint32_t n = r->n < 10u ? r->n : 10u;
            l_dec(&l, r->ms % 1000000u, 6); l_str(&l, r->tx ? " > " : " < ");
            for (uint32_t k = 0; k < n; k++) l_hex2(&l, r->b[k]);
            l_str(&l, " ");
            for (uint32_t k = 0; k < n; k++) l_str(&l, (char[2]){ r->b[k] >= 32 && r->b[k] < 127 ? (char)r->b[k] : '.', 0 });
            if (r->n > n) { l_str(&l, " +"); l_dec(&l, r->n - n, 0); }
            row(&l, r->tx ? GREY : WHITE);
        } else row(&l, WHITE);
    }
    l_init(&l); l_str(&l, "A SEARCH/CONNECT B LEAVE FN OFF PLAY MUSIC"); row(&l, GREY);
}

static void pressed(unsigned k)
{
    uint32_t now = now_ms();
    if (k == KEY_UP && sel) sel--;
    if (k == KEY_DOWN && sel + 1 < bt.nfound) sel++;
    if (k == KEY_SELECT) bt_off(&bt);
    if (k == KEY_START) bt_playing(&bt, !bt.playing);
    if (k == KEY_B && bt_scan_stop(&bt, now)) (void)bt_disconnect(&bt, now);
    if (k == KEY_A) {
        if (bt.state == BT_OFF) bt_on(&bt, 0, now);
        else if (!bt.nfound) (void)bt_scan(&bt, now);
        else (void)bt_connect(&bt, &bt.found[sel], now);
    }
    if (sel >= bt.nfound) sel = 0;
    dirty = 1;
}

static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    bt_init(&bt, &ops);
    bt.stay = 1;
    power(0);
    int asked = 0;                                            /* the first search comes by itself */
    for (;;) {
        uint32_t got;
        uint8_t b[BT_BURST];
        (void)k_wait(BIT_INPUT | BIT_UART, rk_uart1_pending() ? 2u * MS : 100u * MS, &got);
        struct input_event e;
        while (input_get(&e))
            if (e.type == INPUT_PRESS) pressed(e.key);
        uint32_t n = rk_uart1_burst(b, sizeof b, 4000u);
        if (n) { rec(b, n, 0); bt_rx(&bt, b, n, now_ms()); }
        bt_tick(&bt, now_ms());
        if (bt.state == BT_OFF) asked = 0;
        if (bt.state == BT_IDLE && !asked) { asked = 1; (void)bt_scan(&bt, now_ms()); }
        if (dirty && !rk_uart1_pending()) { dirty = 0; draw(); }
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
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);   /* the module off until the test powers it */
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    GRF_REG(GRF_INTER_CON0) = RK_MASKED(0x0001u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0xF000u, 0u);
    cru_gate(CLK_PCLK_GPIO0, 0);
    cru_gate(CLK_PCLK_GPIO2, 0);
    cru_reset(RST_GPIO0, 0);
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

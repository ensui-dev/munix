/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T11: storage read tuning (docs/design_review.md C6, U8, D3, S2). The choices the earlier images took from the stock
 * firmware or picked without measuring, measured on the device:
 *  - the DMA burst between the SD/eMMC FIFO and DMAC1 (FIFOTH and DMAC1 burst: 4, 8 or 16 words; stock 16);
 *  - the size of one read command (8, 32, 128 or 256 sectors: per-command overhead against buffer memory);
 *  - spinning against sleeping while the DMA runs (S2: what the free CPU time costs in throughput).
 * Each cell reads 4 MiB (the internal flash from its FW2 slot, the microSD from sector 0x10000), the best of three,
 * in KiB/s. One page; runs by itself at power-up, about 30 s. Nothing is written; no undocumented register bits.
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
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/input.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"

#define MS K_TICKS_PER_MS
#define BIT_INPUT 1u
#define DMA_CH 1u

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

static uint8_t *const buf = (uint8_t *)CFG_BUF_T11_SECTORS_BASE;
_Static_assert(CFG_BUF_T11_SECTORS_SIZE >= 256u * 512u, "sector buffer");

static struct sd_card card[2];                   /* [0] internal, [1] microSD */
static int ok[2];
static const uint32_t lba0[2] = { 0x11000u, 0x10000u };
static const uint16_t sizes[4] = { 8, 32, 128, 256 };
static volatile uint32_t kbs[2][4][3];           /* [device][read size][burst 4 / 8 / 16] */
static volatile uint32_t spin_kbs[2];            /* 256 sectors, burst 16, spinning */
static volatile int done, cur_dev = -1;

static uint32_t measure(unsigned i, uint32_t n)
{
    uint32_t best = 0;
    for (int rep = 0; rep < 3; rep++) {
        uint32_t total = 4u * 1024u * 1024u / 512u, lba = lba0[i];
        k_time_t t0 = port_now();
        for (uint32_t got = 0; got < total; got += n, lba += n)
            if (sd_read(&card[i], lba, n, buf))
                return 0;
        uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
        uint32_t k = us ? (uint32_t)(4096ull * 1000000u / us) : 0u;
        if (k > best) best = k;
    }
    return best;
}

static void test_entry(void *arg)
{
    (void)arg;
    k_sleep(300u * MS);
    rk_dmac1_init();
    mshc_use_dma((int)DMA_CH);
    for (unsigned i = 0; i < 2u; i++) {
        if (i == 1u && gpio_read(BOARD_PIN_CARD_DETECT) != 0)
            continue;
        if (sd_identify(&card[i], i ? MSHC_SDMMC : MSHC_EMMC))
            continue;
        if (card[i].is_sd && sd_set_width4(&card[i]) == 0) {
            sd_set_clock(&card[i], 25000000u);
            if (sd_set_high_speed(&card[i]) == 0)
                sd_set_clock(&card[i], 50000000u);
        }
        card[i].dma = 1;
        ok[i] = 1;
    }
    for (unsigned i = 0; i < 2u; i++) {
        if (!ok[i]) continue;
        cur_dev = (int)i;
        mshc_sleep_while_waiting(1);
        for (unsigned s = 0; s < 4u; s++)
            for (unsigned b = 0; b < 3u; b++) {
                mshc_set_burst(b + 1u);
                kbs[i][s][b] = measure(i, sizes[s]);
            }
        mshc_set_burst(3);
        mshc_sleep_while_waiting(0);
        spin_kbs[i] = measure(i, 256);
        mshc_sleep_while_waiting(1);
    }
    for (unsigned i = 0; i < 2u; i++)
        if (ok[i]) sd_go_idle(&card[i]);
    done = 1;
    for (;;) k_sleep(1000u * MS);
}

static int row_y;
static void row(struct line *l, uint16_t fg)
{
    l_pad(l);
    l->s[(PANEL_W - 16) / 6] = 0;
    con_text(8, row_y, l->s, fg, BLACK, 1);
    row_y += 10;
}

static void draw(void)
{
    struct line l;
    row_y = 6;
    l_init(&l); l_str(&l, "T11 STORAGE READ TUNING  "); l_str(&l, done ? "DONE" : "RUNNING"); row(&l, done ? GREEN : YELLOW);
    for (unsigned i = 0; i < 2u; i++) {
        row_y += 4;
        l_init(&l); l_str(&l, i ? "MICROSD" : "INTERNAL"); l_str(&l, ok[i] ? "  KIB/S, BURST 4 / 8 / 16" : "  NOT FOUND");
        row(&l, CYAN);
        if (!ok[i]) continue;
        for (unsigned s = 0; s < 4u; s++) {
            l_init(&l); l_dec(&l, sizes[s], 3); l_str(&l, " SECT ");
            for (unsigned b = 0; b < 3u; b++) { l_dec(&l, kbs[i][s][b], 6); l_str(&l, " "); }
            row(&l, WHITE);
        }
        l_init(&l); l_str(&l, "256 SECT, 16, SPINNING "); l_dec(&l, spin_kbs[i], 6); row(&l, GREY);
    }
}

static struct k_task t_test, t_ui;
static void ui_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    panel_fill(0, 0, PANEL_W - 1, PANEL_H - 1, BLACK);
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_INPUT, 500u * MS, &got);
        struct input_event e;
        while (input_get(&e)) { }
        draw();
    }
}

static uint32_t s_test[1024] __attribute__((aligned(8)));
static uint32_t s_ui[768] __attribute__((aligned(8)));
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 12 };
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
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x00C0u, 0u);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x0C03u, 0u);
    GRF_REG(GRF_IOMUX(2, 1)) = RK_MASKED(0x000Cu, 0u);
    GRF_REG(GRF_PULL(2, 0)) = (0x21u << 16) | 0x21u;
    GRF_REG(GRF_PULL(2, 1)) = (0x02u << 16) | 0x02u;
    rk_kport_time_init();
    k_init();
    k_task_create(&t_test, &test_def);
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

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T42: how long does the microSD card take for one sector (docs/t42.md)? By itself, see docs/autorun.md.
 *   A  the next sector after a pause of 0 and 2 to 8 ms
 *   B  one to eight places in turn, 4 MiB apart, each read on sector by sector
 *   C  scattered over 64 MiB at the start, in the middle and at the end of the card
 * Each at 50 and at 25 MHz, 200 reads a row, every sector read once. It only reads the card, and keeps nothing of what it
 * reads. It writes its log to the internal flash.
 */
#include <stdint.h>
#include "armv7m.h"
#include "config.h"
#include "rknanod/memmap.h"
#include "rknanod/entry.h"
#include "rknanod/gpio.h"
#include "rknanod/cru.h"
#include "rknanod/grf.h"
#include "munix/autorun.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_kport.h"
#include "munix/rk_dmac.h"
#include "munix/rk_mshc.h"
#include "munix/rk_vop.h"
#include "munix/sdcard.h"
#include "munix/panel.h"
#include "munix/input.h"
#include "munix/testlog.h"

#define MS K_TICKS_PER_MS
#define MIB 2048u
#define N 200u
#define FIRST 16u                                /* this many times of a row of part B stand in the log one by one */

void fault_handler_c(uint32_t *frame, uint32_t exc_return, uint32_t ipsr) { (void)exc_return; (void)ipsr; autorun_fail(AR_FAULT, frame[FRAME_PC]); }
void irq_unexpected(uint32_t ipsr) { autorun_fail(AR_FAULT, 0xFFFF0000u | ipsr); }

static struct sd_card card;
static uint32_t sect[128] __attribute__((aligned(8)));
static uint16_t us[N];                           /* sorted; 65535 = that or longer */
static unsigned failed;
static const uint16_t edge[7] = { 250, 400, 550, 700, 1000, 2000, 10000 };

/* read i of a row: base + (i mod places) * apart + (i / places) * step */
static void row(const char *name, unsigned v, unsigned pause_ms, uint32_t base, unsigned places, uint32_t apart, uint32_t step, int show)
{
    unsigned in[8] = { 0 }, err = 0;
    uint16_t first[FIRST];
    (void)sd_read(&card, base, 1, sect);         /* (not timed: the row before ended somewhere else) */
    base += step;
    for (unsigned i = 0; i < N; i++) {
        if (pause_ms) k_sleep(pause_ms * MS);
        k_time_t t0 = port_now();
        int e = sd_read(&card, base + (i % places) * apart + (i / places) * step, 1, sect);
        uint32_t t = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
        err += e != 0;
        if (t > 65535u) t = 65535u;
        if (i < FIRST) first[i] = (uint16_t)t;
        unsigned k = i, c = 0;
        while (k && us[k - 1u] > t) { us[k] = us[k - 1u]; k--; }
        us[k] = (uint16_t)t;
        while (c < 7u && t >= edge[c]) c++;
        in[c]++;
    }
    tl_line(name); tl_num(v, 2); tl_num(us[0], 6); tl_num(us[N / 10u], 6); tl_num(us[N / 2u], 6); tl_num(us[N - N / 10u], 6); tl_num(us[N - 1u], 6);
    if (err) { tl_str(" E"); tl_dec(err); failed += err; }
    tl_end();
    tl_line("  "); for (unsigned c = 0; c < 8u; c++) tl_num(in[c], 4); tl_end();
    for (unsigned a = 0; show && a < FIRST; a += 8u) {
        tl_line("  "); for (unsigned i = a; i < a + 8u; i++) tl_num(first[i] > 9999u ? 999u : (first[i] + 5u) / 10u, 4); tl_end();
    }
}
static int card_on(void)
{
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0x003Cu, 0u);      /* the card's pins, as T38 */
    GRF_REG(GRF_IOMUX(1, 0)) = RK_MASKED(0x0300u, 0u);
    GRF_REG(GRF_IOMUX(0, 1)) = RK_MASKED(0x0300u, 0u);
    gpio_set_input(BOARD_PIN_CARD_DETECT);
    k_sleep(5u * MS);
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { tl_note("NO CARD IN"); return 0; }
    rk_dmac1_init();
    mshc_use_dma_for(MSHC_SDMMC, 1);
    if (sd_identify(&card, MSHC_SDMMC)) { tl_note("THE CARD DOESN'T ANSWER"); return 0; }
    if (!card.is_sd || sd_set_width4(&card)) { tl_note("NOT AN SD CARD WITH FOUR LINES"); return 0; }
    sd_set_clock(&card, 25000000u);
    if (sd_set_high_speed(&card)) { tl_note("THE CARD HAS NO HIGH SPEED"); return 0; }
    card.dma = 1;
    if (card.sectors < 1900u * MIB) { tl_note("THE CARD IS TOO SMALL, 2 GB AT LEAST"); return 0; }
    return 1;
}

static struct k_task t_test;
static uint32_t s_test[1024] __attribute__((aligned(8)));
static void test_entry(void *arg)
{
    (void)arg;
    rk_vop_init();
    panel_init();
    rk_vop_timing(1, 1, 1);
    tl_busy("THE CARD, READ ONLY");
    gpio_write(BOARD_PIN_BACKLIGHT, BOARD_BACKLIGHT_ACTIVE_HIGH);
    autorun_begin();
    autorun_step(1);
    int on = card_on();
    if (!on) k_sleep(4000u * MS);                /* (no automated image is done in less than 4 s: docs/autorun.md) */
    for (unsigned s = 0; on && s < 2u; s++) {
        uint32_t hz = sd_set_clock(&card, s ? 25000000u : 50000000u), mid = (card.sectors / 2u) & ~(MIB - 1u), a = mid + (s ? 512u : 128u) * MIB;
        tl_line(""); tl_dec(hz / 1000000u); tl_str(" MHZ   MIN   10%   50%   90%   MAX US"); tl_end();
        if (!s) tl_note("    <250 400 550 700  1M  2M 10M MORE");
        autorun_step(2u + 3u * s);
        for (unsigned p = 0; p <= 8u; p += p ? 1u : 2u) row("PAUSE ", p, p, a + p * 4u * MIB, 1, 0, 1, 0);
        autorun_step(3u + 3u * s);
        for (unsigned k = 1; k <= 8u; k++) row("PLACES", k, 0, a + (64u + 36u * (k - 1u)) * MIB, k, 4u * MIB, 1, !s && k >= 3u && k <= 6u);
        autorun_step(4u + 3u * s);
        uint32_t off = s * 64u * MIB;
        row("START ", 0, 0, off, 1, 0, 64u * MIB / (N + 1u), 0);
        row("MIDDLE", 0, 0, mid + off, 1, 0, 64u * MIB / (N + 1u), 0);
        row("END   ", 0, 0, card.sectors - 64u * MIB - off, 1, 0, 64u * MIB / (N + 1u), 0);
    }
    if (on) { tl_line("READS REPEATED "); tl_dec(card.retried); tl_str(", FAILED "); tl_dec(failed); tl_end(); sd_go_idle(&card); }
    autorun_end(on && !failed, !on ? "NO READS, SEE THE PAGES" : failed ? "SOME READS FAILED" : "ALL ROWS READ");
    for (;;) k_sleep(1000u * MS);                /* (no USB power: the pages stay) */
}
static const struct k_task_def test_def = { "test", test_entry, 0, s_test, 1024, 10 };

void __attribute__((noreturn)) munix_entry(const struct rk_entry_state *es)
{
    (void)es;
    REG32(SYST_CSR) = 0;
    REG32(SCB_SHCSR) = 0;
    for (unsigned i = 0; i < NVIC_REG_COUNT; i++) { REG32(NVIC_ICER(i)) = 0xFFFFFFFFu; REG32(NVIC_ICPR(i)) = 0xFFFFFFFFu; }
    cpu_dsb();
    cpu_isb();
    gpio_set_output(BOARD_PIN_POWERHOLD, BOARD_POWERHOLD_ACTIVE_HIGH);
    GRF_REG(GRF_IOMUX(2, 0)) = RK_MASKED(0xCF00u, 0u);
    gpio_set_output(BOARD_PIN_BT_POWER, !BOARD_BT_POWER_ACTIVE_HIGH);
    gpio_set_output(BOARD_PIN_BACKLIGHT, !BOARD_BACKLIGHT_ACTIVE_HIGH);
    (void)autorun_open("T42", 180000u);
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
    if (!autorun_start())
        k_task_create(&t_test, &test_def);
    static const struct input_timing tm = INPUT_TIMING_DEFAULT;
    input_init(48000000u, 24, &tm, &t_test, 1u);
    rk_kport_wd_start(9u);
    k_wd_kick_interval(500u * MS);
    k_start();
}

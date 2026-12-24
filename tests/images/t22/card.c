/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * T22 part 3: card read latency by pattern (docs/t22.md). Reads only: CMD17 and CMD18 through the read-only driver,
 * each command timed alone on TIMER ch1 (24 MHz) from before the command to the data in RAM. The card is read in its
 * middle quarter (base = a quarter of its sectors, 16-aligned), far from a file system's busy start.
 */
#include <stdint.h>
#include "config.h"
#include "rknanod/gpio.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_mshc.h"
#include "munix/sdcard.h"
#include "card.h"

struct card_res card_res;
static struct sd_card card;
static uint32_t sect[128] __attribute__((aligned(8)));
#define MIB 2048u                                /* sectors in 1 MiB */

static uint16_t timed(int multi, uint32_t lba, int *err)
{
    k_time_t t0 = port_now();
    int e = multi ? sd_read_multi(&card, lba, 1, sect) : sd_read(&card, lba, 1, sect);
    uint32_t us = (uint32_t)((port_now() - t0) / K_TICKS_PER_US);
    if (e && !*err) *err = e;
    return (uint16_t)(us > 65535u ? 65535u : us);
}

/* the stats of a pattern's 256 times: min, max, mean, and three percentiles (an insertion sort of a copy) */
static void stats(struct card_pat *p)
{
    static uint16_t s[CARD_N];
    uint32_t sum = 0;
    for (unsigned i = 0; i < CARD_N; i++) {
        uint16_t v = p->us[i];
        unsigned k = i;
        while (k && s[k - 1] > v) { s[k] = s[k - 1]; k--; }
        s[k] = v;
        sum += v;
    }
    p->min = s[0];
    p->max = s[CARD_N - 1];
    p->p10 = s[CARD_N / 10];
    p->p50 = s[CARD_N / 2];
    p->p90 = s[CARD_N * 9 / 10];
    p->mean = (uint16_t)(sum / CARD_N);
}
static void by_offset(struct card_pat *p, uint32_t first_lba)
{
    uint32_t sum[16] = { 0 }, n[16] = { 0 };
    for (unsigned i = 0; i < CARD_N; i++) {
        unsigned o = (first_lba + i) & 15u;
        sum[o] += p->us[i];
        n[o]++;
    }
    for (unsigned o = 0; o < 16; o++) p->off_mean[o] = (uint16_t)(n[o] ? sum[o] / n[o] : 0u);
}

void card_run(unsigned dma_ch)
{
    struct card_res *r = &card_res;
    r->state = 1;
    if (gpio_read(BOARD_PIN_CARD_DETECT) != 0) { r->state = -1; return; }
    mshc_use_dma_for(MSHC_SDMMC, (int)dma_ch);
    if (sd_identify(&card, MSHC_SDMMC)) { r->state = -2; return; }
    if (card.is_sd && sd_set_width4(&card) == 0) {
        sd_set_clock(&card, 25000000u);
        if (sd_set_high_speed(&card) == 0) sd_set_clock(&card, 50000000u);
    }
    card.dma = 1;
    r->mid = (uint8_t)sd_bits(card.cid, 127, 120);
    r->oid = (uint16_t)sd_bits(card.cid, 119, 104);
    for (unsigned i = 0; i < 5; i++) r->pnm[i] = (char)sd_bits(card.cid, 103 - 8 * i, 96 - 8 * i);
    r->pnm[5] = 0;
    r->sectors = card.sectors;
    r->clk_hz = card.clk_hz;
    r->width = card.width;
    r->hs = card.hs;
    uint32_t base = (card.sectors / 4u) & ~15u;
    if (base + (8u + CARD_N + 1u) * MIB > card.sectors) { r->state = -3; return; }   /* C's 256 MiB stride fits */
    r->base = base;
    struct card_pat *p = r->pat;
    for (unsigned i = 0; i < CARD_N; i++) p[0].us[i] = timed(0, base + i, &p[0].err);     /* A */
    uint32_t b = base + 4u * MIB, fsum = 0, fmax = 0;
    for (unsigned i = 0; i < CARD_N; i++) {                                                 /* B */
        p[1].us[i] = timed(0, b + i, &p[1].err);
        uint16_t f = timed(0, b + MIB + i, &p[1].err);
        fsum += f;
        if (f > fmax) fmax = f;
    }
    p[1].far_mean = (uint16_t)(fsum / CARD_N);
    p[1].far_max = (uint16_t)fmax;
    uint32_t c = base + 8u * MIB;
    for (unsigned i = 0; i < CARD_N; i++) p[2].us[i] = timed(0, c + i * MIB, &p[2].err);  /* C */
    for (unsigned i = 0; i < CARD_N; i++) p[3].us[i] = timed(0, base, &p[3].err);         /* D */
    uint32_t e = base + 2u * MIB;
    for (unsigned i = 0; i < CARD_N; i++) p[4].us[i] = timed(1, e + i, &p[4].err);        /* E */
    for (int k = 0; k < CARD_PATTERNS; k++) stats(&p[k]);
    by_offset(&p[0], base);
    by_offset(&p[1], b);
    r->state = 2;
}

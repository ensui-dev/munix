/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * HIFIACC FLAC filter for codec modules (executive service svc->hifi_lpc, module ABI 1.2). MUNIX specs dualcore.md
 * § HIFIACC: function 5 computes y[i] = x[i] + ((sum COEF[k] y[i - order + k]) >> shift) with a 64-bit sum, the
 * coefficients reversed; exact on the device for orders 3-32, wrong for 1-2. Fed through DMAC2 (input channel 1 to
 * the FIFO at +0x40, output channel 0 from +0xa0), in place. DMAC2's block limit (0xff8 words) is met by passes:
 * each pass takes the last `order` outputs of the one before as its warm-up (the filter copies the first `order`
 * inputs unchanged). Core A releases the clocks and resets when it powers core B. Polled, with a time limit.
 */
#include <stdint.h>
#include "rknanod/dmac.h"
#include "munix/coreb_proto.h"
#include "munix/coreb_module.h"

#define HIFI_BASE   0x01060000u
#define DMA2_BASE   0x01070000u
#define HF(o)       (*(volatile uint32_t *)(HIFI_BASE + (o)))
#define D2(o)       (*(volatile uint32_t *)(DMA2_BASE + (o)))
#define D2CH(c, o)  D2(DMAC_CH(c) + (o))
#define CH_OUT      0u                          /* hifi rx: request 0 */
#define CH_IN       1u                          /* hifi tx: request 1 */
#define PASS_MAX    0xFF8u                      /* words in one DMAC2 block */

uint32_t exec_time_us(void);                     /* exec.c */

static int ready, broken;

/* once per executive start: the stock stream set-up of the block (dualcore.md: +0x10 = 3 clear, +0x00 DMA
   control, +0x04 interrupt control; the meaning of most bits is open, design_review A4) and DMAC2 on */
static void hifi_init(void)
{
    HF(0x10) = 3u;
    HF(0x00) = 0x01080108u;
    HF(0x04) = 0x00830083u;
    D2(DMAC_CFG_REG) = 1u;
    D2(DMAC_MASK_TFR) = 0x0300u;                 /* both channels' interrupts masked (polled); write-enable bits */
    D2(DMAC_MASK_ERR) = 0x0300u;
    D2(DMAC_CLEAR_TFR) = 3u;
    D2(DMAC_CLEAR_ERR) = 3u;
    ready = 1;
}

static uint32_t phys(const void *p)              /* DMAC2 takes HIGHRAM in its 0x01000000 form */
{
    uint32_t a = (uint32_t)(uintptr_t)p;
    return a < 0x01000000u ? a + 0x01000000u : a;
}

static int one_pass(int32_t *s, uint32_t n, unsigned order, unsigned shift, const int32_t *qlp)
{
    HF(0x0c) = 0xA0000000u | n << 15;
    HF(0x04) |= 0x8000u;
    HF(0x2c) = (uint32_t)order << 16 | (uint32_t)shift << 8;
    for (unsigned k = 0; k < order; k++)
        HF(0xB000u + 4u * k) = (uint32_t)qlp[order - 1u - k];
    HF(0x0c) = 0xA0000000u | n << 15 | 3u;
    uint32_t a = phys(s);
    D2(DMAC_CLEAR_TFR) = 3u;
    D2(DMAC_CLEAR_ERR) = 3u;
    D2CH(CH_IN, DMAC_SAR) = a;
    D2CH(CH_IN, DMAC_DAR) = HIFI_BASE + 0x40u;
    D2CH(CH_IN, DMAC_LLP) = 0;
    D2CH(CH_IN, DMAC_CTL_LO) = 0x02109125u;     /* 32-bit, source increments, bursts of 8, M2P, masters 2 / 1 */
    D2CH(CH_IN, DMAC_CTL_HI) = n;
    D2CH(CH_IN, DMAC_CFG_LO) = 0x800u;
    D2CH(CH_IN, DMAC_CFG_HI) = 0x807u;          /* destination request 1 (hifi tx) */
    D2(DMAC_CHEN_REG) = (1u << CH_IN) << 8 | 1u << CH_IN;
    D2CH(CH_OUT, DMAC_SAR) = HIFI_BASE + 0xA0u;
    D2CH(CH_OUT, DMAC_DAR) = a;
    D2CH(CH_OUT, DMAC_LLP) = 0;
    D2CH(CH_OUT, DMAC_CTL_LO) = 0x00A09425u;    /* source fixed, destination increments, P2M */
    D2CH(CH_OUT, DMAC_CTL_HI) = n;
    D2CH(CH_OUT, DMAC_CFG_LO) = 0x400u;
    D2CH(CH_OUT, DMAC_CFG_HI) = 0x007u;         /* source request 0 (hifi rx) */
    D2(DMAC_CHEN_REG) = (1u << CH_OUT) << 8 | 1u << CH_OUT;
    /* about n x order core-B cycles after the input; the limit is generous (5 ms at 50 MHz for 8191 x 32) */
    uint32_t t0 = exec_time_us();
    int ok = 0;
    for (;;) {
        if (!(D2(DMAC_CHEN_REG) & (1u << CH_OUT)) && (HF(0x08) & 0x8000u)) { ok = 1; break; }
        if (D2(DMAC_RAW_ERR) & 3u) break;
        if (exec_time_us() - t0 > 30000u) break;
    }
    HF(0x04) &= ~0x8000u;
    if (!ok)                                     /* stop both channels */
        D2(DMAC_CHEN_REG) = 0x0300u;
    return ok ? 0 : -1;
}

/* s[0 .. order) warm-up, s[order .. n) residuals in; s[0 .. n) samples out. 0 = done. HIFI_REFUSED (-1) = not
   started: order < 3 or > 32, or the block failed before; s is as it was. HIFI_LOST (-2) = it timed out or failed: s holds
   neither residuals nor samples, and the block isn't used again until the executive is started afresh, as what a
   pass cut short leaves in it is not known */
int exec_hifi_lpc(int32_t *s, uint32_t n, const int32_t *qlp, unsigned order, unsigned shift)
{
    if (broken || order < 3u || order > 32u || shift > 31u || n <= order || n > 65535u)
        return HIFI_REFUSED;
    if (!ready)
        hifi_init();
    uint32_t at = 0;
    while (at + order < n) {
        uint32_t len = n - at;
        if (len > PASS_MAX) len = PASS_MAX;
        if (one_pass(s + at, len, order, shift, qlp)) {
            broken = 1;
            return HIFI_LOST;
        }
        if (at + len >= n) break;
        at += len - order;                       /* the last `order` outputs are the next pass's warm-up */
    }
    return 0;
}

void exec_hifi_reset(void) { ready = broken = 0; }
int exec_hifi_broken(void) { return broken; }

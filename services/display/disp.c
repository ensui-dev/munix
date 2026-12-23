/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Display service: native-order frame buffer, paced DMA flushes (see munix/disp.h). MUNIX specs display_input.md
 * § Panel orientation (native rows = screen columns, row 0 at the right edge, visible rows 0..295), § Bus timing
 * (DMA flush of a full frame ~4.7 ms at 200 MHz, 1/1/1), § Tearing (native order paced at 16.68 ms).
 */
#include <stdint.h>
#include "armv7m.h"
#include "rknanod/memmap.h"
#include "rknanod/vop.h"
#include "munix/kernel.h"
#include "munix/port.h"
#include "munix/rk_vop.h"
#include "munix/rk_dmac.h"
#include "munix/panel.h"
#include "munix/console.h"
#include "munix/disp.h"

#define NATIVE_COLS 240                         /* native columns = screen rows */
#define PERIOD (16680u * K_TICKS_PER_US)       /* the panel's refresh period (DI-3, M4N) */
#define BIT_FLUSH 1u

static uint16_t *fb;
static unsigned dma_ch;
static struct k_task t_disp;
static uint32_t s_disp[256] __attribute__((aligned(8)));
static struct rk_dma_lli lli[12];
static volatile int dmin = DISP_W, dmax = -1;   /* drawn since the last disp_flush(): screen columns */
static volatile int pmin = DISP_W, pmax = -1;   /* handed to the task, not yet sent */
static volatile uint32_t req_seq, done_seq;
static struct disp_stats st;
static uint8_t colfont[95][5];                  /* the 5x7 font by columns: native rows run along screen columns */

static inline uint16_t *at(int x, int y) { return fb + (DISP_W - 1 - x) * NATIVE_COLS + y; }

static void mark(int x0, int x1)
{
    uint32_t c = port_crit_enter();
    if (x0 < dmin) dmin = x0;
    if (x1 > dmax) dmax = x1;
    port_crit_exit(c);
}

static int clip(int *x0, int *y0, int *x1, int *y1)
{
    if (*x0 < 0) *x0 = 0;
    if (*y0 < 0) *y0 = 0;
    if (*x1 >= DISP_W) *x1 = DISP_W - 1;
    if (*y1 >= DISP_H) *y1 = DISP_H - 1;
    return *x0 <= *x1 && *y0 <= *y1;
}

__attribute__((optimize("O2"))) void disp_fill(int x0, int y0, int x1, int y1, uint16_t c)
{
    if (!clip(&x0, &y0, &x1, &y1))
        return;
    for (int x = x0; x <= x1; x++) {
        uint16_t *p = at(x, y0);
        for (int y = y0; y <= y1; y++)
            *p++ = c;
    }
    mark(x0, x1);
}

void disp_touch(int x0, int x1)
{
    if (x0 < 0) x0 = 0;
    if (x1 >= DISP_W) x1 = DISP_W - 1;
    if (x0 <= x1)
        mark(x0, x1);
}

void disp_pixel(int x, int y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= DISP_W || y >= DISP_H)
        return;
    *at(x, y) = c;
    mark(x, x);
}

__attribute__((optimize("O2"))) int disp_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int sc)
{
    int w = 6 * sc, h = 8 * sc, n = 0;
    while (s[n])
        n++;
    if (y < 0 || y + h > DISP_H)
        return x + n * w;
    int lo = DISP_W, hi = -1;
    for (int k = 0; k < n; k++) {
        int cx = x + k * w;
        if (cx < 0 || cx + w > DISP_W)
            continue;
        unsigned ch = (unsigned char)s[k];
        const uint8_t *gc = colfont[(ch >= 0x20u && ch <= 0x7Eu ? ch : '?') - 0x20u];
        for (int col = 0; col < 6; col++) {          /* one glyph column (bit n = row n), then scaled */
            uint32_t cb = col < 5 ? gc[col] : 0u;
            if (sc == 1) {                           /* the common case: 8 pixels, one native row */
                uint16_t *p = at(cx + col, y);
                p[0] = cb & 1u ? fg : bg;   p[1] = cb & 2u ? fg : bg;
                p[2] = cb & 4u ? fg : bg;   p[3] = cb & 8u ? fg : bg;
                p[4] = cb & 16u ? fg : bg;  p[5] = cb & 32u ? fg : bg;
                p[6] = cb & 64u ? fg : bg;  p[7] = bg;
                continue;
            }
            for (int sx = 0; sx < sc; sx++) {        /* one screen column = one native row: contiguous */
                uint16_t *p = at(cx + col * sc + sx, y);
                for (int row = 0; row < 8; row++) {
                    uint16_t v = (cb >> row) & 1u ? fg : bg;
                    for (int sy = 0; sy < sc; sy++)
                        *p++ = v;
                }
            }
        }
        if (cx < lo) lo = cx;
        if (cx + w - 1 > hi) hi = cx + w - 1;
    }
    if (hi >= lo)
        mark(lo, hi);
    return x + n * w;
}

void disp_blit(int x, int y, int w, int h, const uint16_t *px)
{
    for (int i = 0; i < w; i++) {
        int sx = x + i;
        if (sx < 0 || sx >= DISP_W)
            continue;
        for (int j = 0; j < h; j++) {
            int sy = y + j;
            if (sy >= 0 && sy < DISP_H)
                *at(sx, sy) = px[j * w + i];
        }
    }
    int x0 = x < 0 ? 0 : x, x1 = x + w - 1 >= DISP_W ? DISP_W - 1 : x + w - 1;
    if (x1 >= x0 && w > 0 && h > 0)
        mark(x0, x1);
}

uint16_t *disp_fb(void) { return fb; }

void disp_flush(void)
{
    uint32_t c = port_crit_enter();
    if (dmax >= dmin) {
        if (dmin < pmin) pmin = dmin;
        if (dmax > pmax) pmax = dmax;
        dmin = DISP_W;
        dmax = -1;
    }
    uint32_t seq = ++req_seq;
    port_crit_exit(c);
    (void)seq;
    k_signal(&t_disp, BIT_FLUSH);
}

void disp_wait(void)
{
    while ((int32_t)(done_seq - req_seq) < 0)
        k_sleep(1000u * K_TICKS_PER_US);
}

void disp_get_stats(struct disp_stats *s) { *s = st; }

/* native rows r0..r1 (all 240 columns) to the panel */
static void send_rows(int r0, int r1)
{
    struct rk_dma_m2p p = {
        .dst = RK_VOP_BASE + VOP_MCU_DATA, .request = 14u, .width = RK_DMA_W32, .msize = 3u,
    };
    uint32_t words = (uint32_t)(r1 - r0 + 1) * NATIVE_COLS / 2u;
    panel_window_raw(0, r0, NATIVE_COLS - 1, r1);
    rk_vop_mode(RK_VOP_PIX32_HWS);
    if (rk_dma_m2p_start(dma_ch, &p, fb + r0 * NATIVE_COLS, words, lli, sizeof lli / sizeof lli[0]) != RK_DMA_OK) {
        st.dma_errors++;
    } else {
        /* about 33 ns per byte at 200 MHz with 1/1/1 (M4D): sleep most of it, then poll in 200 us steps */
        uint32_t est_us = words * 4u * 33u / 1000u;
        if (est_us > 400u)
            k_sleep((est_us - 200u) * K_TICKS_PER_US);
        k_time_t end = port_now() + 50u * 1000u * K_TICKS_PER_US;
        while (rk_dma_busy(dma_ch)) {
            if (port_now() > end) {
                rk_dma_abort(dma_ch);
                st.dma_timeouts++;
                break;
            }
            k_sleep(200u * K_TICKS_PER_US);
        }
    }
    rk_vop_drain(24000u);
    rk_vop_mode(RK_VOP_PIX16);
}

static void disp_entry(void *arg)
{
    (void)arg;
    k_time_t last = 0;
    for (;;) {
        uint32_t got;
        (void)k_wait(BIT_FLUSH, K_FOREVER, &got);
        k_time_t now = port_now();
        if (last && now - last < PERIOD)               /* one flush per panel period, in step with the last */
            k_sleep((uint32_t)(PERIOD - (now - last)));
        uint32_t c = port_crit_enter();
        int lo = pmin, hi = pmax;
        uint32_t seq = req_seq;
        pmin = DISP_W;
        pmax = -1;
        port_crit_exit(c);
        if (hi >= lo) {
            last = port_now();
            send_rows(DISP_W - 1 - hi, DISP_W - 1 - lo);
            uint32_t us = (uint32_t)((port_now() - last) / K_TICKS_PER_US);
            st.flushes++;
            st.rows += (uint32_t)(hi - lo + 1);
            st.last_us = us;
            if (us > st.max_us) st.max_us = us;
        }
        done_seq = seq;
    }
}

void disp_init(uint16_t *buf, unsigned ch, uint8_t prio)
{
    fb = buf;
    dma_ch = ch;
    for (unsigned c = 0; c < 95u; c++)
        for (unsigned col = 0; col < 5u; col++) {
            uint8_t b = 0;
            for (unsigned row = 0; row < 7u; row++)
                b |= (uint8_t)(((console_font5x7[c][row] >> (4u - col)) & 1u) << row);
            colfont[c][col] = b;
        }
    rk_vop_mode(RK_VOP_BYTE);                   /* native orientation (MADCTL 0x00) */
    rk_vop_cmd(0x36);
    rk_vop_data(0x00);
    rk_vop_mode(RK_VOP_PIX16);
    for (uint32_t i = 0; i < DISP_W * NATIVE_COLS; i++)
        fb[i] = 0;
    dmin = 0;
    dmax = DISP_W - 1;
    static const struct k_task_def def = { "disp", disp_entry, 0, s_disp, 256, 0 };
    struct k_task_def d = def;
    d.prio = prio;
    k_task_create(&t_disp, &d);
    disp_flush();
}

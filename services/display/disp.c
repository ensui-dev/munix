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
#define BIT_DMA 2u                              /* from dma_done: the transfer is over */

static uint16_t *fb;
static unsigned dma_ch;
static struct k_task t_disp;
static uint32_t s_disp[256] __attribute__((aligned(8)));
#define NLLI 40                                 /* a full flush needs 9 blocks; a rectangle one per native row */
static struct rk_dma_lli lli[NLLI];
/* dirty areas as up to four screen rectangles: drawn since the last disp_flush(), and handed to the task */
#define NRECT 4
struct rect { int x0, y0, x1, y1; };
static struct rect drawn[NRECT], pend[NRECT];
static volatile int ndrawn, npend;
static volatile uint32_t req_seq, done_seq;
static struct disp_stats st;
static uint8_t colfont[95][5];                  /* the 5x7 font by columns: native rows run along screen columns */

static inline uint16_t *at(int x, int y) { return fb + (DISP_W - 1 - x) * NATIVE_COLS + y; }

/* add r to a list of up to NRECT rectangles: merged into one it touches, else appended, else into the one it grows
   least */
static void add_rect(struct rect *list, volatile int *n, struct rect r)
{
    int best = -1;
    long bestgrow = 0;
    for (int i = 0; i < *n; i++) {
        struct rect *q = &list[i];
        int touch = r.x0 <= q->x1 + 1 && q->x0 <= r.x1 + 1 && r.y0 <= q->y1 + 1 && q->y0 <= r.y1 + 1;
        struct rect u = { r.x0 < q->x0 ? r.x0 : q->x0, r.y0 < q->y0 ? r.y0 : q->y0,
                          r.x1 > q->x1 ? r.x1 : q->x1, r.y1 > q->y1 ? r.y1 : q->y1 };
        long grow = (long)(u.x1 - u.x0 + 1) * (u.y1 - u.y0 + 1) - (long)(q->x1 - q->x0 + 1) * (q->y1 - q->y0 + 1);
        if (touch) {
            *q = u;
            return;
        }
        if (best < 0 || grow < bestgrow) {
            best = i;
            bestgrow = grow;
        }
    }
    if (*n < NRECT) {
        list[(*n)++] = r;
        return;
    }
    struct rect *q = &list[best];
    *q = (struct rect){ r.x0 < q->x0 ? r.x0 : q->x0, r.y0 < q->y0 ? r.y0 : q->y0,
                        r.x1 > q->x1 ? r.x1 : q->x1, r.y1 > q->y1 ? r.y1 : q->y1 };
}

static void mark_rect(int x0, int y0, int x1, int y1)
{
    uint32_t c = port_crit_enter();
    add_rect(drawn, &ndrawn, (struct rect){ x0, y0, x1, y1 });
    port_crit_exit(c);
}

static void mark(int x0, int x1) { mark_rect(x0, 0, x1, DISP_H - 1); }

static int clip(int *x0, int *y0, int *x1, int *y1)
{
    if (!fb) return 0;                           /* lent: nothing to draw into */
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
    mark_rect(x0, y0, x1, y1);
}

void disp_touch(int x0, int x1)
{
    disp_touch_rect(x0, 0, x1, DISP_H - 1);
}

void disp_touch_rect(int x0, int y0, int x1, int y1)
{
    if (clip(&x0, &y0, &x1, &y1))
        mark_rect(x0, y0, x1, y1);
}

void disp_pixel(int x, int y, uint16_t c)
{
    if (!fb || x < 0 || y < 0 || x >= DISP_W || y >= DISP_H)
        return;
    *at(x, y) = c;
    mark_rect(x, y, x, y);
}

__attribute__((optimize("O2,no-tree-loop-distribute-patterns"))) int disp_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int sc)
{
    int w = 6 * sc, h = 8 * sc, n = 0;
    while (s[n])
        n++;
    if (y < 0 || y + h > DISP_H)
        return x + n * w;
    int lo = DISP_W, hi = -1;
    for (int k = 0; k < n; k++) {
        int cx = x + k * w;
        if (!fb || cx < 0 || cx + w > DISP_W)    /* (no fb: lent, M-114) */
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
        mark_rect(lo, y < 0 ? 0 : y, hi, y + h - 1 >= DISP_H ? DISP_H - 1 : y + h - 1);
    return x + n * w;
}

void disp_blit(int x, int y, int w, int h, const uint16_t *px)
{
    if (!fb) return;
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
    int y0 = y < 0 ? 0 : y, y1 = y + h - 1 >= DISP_H ? DISP_H - 1 : y + h - 1;
    if (x1 >= x0 && y1 >= y0 && w > 0 && h > 0)
        mark_rect(x0, y0, x1, y1);
}

uint16_t *disp_fb(void) { return fb; }

static volatile uint32_t *m_req, *m_done, *m_us;    /* mirrors of the counters (an app's display page) */

void disp_mirror(volatile uint32_t *req, volatile uint32_t *done, volatile uint32_t *last_us)
{
    uint32_t c = port_crit_enter();
    m_req = req;
    m_done = done;
    m_us = last_us;
    if (last_us) *last_us = st.last_us;
    if (req) *req = req_seq;
    if (done) *done = done_seq;
    port_crit_exit(c);
}

void disp_flush(void)
{
    uint32_t c = port_crit_enter();
    for (int i = 0; i < ndrawn; i++)
        add_rect(pend, &npend, drawn[i]);
    ndrawn = 0;
    uint32_t seq = ++req_seq;
    if (m_req) *m_req = seq;
    port_crit_exit(c);
    k_signal(&t_disp, BIT_FLUSH);
}

void disp_lend(void)
{
    uint32_t c = port_crit_enter();
    fb = 0;
    ndrawn = 0;
    port_crit_exit(c);
}

void disp_back(uint16_t *buf)
{
    for (uint32_t *w = (uint32_t *)(void *)buf, *e = w + DISP_W * NATIVE_COLS / 2u; w < e; w += 2) { w[0] = 0; w[1] = 0; }
    fb = buf;
}

void disp_wait(void)
{
    while ((int32_t)(done_seq - req_seq) < 0)
        k_sleep(1000u * K_TICKS_PER_US);
}

void disp_get_stats(struct disp_stats *s) { *s = st; }

/* the DMA just started: the task sleeps until its transfer-complete interrupt (the DMA driver's hook, dma_done),
 * so core A runs other tasks or idles for the whole transfer (design review D8). The earlier wait, an estimated
 * sleep and then 20 us sleeps, spun through every transfer under 80 us, reading the clock each pass: in T21 that
 * was about a fifth of core A's busy time (port_now 18.4 % of the samples, the switch path ~10 %). 50 ms without
 * the interrupt aborts the channel. */
static volatile uint32_t dma_err_seen;
static volatile k_time_t dma_end;               /* when the last transfer's interrupt came (D10) */

static void dma_done(unsigned ch, int err)
{
    (void)ch;
    if (err)
        dma_err_seen = 1;
    else
        dma_end = port_now();
    k_signal(&t_disp, BIT_DMA);
}

/* just before each DMA start: no FIFO time from an earlier transfer is left (a batch of a tall rectangle whose
   interrupt comes before dma_finish runs, or one that fails, must not leave the previous batch's end for the drain) */
static void dma_arm(void)
{
    dma_end = 0;
    rk_vop_fifo_since(0);
}

static void dma_finish(void)
{
    uint32_t got;
    k_time_t end = port_now() + 50u * 1000u * K_TICKS_PER_US;
    int aborted = 0;
    while (rk_dma_busy(dma_ch)) {
        k_time_t now = port_now();
        if (now >= end) {
            rk_dma_abort(dma_ch);
            st.dma_timeouts++;
            aborted = 1;                         /* the FIFO's last entry: unknown */
            break;
        }
        if (k_wait(BIT_DMA, (uint32_t)(end - now), &got) != K_OK)
            continue;                            /* the timeout: checked above */
        /* woken: the enable bit falls with the interrupt; a wake left over from an aborted transfer waits again */
        for (unsigned i = 0; i < 64u && rk_dma_busy(dma_ch); i++) {
        }
    }
    (void)k_wait(BIT_DMA, K_NOWAIT, &got);       /* a wake of this transfer that came before the busy check */
    if (dma_err_seen) {
        dma_err_seen = 0;
        st.dma_errors++;
    } else if (!aborted) {
        /* the last pixels went into the VOP FIFO at the interrupt: the next drain (the next window's switch, or the
           flush's end) counts from then, not from after this task's wake-up (design review D10). Read whole: the
           interrupt may still be on its way when the enable bit has fallen, and a torn 64-bit time would void the
           bound (GCC emits an LDRD here, which an interrupt restarts, but nothing in C promises that); 0 (not yet
           come) leaves the full bound */
        uint32_t c = port_crit_enter();
        k_time_t e = dma_end;
        port_crit_exit(c);
        if (e)
            rk_vop_fifo_since(e);
    }
}

/* a screen rectangle: native rows (screen columns) x1..x0 and native columns (screen rows) y0..y1, widened to an even
   pair for the 32-bit transfer. One panel window and one mode change for the whole rectangle; the rows go as gather
   DMAs of NLLI rows each, back to back (the panel's write pointer simply continues), and one drain at the end
   (D-030: only the area's bytes over the bus, and no per-batch window or mode changes, each of which drains the VOP
   FIFO for at least ~10 us) */
static void send_rect(int x0, int y0, int x1, int y1)
{
    struct rk_dma_m2p p = {
        .dst = RK_VOP_BASE + VOP_MCU_DATA, .request = 14u, .width = RK_DMA_W32, .msize = 3u,
    };
    int c0 = y0 & ~1, c1 = y1 | 1;
    if (c1 >= NATIVE_COLS) c1 = NATIVE_COLS - 1;
    uint32_t words = (uint32_t)(c1 - c0 + 1) / 2u;
    int r0 = DISP_W - 1 - x1, r1 = DISP_W - 1 - x0;
    panel_window_raw(c0, r0, c1, r1);
    rk_vop_mode_drained(RK_VOP_PIX32_HWS);      /* the window's switch to PIX16 drained its commands */
    for (int r = r0; r <= r1; r += NLLI) {
        int k = r1 - r + 1 < NLLI ? r1 - r + 1 : NLLI;
        dma_arm();
        if (rk_dma_m2p_rows(dma_ch, &p, fb + r * NATIVE_COLS + c0, words, NATIVE_COLS * 2u, (uint32_t)k, lli, NLLI) !=
            RK_DMA_OK) {
            st.dma_errors++;
            break;
        }
        dma_finish();
    }
    /* left in PIX32_HWS with the last pixels still in the FIFO: the next rectangle's window switch drains them; the
       flush's end restores PIX16 (D8) */
}

/* native rows r0..r1 (all 240 columns) to the panel */
static void send_rows(int r0, int r1)
{
    struct rk_dma_m2p p = {
        .dst = RK_VOP_BASE + VOP_MCU_DATA, .request = 14u, .width = RK_DMA_W32, .msize = 3u,
    };
    uint32_t words = (uint32_t)(r1 - r0 + 1) * NATIVE_COLS / 2u;
    panel_window_raw(0, r0, NATIVE_COLS - 1, r1);
    rk_vop_mode_drained(RK_VOP_PIX32_HWS);      /* (as in send_rect) */
    dma_arm();
    if (rk_dma_m2p_start(dma_ch, &p, fb + r0 * NATIVE_COLS, words, lli, NLLI) != RK_DMA_OK)
        st.dma_errors++;
    else
        dma_finish();
    /* left in PIX32_HWS with the last pixels still in the FIFO: the next rectangle's window switch drains them; the
       flush's end restores PIX16 (D8) */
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
        struct rect r[NRECT];
        int n = npend;
        for (int i = 0; i < n; i++) r[i] = pend[i];
        npend = 0;
        uint32_t seq = req_seq;
        port_crit_exit(c);
        if (n) {
            last = port_now();
            for (int i = 0; i < n; i++) {
                /* a short band: only its bytes; a tall one: whole native rows, one plain block chain */
                if ((r[i].y1 - r[i].y0 + 1) * 5 <= DISP_H * 4)
                    send_rect(r[i].x0, r[i].y0, r[i].x1, r[i].y1);
                else
                    send_rows(DISP_W - 1 - r[i].x1, DISP_W - 1 - r[i].x0);
                st.rows += (uint32_t)(r[i].x1 - r[i].x0 + 1);
                st.pixels += (uint32_t)(r[i].x1 - r[i].x0 + 1) * (uint32_t)(r[i].y1 - r[i].y0 + 1);
            }
            /* one drain per flush, not per rectangle: a finished flush leaves the FIFO empty and the VOP in PIX16, as
               before D8, for whatever follows disp_wait() (a clock change, the panel's sleep) */
            rk_vop_mode(RK_VOP_PIX16);
            uint32_t us = (uint32_t)((port_now() - last) / K_TICKS_PER_US);
            st.flushes++;
            st.last_us = us;
            if (us > st.max_us) st.max_us = us;
            if (m_us) *m_us = us;
        }
        done_seq = seq;
        if (m_done) *m_done = seq;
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
    ndrawn = 0;
    mark(0, DISP_W - 1);                        /* the first flush sends the whole (cleared) screen */
    static const struct k_task_def def = { "disp", disp_entry, 0, s_disp, 256, 0 };
    struct k_task_def d = def;
    d.prio = prio;
    k_task_create(&t_disp, &d);
    rk_dma_on_done(dma_ch, dma_done);
    disp_flush();
}

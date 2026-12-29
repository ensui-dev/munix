/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Display service (MUNIX specs architecture.md § 4.1, D-006; display_input.md § Bus timing, § Tearing): a full
 * frame buffer, drawn by the CPU, sent to the panel by DMAC1 (request 14) while the CPU does other work.
 *
 * The buffer is kept in the panel's **native** order (MADCTL 0x00, portrait: native row r = screen column 295 - r,
 * native column c = screen row c), so a flush writes whole native rows in the direction the panel scans: M4N measured
 * such writes, paced at the panel's 16.68 ms period, close to tear-free. A dirty range of screen columns is a
 * contiguous run of native rows, so any flush is one plain DMA block chain (no gather).
 *
 * Drawing (disp_fill / disp_text / disp_blit) only touches RAM and widens the dirty range; disp_flush() hands the
 * range to the display task, which sends it at most once per panel period and sleeps during the DMA (polled: the
 * service claims no interrupt line). One drawing task at a time; drawing while a flush runs may show a half-drawn
 * area for one frame.
 */
#ifndef MUNIX_DISP_H
#define MUNIX_DISP_H

#include <stdint.h>

#define DISP_W 296
#define DISP_H 240
#define DISP_FB_BYTES (DISP_W * DISP_H * 2)

struct disp_stats {
    uint32_t flushes, rows, pixels, dma_errors, dma_timeouts;   /* rows: screen columns sent; pixels: area sent */
    uint32_t last_us, max_us;                    /* duration of the last / longest flush (window + DMA) */
};

/* fb: DISP_FB_BYTES, 4-byte aligned, reachable by DMAC1; dma_ch: a free DMAC1 channel; the display task runs at
   prio. Call from a task after the panel is initialised (panel_init); takes the panel over (MADCTL 0x00). */
void disp_init(uint16_t *fb, unsigned dma_ch, uint8_t prio);
uint16_t *disp_fb(void);                         /* NULL while it is lent */
/* the screen is dark and its buffer goes to somebody else (munix/mem.h): after disp_wait(), with nobody drawing. Until
   disp_back() drawing and flushing do nothing; the panel keeps its picture. The buffer comes back black, and nothing is sent
   before somebody draws */
void disp_lend(void);
void disp_back(uint16_t *fb);

void disp_fill(int x0, int y0, int x1, int y1, uint16_t c);
/* 5x7 glyphs in 6x8 cells, scaled; returns the x after the last cell (whole characters only, as con_text) */
int disp_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);
/* w x h pixels in screen order (row by row) */
void disp_blit(int x, int y, int w, int h, const uint16_t *px);
void disp_pixel(int x, int y, uint16_t c);
/* after drawing into disp_fb() directly (e.g. a ui/core canvas over it): screen columns x0..x1 need a flush */
void disp_touch(int x0, int x1);
/* the same for a rectangle: only it is sent at the next flush (a short band goes by a gather DMA of just its pixels;
   up to four dirty rectangles are kept, merged when they touch) */
void disp_touch_rect(int x0, int y0, int x1, int y1);

/* send what was drawn since the last flush (asynchronous); disp_wait() returns when it is on the panel */
void disp_flush(void);
void disp_wait(void);
/* keep two more words equal to the flushes asked for and the flushes finished (an app's display page: equal = no
   flush running), and a third equal to the last flush's time (last_us); NULL stops it */
void disp_mirror(volatile uint32_t *req, volatile uint32_t *done, volatile uint32_t *last_us);
void disp_get_stats(struct disp_stats *s);

#endif

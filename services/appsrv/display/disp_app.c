/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The display for apps. See munix/appsrv_disp.h. */
#include <stdint.h>
#include "munix/appsrv_disp.h"
#include "munix/disp.h"

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m);

void dispapp_init(struct dispapp *d, struct appsrv *srv, uint32_t format, uint32_t board_id, uint32_t tables_id,
                  const void *tables)
{
    uint8_t *p = (uint8_t *)d;
    for (unsigned i = 0; i < sizeof *d; i++) p[i] = 0;
    d->srv = srv;
    d->format = format;
    d->board_id = board_id;
    d->page.size = (uint16_t)sizeof d->page;
    d->page.version = APP_DISPLAY_PAGE_VERSION;
    d->page.tables_id = tables ? tables_id : 0u;
    d->page.tables = tables;
    d->win_w = DISP_W;
    d->win_h = DISP_H;
    disp_mirror(&d->page.flush_queued, &d->page.flush_done, &d->page.flush_us);
    appsrv_add(srv, APP_CAP_DISPLAY, serve, d);
}

void dispapp_window(struct dispapp *d, int x, int y, int w, int h, struct k_task *may_lease)
{
    d->win_x = x; d->win_y = y; d->win_w = w; d->win_h = h;
    d->may_lease = may_lease;
    d->holder = 0;
}

void dispapp_revoke(struct dispapp *d)
{
    if (!d->holder) return;
    d->holder = 0;
    appsrv_signal(d->srv, APP_EV_LEASE);
}

void dispapp_hold(struct dispapp *d, int hold)
{
    if (hold) { d->held = 1; d->went_off = 1; return; }
    d->held = 0;                                 /* first: a release from here on is answered at once (serve) */
    if (!disp_fb()) { d->held_dirty = 0; d->fresh = 1; return; }
    if (d->held_dirty) {
        d->held_dirty = 0;
        disp_touch_rect(0, 0, DISP_W - 1, DISP_H - 1);
        disp_flush();
    }
}

void dispapp_again(struct dispapp *d)
{
    d->fresh = d->may_lease != 0;
    appsrv_signal(d->srv, APP_EV_LEASE);
}

int dispapp_drawn(const struct dispapp *d)
{
    return !d->fresh && d->page.flush_queued == d->page.flush_done;
}

static int16_t lo16(uint32_t v) { return (int16_t)(v & 0xFFFFu); }
static int16_t hi16(uint32_t v) { return (int16_t)(v >> 16); }

/* window rectangle -> screen rectangle, clipped; 0 if nothing is left */
static int clip(const struct dispapp *d, int x, int y, int w, int h, int *x0, int *y0, int *x1, int *y1)
{
    if (w <= 0 || h <= 0) return 0;
    int a = x < 0 ? 0 : x, b = y < 0 ? 0 : y;
    int c = x + w > d->win_w ? d->win_w : x + w, e = y + h > d->win_h ? d->win_h : y + h;
    if (a >= c || b >= e) return 0;
    *x0 = d->win_x + a; *y0 = d->win_y + b; *x1 = d->win_x + c - 1; *y1 = d->win_y + e - 1;
    return 1;
}

static int32_t window_call(struct dispapp *d, const struct appsrv_caller *c, k_msg_t *m)
{
    int x0, y0, x1, y1;
    switch (m->w[0]) {
    case APP_GFX_INFO:
        m->w[1] = (uint32_t)d->win_w;
        m->w[2] = (uint32_t)d->win_h;
        return APP_OK;
    case APP_GFX_FILL:
        if (clip(d, lo16(m->w[1]), hi16(m->w[1]), lo16(m->w[2]), hi16(m->w[2]), &x0, &y0, &x1, &y1))
            disp_fill(x0, y0, x1, y1, (uint16_t)m->w[3]);
        break;
    case APP_GFX_TEXT: {
        uint32_t len = m->w[4], scale = m->w[5];
        if (len > 64u || scale < 1u || scale > 4u) return SYS_EINVAL;
        if (!appsrv_range(c, m->w[3], len)) return SYS_EFAULT;
        int x = lo16(m->w[1]), y = hi16(m->w[1]), cw = APP_FONT_W * (int)scale, ch = APP_FONT_H * (int)scale;
        if (x < 0 || y < 0 || y + ch > d->win_h) return APP_OK;   /* whole rows only */
        char buf[65];
        const char *src = (const char *)(uintptr_t)m->w[3];
        uint32_t n = 0;
        for (; n < len && x + (int)(n + 1u) * cw <= d->win_w; n++)
            buf[n] = src[n] >= ' ' && src[n] <= '~' ? src[n] : '?';
        buf[n] = 0;
        if (n)
            (void)disp_text(d->win_x + x, d->win_y + y, buf, (uint16_t)m->w[2], (uint16_t)(m->w[2] >> 16), (int)scale);
        break;
    }
    case APP_GFX_BLIT: {
        int x = lo16(m->w[1]), y = hi16(m->w[1]), w = lo16(m->w[2]), h = hi16(m->w[2]);
        if (w <= 0 || h <= 0 || w > DISP_W || h > DISP_H || (m->w[3] & 1u)) return SYS_EINVAL;
        if (!appsrv_range(c, m->w[3], (uint32_t)w * (uint32_t)h * 2u)) return SYS_EFAULT;
        if (!clip(d, x, y, w, h, &x0, &y0, &x1, &y1)) return APP_OK;
        const uint16_t *px = (const uint16_t *)(uintptr_t)m->w[3];
        int sx = x0 - d->win_x - x, sy = y0 - d->win_y - y;
        for (int r = 0; r <= y1 - y0; r++)       /* the visible part of each row */
            disp_blit(x0, y0 + r, x1 - x0 + 1, 1, px + (uint32_t)(sy + r) * (uint32_t)w + (uint32_t)sx);
        break;
    }
    default:
        return SYS_EINVAL;
    }
    d->draws++;
    if (d->held) d->held_dirty = 1;
    else disp_flush();
    return APP_OK;
}

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct dispapp *d = ctx;
    if (!appsrv_is_front(c)) return SYS_ESTATE;
    switch (m->w[0]) {
    case APP_GFX_LEASE:
        if (c->task != d->may_lease || !disp_fb()) return SYS_ESTATE;
        d->holder = c->task;
        m->w[1] = (uint32_t)(uintptr_t)disp_fb();
        m->w[2] = d->format;
        m->w[3] = (uint32_t)DISP_W | (uint32_t)DISP_H << 16;
        m->w[4] = d->board_id;
        m->w[5] = (uint32_t)(uintptr_t)&d->page;
        return APP_OK;
    case APP_GFX_FLUSH: {
        if (c->task != d->holder) return SYS_ESTATE;
        uint32_t n = m->w[2];
        if (n > APP_FLUSH_RECTS) return SYS_EINVAL;
        if (d->held) { d->held_dirty = 1; d->flushes++; return APP_OK; }
        if (!n) {
            disp_touch_rect(0, 0, DISP_W - 1, DISP_H - 1);
        } else {
            if ((m->w[1] & 1u) || !appsrv_range(c, m->w[1], n * (uint32_t)sizeof(struct app_rect))) return SYS_EFAULT;
            const struct app_rect *r = (const struct app_rect *)(uintptr_t)m->w[1];
            for (uint32_t i = 0; i < n; i++) {
                int x0 = r[i].x0 < 0 ? 0 : r[i].x0, y0 = r[i].y0 < 0 ? 0 : r[i].y0;
                int x1 = r[i].x1 > DISP_W - 1 ? DISP_W - 1 : r[i].x1, y1 = r[i].y1 > DISP_H - 1 ? DISP_H - 1 : r[i].y1;
                if (x0 <= x1 && y0 <= y1) disp_touch_rect(x0, y0, x1, y1);
            }
        }
        d->flushes++;
        disp_flush();
        d->fresh = d->went_off = 0;              /* it draws: it knows that the screen is on */
        return APP_OK;
    }
    case APP_GFX_SYNC:
        if (c->task != d->holder) return SYS_ESTATE;
        disp_wait();
        return APP_OK;
    case APP_GFX_RELEASE:
        if (c->task != d->holder) return APP_OK;
        d->holder = 0;
        if (!d->went_off || !d->spare) return APP_OK;
        disp_wait();                             /* (the base may switch the screen on meanwhile) */
        if (d->held) d->spare();
        else dispapp_again(d);                   /* on again already: it was only late */
        return APP_OK;
    default:
        return window_call(d, c, m);
    }
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The font service for apps. See munix/appsrv_font.h. */
#include <stddef.h>
#include <stdint.h>
#include "munix/appsrv_font.h"
#include "munix/port.h"

/* the app's header is the reader's, byte for byte (ff_glyph writes straight into the app's buffer) */
_Static_assert(sizeof(struct fnt_glyph) == sizeof(struct ff_glyph_hdr) &&
               offsetof(struct fnt_glyph, adv) == offsetof(struct ff_glyph_hdr, adv) &&
               offsetof(struct fnt_glyph, flags) == offsetof(struct ff_glyph_hdr, flags) &&
               offsetof(struct fnt_glyph, len) == offsetof(struct ff_glyph_hdr, len) &&
               offsetof(struct fnt_glyph, mask_bits) == offsetof(struct ff_glyph_hdr, mask_bits) &&
               FNT_MISSING == FF_MISSING && (int)FNT_SMOOTH == (int)FF_SMOOTH && (int)FNT_PIXEL == (int)FF_PIXEL,
               "fnt_glyph is ff_glyph_hdr");

_Static_assert(FNT_COMPLETE == FF_COMPLETE && FNT_LETTERS == FF_LETTERS, "the strike flags are the reader's");

/* strike s: with FNT_ALL, of the whole list (the image's file first, then the volume's), else of the volume's file
   alone (an app that does not ask for the image's complete strikes sees what it always saw); its file and its index
   there; NULL past the last */
static struct fontfile *strike_of(const struct fontapp *a, uint32_t s, unsigned *local)
{
    struct fontfile *img = s & FNT_ALL ? a->img : 0, *ff = a->ff;
    uint32_t ni = img ? img->nstrikes : 0u;
    s &= ~FNT_ALL;
    if (s < ni) { *local = (unsigned)s; return img; }
    if (ff && s - ni < ff->nstrikes) { *local = (unsigned)(s - ni); return ff; }
    return 0;
}

static int32_t serve_one(struct fontapp *a, const struct appsrv_caller *c, k_msg_t *m)
{
    int any = a->ff || (a->img && (m->w[1] & FNT_ALL));
    unsigned ls = 0;
    switch (m->w[0]) {
    case FNT_INFO: {
        struct fontfile *f = strike_of(a, m->w[1], &ls);
        m->w[4] = a->gen;
        if (!f) {
            m->w[1] = m->w[2] = m->w[3] = 0;
            return any ? APP_OK : SYS_ESTATE;
        }
        const struct ff_strike *st = &f->strike[ls];
        m->w[1] = 1;
        m->w[2] = st->size | (uint32_t)st->bpp << 8 | (uint32_t)st->style << 16 | (uint32_t)st->weight << 24;
        m->w[3] = st->ascent | (uint32_t)st->descent << 8 | (uint32_t)st->line_h << 16 | (uint32_t)st->flags << 24;
        return APP_OK;
    }
    case FNT_GLYPHS: {
        uint32_t n = m->w[3], size = m->w[5];
        if (!any) return SYS_ESTATE;
        struct fontfile *ff = strike_of(a, m->w[1], &ls);
        if (!ff || !n || n > FNT_MAX) return SYS_EINVAL;
        if ((m->w[2] & 3u) || (m->w[4] & 3u) || !appsrv_range(c, m->w[2], n * 4u) || !appsrv_range(c, m->w[4], size))
            return SYS_EFAULT;
        uint32_t cps[FNT_MAX];                   /* copied first: the app may change them meanwhile */
        const uint32_t *in = (const uint32_t *)(uintptr_t)m->w[2];
        for (uint32_t i = 0; i < n; i++) cps[i] = in[i];
        uint8_t *out = (uint8_t *)(uintptr_t)m->w[4];
        uint32_t used = 0, done = 0;
        for (; done < n; done++) {
            int r = ff_glyph(ff, ls, cps[done], out + used, size - used);
            if (r < 0) {                         /* a read error: what is there, else the file is unusable */
                if (!done) return SYS_ESTATE;
                break;
            }
            if (r == 0) break;                   /* out is full */
            used += (uint32_t)r;
        }
        m->w[1] = used;
        m->w[2] = done;
        return APP_OK;
    }
    default:
        return SYS_EINVAL;
    }
}

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct fontapp *a = ctx;
    a->busy = 1;
    __asm volatile("" ::: "memory");
    if (a->rescan && a->find) {                  /* in this task, before the request: the volume is safe to read */
        a->rescan = 0;
        a->find(a->find_ctx);
    }
    int32_t r = serve_one(a, c, m);
    __asm volatile("" ::: "memory");
    a->busy = 0;
    return r;
}

void fontapp_init(struct fontapp *a, struct appsrv *srv)
{
    a->srv = srv;
    a->img = 0;
    a->ff = 0;
    a->gen = 1;
    a->busy = 0;
    a->rescan = 0;
    a->find = 0;
    a->find_ctx = 0;
    appsrv_add(srv, APP_CAP_FONT, serve, a);
}

void fontapp_set_image(struct fontapp *a, struct fontfile *img)
{
    uint32_t k = port_crit_enter();
    a->img = img;
    a->gen++;
    port_crit_exit(k);
}

void fontapp_set(struct fontapp *a, struct fontfile *ff)
{
    uint32_t k = port_crit_enter();
    a->ff = ff;
    a->gen++;
    port_crit_exit(k);
}

int fontapp_busy(const struct fontapp *a) { return a->busy; }

void fontapp_finder(struct fontapp *a, void (*find)(void *ctx), void *ctx)
{
    a->find_ctx = ctx;
    a->find = find;
}

void fontapp_rescan(struct fontapp *a) { a->rescan = 1; }

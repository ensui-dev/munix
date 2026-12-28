/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Favourites for apps. See munix/appsrv_favs.h. */
#include <stdint.h>
#include "munix/appsrv_favs.h"
#include "munix/libid.h"
#include "munix/svc_browser.h"
#include "munix/port.h"

_Static_assert(BRS_FAVS_MAX + 1u <= 32u, "the rows and the playing song in one lookup");

int favapp_take(struct favapp *fa)
{
    uint32_t k = port_crit_enter();
    int got = !fa->taken;
    fa->taken = 1;
    port_crit_exit(k);
    return got;
}
void favapp_give(struct favapp *fa)
{
    uint32_t k = port_crit_enter();
    fa->taken = 0;
    port_crit_exit(k);
}

/* row i of the open folder: 1 a song, 0 a folder, -1 none or unreadable */
static int row(struct brapp *b, uint32_t i, struct fav_rec *r)
{
    struct browser *br = &b->br;
    const struct pg_slot *it = i < (uint32_t)br->n ? br_at(br, (int)i) : 0;
    struct fs_vol *v = b->vol[b->cur ? 1 : 0];
    if (!it || !v) return -1;
    if (it->key.dir) return 0;
    uint64_t id = LIB_ROOT_ID;
    for (int d = 1; d <= br->depth; d++) id = lib_folder_id(id, br->stack[d].hash);
    *r = (struct fav_rec){ .id = lib_song_id(id, it->key.hash), .name = it->key.hash, .size = it->size, .vol = v->serial };
    return 1;
}

static uint32_t *sector(struct brapp *b)         /* the picture's buffer, on this task */
{
    b->pic_sect_lba = 0;
    return (uint32_t *)(void *)b->pic_sect;
}

static void note(struct favapp *fa, uint16_t c_track, int is)
{
    uint32_t k = port_crit_enter();
    fa->known_track = c_track;
    fa->is = is != 0;
    fa->known = 1;
    port_crit_exit(k);
}

uint32_t favapp_set(struct favapp *fa, const struct fav_rec *song, unsigned what, uint32_t *is, uint32_t *buf)
{
    uint32_t why = BRS_FAV_OK;
    *is = 0;
    if (what != BRS_FAV_ASK) {
        uint32_t was = fa->st.order;
        int e = fav_set(&fa->st, song, what == BRS_FAV_ADD, buf);
        why = e == FAV_EFULL ? BRS_FAV_FULL : e == FAV_EBUSY ? BRS_FAV_BUSY : e ? BRS_FAV_UNREAD : BRS_FAV_OK;
        if (fa->st.order != was) {               /* (not when it was so already) */
            uint32_t k = port_crit_enter();
            fa->changes++;
            fa->known = 0;                       /* (it may be the playing song: asked again) */
            port_crit_exit(k);
        }
    }
    if (fav_find(&fa->st, song, 1, is, buf)) return BRS_FAV_UNREAD;
    *is &= 1u;
    if (!why && fav_unkept(&fa->st) && (fa->never || fa->st.rdonly)) why = BRS_FAV_UNKEPT;
    return why;
}

static int32_t one(struct favapp *fa, const struct appsrv_caller *c, k_msg_t *m)
{
    struct brapp *b = fa->b;
    struct favapp_song s;
    uint32_t what = m->w[3], is, why;
    int of_row = m->w[1] == 1u;
    if (m->w[1] > 1u || what > BRS_FAV_REMOVE) return SYS_EINVAL;
    if (what != BRS_FAV_ASK && !fa->ops->may_change(fa->ops->ctx, c->task)) return SYS_ENOSYS;
    if (of_row) {
        if (c->task != b->owner) return SYS_ESTATE;
        int k = row(b, m->w[2], &s.rec);
        if (k < 0) return SYS_ESTATE;
        if (!k) {                                /* a folder is never one */
            if (what == BRS_FAV_ADD) return SYS_EINVAL;
            m->w[1] = m->w[2] = 0;
            return APP_OK;
        }
        if (s.rec.name != m->w[4]) return SYS_ESTATE;
    } else if (!fa->ops->playing(fa->ops->ctx, &s) || s.c_track != (uint16_t)m->w[4]) return SYS_ESTATE;

    why = favapp_set(fa, &s.rec, what, &is, sector(b));
    if (why != BRS_FAV_UNREAD && !of_row) note(fa, s.c_track, (int)is);
    m->w[1] = is;
    m->w[2] = why;
    return APP_OK;
}

static int32_t rows(struct favapp *fa, const struct appsrv_caller *c, k_msg_t *m)
{
    struct brapp *b = fa->b;
    struct fav_rec r[BRS_FAVS_MAX + 1u];
    uint8_t at[BRS_FAVS_MAX];
    struct favapp_song s;
    uint32_t n = m->w[2], k = 0, i, is = 0, bits = 0;
    if (n > BRS_FAVS_MAX) return SYS_EINVAL;
    if (c->task != b->owner) return SYS_ESTATE;
    for (i = 0; i < n; i++) {
        int t = row(b, m->w[1] + i, &r[k]);
        if (t < 0) break;
        if (t) at[k++] = (uint8_t)i;
    }
    uint32_t songs = k;
    int too = fa->ops->playing(fa->ops->ctx, &s) && !(fa->known && fa->known_track == s.c_track);
    if (too) r[k++] = s.rec;                     /* the playing song shares the pass */
    int e = k ? fav_find(&fa->st, r, k, &is, sector(b)) : FAV_OK;
    if (!e) {
        for (uint32_t j = 0; j < songs; j++) bits |= (is >> j & 1u) << at[j];
        if (too) note(fa, s.c_track, (int)(is >> songs & 1u));
    }
    m->w[1] = bits;
    m->w[2] = i;
    m->w[3] = e ? BRS_FAV_UNREAD : BRS_FAV_OK;
    return APP_OK;
}

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct favapp *fa = ctx;
    while (!favapp_take(fa)) fa->ops->nap(fa->ops->ctx);
    int32_t r = m->w[0] == BRS_FAV ? one(fa, c, m) : rows(fa, c, m);
    favapp_give(fa);
    return r;
}

void favapp_init(struct favapp *fa, struct brapp *b, const struct area *a, const struct favapp_ops *ops)
{
    __builtin_memset(fa, 0, sizeof *fa);
    fa->b = b;
    fa->ops = ops;
    fav_open(&fa->st, a);
    b->favs_ctx = fa;
    b->favs = serve;
}

int favapp_work(struct favapp *fa)
{
    if (!favapp_take(fa)) return FAV_MORE;
    int r = fav_work(&fa->st);
    fa->never = r == FAV_NEVER;
    favapp_give(fa);
    return r;
}

int favapp_flush(struct favapp *fa)
{
    if (!favapp_take(fa)) return 0;
    int r = fav_flush(&fa->st);
    favapp_give(fa);
    return r;
}

uint8_t favapp_state(const struct favapp *fa, uint16_t c_track, uint8_t *changes)
{
    uint32_t k = port_crit_enter();
    uint32_t f = !fa->known || fa->known_track != c_track ? FAVAPP_UNKNOWN : fa->is ? FAVAPP_YES : 0u;
    *changes = fa->changes;
    port_crit_exit(k);
    if (fav_unkept(&fa->st)) f |= fa->never || fa->st.rdonly ? FAVAPP_NEVER : FAVAPP_WAITS;
    return (uint8_t)f;
}

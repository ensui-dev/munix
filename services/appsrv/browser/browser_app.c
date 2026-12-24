/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The folder browser for apps. See munix/appsrv_browser.h. */
#include <stdint.h>
#include "munix/appsrv_browser.h"
#include "munix/svc_browser.h"
#include "munix/port.h"

_Static_assert(BRS_MAX == BR_MAX && BRS_NAMEC == BR_NAMEC, "the app view matches the browser");

static void counts(const struct browser *br, k_msg_t *m, int at)
{
    m->w[at] = (uint32_t)br->n;
    m->w[at + 1] = (uint32_t)br->folders;
}

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct brapp *b = ctx;
    struct browser *br = &b->br;
    if (m->w[0] == BRS_ROOT) {
        uint32_t v = m->w[1];
        if (v > 1u || !b->vol[v]) return SYS_EINVAL;
        b->owner = c->task;
        if (br_open_root(br, b->vol[v])) return SYS_ESTATE;
        counts(br, m, 1);
        return APP_OK;
    }
    if (c->task != b->owner) return SYS_ESTATE;   /* no session: BRS_ROOT first */
    switch (m->w[0]) {
    case BRS_ENTER: {
        int r = br_enter(br, (int)m->w[1]);
        if (r < 0) return SYS_EINVAL;
        m->w[1] = (uint32_t)r;
        counts(br, m, 2);
        return APP_OK;
    }
    case BRS_UP:
        m->w[1] = (uint32_t)br_up(br);
        counts(br, m, 2);
        return APP_OK;
    case BRS_READ: {
        uint32_t first = m->w[1], n = m->w[2], size = m->w[4];
        if ((m->w[3] & 3u) || !appsrv_range(c, m->w[3], size)) return SYS_EFAULT;
        if (n > size / (uint32_t)sizeof(struct brs_item)) n = size / (uint32_t)sizeof(struct brs_item);
        if (first > (uint32_t)br->n) first = (uint32_t)br->n;
        if (n > (uint32_t)br->n - first) n = (uint32_t)br->n - first;
        struct brs_item *out = (struct brs_item *)(uintptr_t)m->w[3];
        for (uint32_t i = 0; i < n; i++) {
            const struct br_item *it = &br->item[first + i];
            struct brs_item o = { { 0 }, it->hash, it->size, it->dir ? BRS_FOLDER : BRS_FILE, { 0, 0, 0 } };
            for (int k = 0; k < BR_NAMEC && it->name[k]; k++) o.name[k] = it->name[k];
            out[i] = o;
        }
        m->w[1] = n;
        return APP_OK;
    }
    case BRS_INFO: {
        if (m->w[1]) {
            if (!appsrv_range(c, m->w[1], BRS_NAMEC)) return SYS_EFAULT;
            char *t = (char *)(uintptr_t)m->w[1];
            const char *s = br_title(br);
            int k = 0;
            for (; s[k] && k < BRS_NAMEC - 1; k++) t[k] = s[k];
            t[k] = 0;
        }
        m->w[1] = (uint32_t)br->depth;
        counts(br, m, 2);
        m->w[4] = br->skipped;
        m->w[5] = (uint32_t)br->err;
        return APP_OK;
    }
    default:
        return SYS_EINVAL;
    }
}

void brapp_init(struct brapp *b, struct appsrv *srv, struct fs_vol *microsd, struct fs_vol *internal)
{
    b->srv = srv;
    b->owner = 0;
    b->br.n = 0;
    b->br.depth = 0;
    b->vol[0] = microsd;
    b->vol[1] = internal;
    appsrv_add(srv, APP_CAP_MUSIC, serve, b);
}

void brapp_reset(struct brapp *b) { b->owner = 0; }

int brapp_folder(struct brapp *b, const struct k_task *t, struct fs_entry *dir)
{
    if (!t || t != b->owner) return 0;
    uint32_t k = port_crit_enter();              /* the browser's task changes the level while entering */
    br_dir_entry(&b->br, dir);
    port_crit_exit(k);
    return 1;
}

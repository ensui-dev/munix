/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Apps from files for apps, and the change-over. See munix/appsrv_apps.h. */
#include "munix/appsrv_apps.h"
#include "munix/appfiles.h"

static int32_t list(struct appsapp *a, const struct appsrv_caller *c, k_msg_t *m)
{
    struct brapp *b = a->b;
    uint32_t max = m->w[2], gen = b->vol_gen, unread = 0;
    if (!max || max > APPS_MAX) return SYS_EINVAL;
    if ((m->w[1] & 3u) || !appsrv_range(c, m->w[1], max * (uint32_t)sizeof(struct app_item))) return SYS_EFAULT;
    struct appfiles l = { .f = (struct app_item *)(uintptr_t)m->w[1], .max = (uint16_t)max, .arena = a->run->conf->arena_size,
                          .allow = a->allow, .abi = SYS_ABI_VERSION, .dir = &b->br.dir, .ent = &b->br.ent, .sect = b->pic_sect };
    b->pic_sect_lba = 0;                         /* a picture's sector is gone: it is read again */
    for (unsigned v = 0; v < 2u; v++)
        if (b->vol[v] && appfiles_scan(&l, b->vol[v], v)) unread |= 1u << v;
    if (gen != b->vol_gen) return SYS_ESTATE;
    m->w[1] = l.n;
    m->w[2] = l.more;
    m->w[3] = unread;
    return APP_OK;
}

static int32_t open_one(struct appsapp *a, const struct appsrv_caller *c, k_msg_t *m)
{
    if ((m->w[1] & 3u) || !appsrv_range(c, m->w[1], sizeof(struct app_item))) return SYS_EFAULT;
    struct app_item it = *(const struct app_item *)(uintptr_t)m->w[1];
    if (c->task != &a->run->task || a->file || a->want) return SYS_ESTATE;
    if (it.why != APP_WHY_OK || it.vol > 1u || (it.perms & ~a->allow)) return SYS_EINVAL;
    const struct fs_vol *v = a->b->vol[it.vol];
    if (!v || v->gen != it.gen || v->changes != it.changes) return SYS_ESTATE;
    it.name[MAPP_NAME_LEN] = 0;
    a->item = it;
    a->t_open = a->ms();
    __asm volatile("" ::: "memory");
    a->want = 1;                                 /* the base sees it when the app has ended */
    return APP_OK;
}

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct appsapp *a = ctx;
    switch (m->w[0]) {
    case APPS_LIST: return list(a, c, m);
    case APPS_OPEN: return open_one(a, c, m);
    case APPS_LAST:
        if ((m->w[1] & 3u) || !appsrv_range(c, m->w[1], sizeof(struct app_item))) return SYS_EFAULT;
        *(struct app_item *)(uintptr_t)m->w[1] = a->item;
        m->w[1] = a->end;
        m->w[2] = (uint32_t)a->code;
        a->end = APPS_END_NONE;
        return APP_OK;
    default: return a->next ? a->next(a->next_ctx, c, m) : SYS_EINVAL;
    }
}

void appsapp_init(struct appsapp *a, struct brapp *b, struct apprun *run, uint32_t allow, uint32_t (*ms)(void))
{
    *a = (struct appsapp){ .b = b, .run = run, .allow = allow, .ms = ms, .next = b->more, .next_ctx = b->more_ctx };
    brapp_more(b, serve, a);
}

int appsapp_ended(struct appsapp *a, uint32_t t)
{
    if (!a->file && !a->want) return apprun_ended(a->run, t) == APPRUN_AGAIN ? APPS_NEXT_AGAIN : APPS_NEXT_STOP;
    apprun_closed(a->run);
    if (!a->file) return APPS_NEXT_FILE;
    uint8_t d = a->run->task.death;
    a->file = 0;
    a->code = d == K_DEATH_EXIT ? a->run->task.exit_code : 0;
    a->end = d == K_DEATH_EXIT ? APPS_END_LEFT : d == K_DEATH_KILLED ? APPS_END_CLOSED : APPS_END_CRASHED;
    return APPS_NEXT_HOME;
}

static int32_t load(void *ctx, void *dst, uint32_t max)
{
    struct appsapp *a = ctx;
    struct fs_vol *v = a->b->vol[a->item.vol];
    return v ? appfiles_load(v, &a->item, dst, max) : FS_ESTALE;
}

int appsapp_start(struct appsapp *a)
{
    const struct apprun_src s = { load, a, a->allow };
    a->want = 0;
    a->file = 1;                                 /* (before it runs: conf.started may look) */
    if (apprun_start_from(a->run, &s) == 0) return 0;
    a->file = 0;
    a->code = 0;
    a->end = APPS_END_NOT_STARTED;
    return -1;
}

void appsapp_tick(struct appsapp *a, uint32_t t)
{
    if (a->want && t - a->t_open >= APPS_LEAVE_MS) (void)apprun_kill(a->run);
}

int appsapp_leave(struct appsapp *a)
{
    if (!a->file) return 0;
    (void)apprun_kill(a->run);
    return 1;
}

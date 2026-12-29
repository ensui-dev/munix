/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Memory for the running app. See munix/appmem.h. */
#include "munix/appmem.h"
#include "munix/app.h"
#include "munix/ksys.h"

static struct appmem *am;

static int mine(const struct k_task *t) { return am && am->task == t; }

/* what is still wanted: nothing once there is a piece that large */
static uint32_t still_wanted(uint32_t largest)
{
    if (am->wanted && largest >= am->wanted) am->wanted = 0;
    return am->wanted;
}

static int get(struct k_task *t, uint32_t bytes, uint32_t flags, uintptr_t *piece)
{
    if (!mine(t)) return K_ENOSYS;
    if (!bytes || (flags & ~(SYS_MEM_ASK | SYS_MEM_BRIEF))) return K_EINVAL;
    void *p = mem_get(&am->pool, APPMEM_APP, bytes, flags & SYS_MEM_BRIEF ? MEM_SPARE : MEM_NEEDED);
    if (!p) {
        if (flags & SYS_MEM_ASK) mem_ask(&am->pool, APPMEM_APP);
        return K_ENOMEM;
    }
    *piece = (uintptr_t)p;
    return K_OK;
}

static int put(struct k_task *t, uintptr_t piece, uint32_t bytes)
{
    if (!mine(t)) return K_ENOSYS;
    return mem_put(&am->pool, APPMEM_APP, (void *)piece, bytes) ? K_EINVAL : K_OK;
}

static void info(struct k_task *t, struct sys_mem_info *i)
{
    *i = (struct sys_mem_info){ 0 };
    if (!mine(t)) return;
    mem_info(&am->pool, &i->free, &i->largest);
    for (uint32_t s = 0; s < am->pool.steps; s++) i->held += am->pool.own[s] == APPMEM_APP ? MEM_STEP : 0;
    i->wanted = still_wanted(i->largest);
}

static int owns(const struct k_task *t, uintptr_t p, uint32_t n)
{
    return mine(t) && mem_owns(&am->pool, APPMEM_APP, p, n);
}

static void ask_app(void *ctx) { (void)ctx; if (am->task) k_signal(am->task, APP_EV_MEMORY); }

void appmem_start(struct appmem *m, const struct app_image *img, struct k_task *t, uint8_t *own, uint32_t own_bytes)
{
    static const struct k_mem_ops ops = { get, put, info, owns };
    uint32_t n = img->pool_size <= own_bytes * MEM_STEP ? img->pool_size : own_bytes * MEM_STEP;
    m->task = 0;
    m->wanted = 0;
    am = m;
    mem_pool_init(&m->pool, img->pool_base, n, own);
    (void)mem_holder(&m->pool, APPMEM_APP, &(struct mem_holder){ ask_app, 0, 0 });
    k_sys_mem = &ops;
    if (n) m->task = t;
}

void appmem_end(struct appmem *m)
{
    m->task = 0;
    mem_drop(&m->pool, APPMEM_APP);
}

void appmem_want(struct appmem *m, uint32_t bytes)
{
    uint32_t f, largest;
    mem_info(&m->pool, &f, &largest);
    m->wanted = largest >= bytes ? 0 : bytes;
    if (m->wanted) ask_app(0);
}

int appmem_clear(const struct appmem *m)
{
    uint32_t f, l;
    mem_info(&m->pool, &f, &l);
    return f == m->pool.steps * MEM_STEP;
}

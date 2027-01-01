/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Memory for the running app. See munix/appmem.h. */
#include "munix/appmem.h"
#include "munix/app.h"
#include "munix/ksys.h"
#include "munix/port.h"

static struct appmem *am;

static int mine(const struct k_task *t) { return am && am->task == t; }

int k_mem_get(struct k_task *t, uint32_t bytes, uint32_t flags, uintptr_t *piece)
{
    if (!mine(t)) return K_ENOSYS;
    if (!bytes || (flags & ~(SYS_MEM_ASK | SYS_MEM_BRIEF))) return K_EINVAL;
    void *p = mem_get(&am->pool, APPMEM_APP, bytes, flags & SYS_MEM_BRIEF ? MEM_SPARE : MEM_NEEDED);
    if (!p) {
        if (flags & SYS_MEM_ASK) mem_ask(&am->pool, APPMEM_APP, bytes);
        return K_ENOMEM;
    }
    *piece = (uintptr_t)p;
    return K_OK;
}

int k_mem_put(struct k_task *t, uintptr_t piece, uint32_t bytes)
{
    if (!mine(t)) return K_ENOSYS;
    return mem_put(&am->pool, APPMEM_APP, (void *)piece, bytes) ? K_EINVAL : K_OK;
}

int k_mem_info(struct k_task *t, struct sys_mem_info *i)
{
    if (!am) return K_ENOSYS;
    *i = (struct sys_mem_info){ 0 };
    if (!mine(t)) return K_OK;
    uint32_t w = am->wanted;                     /* before the look: a wish made after it isn't answered by it */
    mem_info(&am->pool, &i->free, &i->largest);
    for (uint32_t s = 0; s < am->pool.steps; s++) i->held += am->pool.own[s] == APPMEM_APP ? MEM_STEP : 0;
    uint32_t k = port_crit_enter();
    if (w && am->wanted == w && i->largest >= w) am->wanted = 0;     /* nothing, once there is a piece that large */
    i->wanted = am->wanted;
    port_crit_exit(k);
    return K_OK;
}

int k_mem_owns(const struct k_task *t, uintptr_t p, uint32_t n)
{
    return mine(t) && mem_owns(&am->pool, APPMEM_APP, p, n);
}

void appmem_ask_app(void *ctx, uint32_t bytes) { (void)ctx; (void)bytes; if (am->task) k_signal(am->task, APP_EV_MEMORY); }

void appmem_start(struct appmem *m, const struct app_image *img, struct k_task *t, uint8_t *own, uint32_t own_bytes,
                  const struct mem_holder *base)
{
    static const struct mem_holder who[] = { [APPMEM_APP] = APPMEM_HOLDER_APP };
    uint32_t n = img->pool_size <= own_bytes * MEM_STEP ? img->pool_size : own_bytes * MEM_STEP;
    m->task = 0;
    m->wanted = 0;
    am = m;
    mem_pool_init(&m->pool, img->pool_base, n, own, base ? base : who, APPMEM_BASE + (base != 0));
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
    uint32_t w = largest >= bytes ? 0 : bytes;
    m->wanted = w;
    if (w) appmem_ask_app(0, bytes);
}

int appmem_clear(const struct appmem *m)
{
    uint32_t f, l;
    mem_info(&m->pool, &f, &l);
    return f == m->pool.steps * MEM_STEP;
}

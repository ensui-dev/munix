/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Services loaded on demand: munix/svcmod.h */
#include "munix/svcmod.h"
#include "munix/app_loader.h"
#include "munix/mapp.h"
#include "munix/ksys.h"

int svcmod_start(struct svcmod *m, const struct svcmod_def *d, const struct res_store *st, void *sect)
{
    struct svcmod_slot *s = d->slot;
    struct res_blob b;
    struct app_image img;
    if (m->running || s->user)
        return SVCMOD_EBUSY;
    if (((uintptr_t)s->base & 7u) || (s->guard & 7u) || s->guard > 256u || s->size <= 2u * s->guard ||
        d->prio >= k_self()->base_prio)
        return SVCMOD_EPARAM;
    int e = res_find(st, d->res, &b, sect);
    if (e)
        return e == RES_ENOENT ? SVCMOD_ENOENT : SVCMOD_EIO;
    uint8_t *at = s->base + s->guard;
    uint32_t room = s->size - 2u * s->guard;
    int32_t len = res_load(st, &b, at, room);
    if (len < 0)
        return len == RES_ESIZE ? SVCMOD_ENOMEM : SVCMOD_EIO;
    if (res_verify(&b, at))
        return SVCMOD_EIO;
    /* the CRC-32 is enough here: the bytes come from the slot the kernel itself was started from */
    e = app_place_ex(at, room, (uint32_t)len, SYS_ABI_VERSION, &img, APP_PLACE_SERVICE | APP_PLACE_TRUSTED);
    if (e)
        return e == APP_LOAD_ENOMEM ? SVCMOD_ENOMEM : SVCMOD_EREFUSED;
    img.start->perms = 0;
    struct k_task_def td = { .name = img.h.name, .entry = (void (*)(void *))img.entry, .arg = img.start,
                             .stack = img.stack, .stack_words = img.stack_words, .prio = d->prio };
    struct k_user_def u = { .region_base = img.region_base, .region_size = img.region_size, .owner = d->owner,
                            .owner_bits = d->owner_bits, .guard = s->guard };
    if (!k_task_create_user(&m->task, &td, &u))
        return SVCMOD_ENOMEM;
    (void)k_cap_grant(&m->task, 0, d->host);
    m->def = d;
    m->running = 1;
    m->stopping = m->killed = 0;
    m->end = K_DEATH_NONE;
    s->user = m;
    return SVCMOD_OK;
}

void svcmod_stop(struct svcmod *m, uint32_t now_ms, uint32_t limit_ms)
{
    if (!m->running || m->stopping)
        return;
    m->stopping = 1;
    m->stop_at = now_ms;
    m->stop_ms = limit_ms;
    k_signal(&m->task, MAPP_SVC_EV_STOP);
}

int svcmod_tick(struct svcmod *m, uint32_t now_ms)
{
    if (!m->running)
        return SVCMOD_OFF;
    if (m->task.state != K_EXITED) {
        if (!m->stopping)
            return SVCMOD_RUNS;
        if (now_ms - m->stop_at < m->stop_ms)
            return SVCMOD_STOPS;
        m->killed = k_task_kill(&m->task) == K_OK;   /* (it may have ended by itself since the look) */
    }
    m->end = m->task.death;
    m->running = m->stopping = 0;
    m->def->slot->user = 0;
    return SVCMOD_ENDED;
}

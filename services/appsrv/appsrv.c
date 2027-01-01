/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The app server. See munix/appsrv.h. */
#include <stdint.h>
#include "munix/appsrv.h"
#include "munix/ksys.h"
#include "munix/app.h"
#include "munix/mapp.h"
#include "munix/svc_library.h"

void appsrv_init(struct appsrv *s)
{
    uint8_t *p = (uint8_t *)s;
    for (unsigned i = 0; i < sizeof *s; i++) p[i] = 0;
    k_ep_init(&s->ep);
}

void appsrv_add(struct appsrv *s, unsigned cap, appsrv_fn fn, void *ctx)
{
    if (cap >= SYS_CAPS) return;
    s->fn[cap] = fn;
    s->ctx[cap] = ctx;
    s->perm[cap] = 1u << cap;
}

uint32_t appsrv_grant(struct appsrv *s, struct k_task *app, uint32_t perms)
{
    uint32_t got = 0;
    /* by what the app may use, not by what this server serves: another one may serve the slot */
    s->events = APP_EV_INPUT | APP_EV_LEASE | APP_EV_MEMORY | (perms & MAPP_P_PLAYER ? APP_EV_PLAYER : 0) |
                (perms & MAPP_P_SYSTEM ? APP_EV_SYSTEM : 0) | (perms & MAPP_P_MUSIC ? APP_EV_LIBRARY : 0);
    for (unsigned cap = 0; cap < SYS_CAPS; cap++)
        if (s->fn[cap] && (perms & s->perm[cap]) &&
            k_cap_grant_badge(app, cap, &s->ep, (uint8_t)(cap + 1u)) == K_OK)
            got |= s->perm[cap];
    return got;
}

void appsrv_set_front(struct appsrv *s, struct k_task *t) { s->front = t; }

void appsrv_signal(const struct appsrv *s, uint32_t bits)
{
    bits &= s->events;
    if (s->front && bits) k_signal(s->front, bits);
}

int appsrv_range(const struct appsrv_caller *c, uintptr_t p, uint32_t n)
{
    return !(c->task->flags & K_TASK_USER) || k_user_range(c->task, p, n);
}

int appsrv_is_front(const struct appsrv_caller *c)
{
    return !(c->task->flags & K_TASK_USER) || c->task == c->srv->front;
}

int32_t appsrv_dispatch(struct appsrv *s, const struct appsrv_caller *c, k_msg_t *m)
{
    s->calls++;
    uint32_t badge = SYS_REQ_BADGE(m->w[0]);
    m->w[0] &= SYS_REQ_MASK;
    int32_t r;
    if (!badge || badge > SYS_CAPS || !s->fn[badge - 1u])
        r = SYS_ENOSYS;                          /* a slot this server does not serve */
    else
        r = s->fn[badge - 1u](s->ctx[badge - 1u], c, m);
    if (r != APP_OK) s->refused++;
    return r;
}

void appsrv_task(void *arg)
{
    struct appsrv *s = arg;
    for (;;) {
        k_msg_t m;
        uint32_t tok;
        if (k_recv(&s->ep, &m, &tok) != K_OK)
            continue;
        s->busy = 1;                             /* before the look at who asks: once an app is gone and this is 0, nothing
                                                    is written to its memory any more (apprun_conf.served) */
        __asm volatile("" ::: "memory");
        struct appsrv_caller c = { s, k_caller(tok), tok };
        int32_t r = c.task ? appsrv_dispatch(s, &c, &m) : SYS_ESTATE;
        __asm volatile("" ::: "memory");
        s->busy = 0;
        m.w[0] = (uint32_t)r;
        (void)k_reply(tok, &m);
    }
}

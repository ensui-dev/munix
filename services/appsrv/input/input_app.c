/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Keys and the wheel for the front app. See munix/appsrv_input.h. */
#include <stdint.h>
#include "munix/appsrv_input.h"
#include "munix/app.h"
#include "munix/port.h"

static int32_t serve(void *ctx, const struct appsrv_caller *c, k_msg_t *m)
{
    struct inapp *a = ctx;
    if (!appsrv_is_front(c)) return SYS_ESTATE;
    if (m->w[0] == APP_IN_WHEEL && m->w[1] <= 1u) {
        a->wheel = (uint8_t)m->w[1];
        return APP_OK;
    }
    if (m->w[0] != APP_IN_GET) return SYS_EINVAL;
    uint32_t k = port_crit_enter();
    if (a->head != a->tail) {
        struct inapp_ev e = a->q[a->tail % INAPP_Q];
        a->tail++;
        m->w[1] = 1; m->w[2] = e.key; m->w[3] = e.type; m->w[4] = e.t_ms; m->w[5] = (uint32_t)(int32_t)e.detents;
    } else {
        m->w[1] = 0;
    }
    port_crit_exit(k);
    return APP_OK;
}

void inapp_init(struct inapp *a, struct appsrv *srv)
{
    uint8_t *p = (uint8_t *)a;
    for (unsigned i = 0; i < sizeof *a; i++) p[i] = 0;
    a->srv = srv;
    appsrv_add(srv, APP_CAP_INPUT, serve, a);
}

void inapp_clear(struct inapp *a)
{
    uint32_t k = port_crit_enter();
    a->head = a->tail = 0;
    a->mute = a->down;
    a->wheel = 0;
    port_crit_exit(k);
}

void inapp_push(struct inapp *a, uint8_t key, uint8_t type, int16_t detents, uint32_t t_ms)
{
    uint32_t bit = key < 32u ? 1u << key : 0u, k = port_crit_enter();
    if (type == APP_IN_PRESS) { a->down |= bit; a->mute &= ~bit; }
    if (type == APP_IN_RELEASE) a->down &= ~bit;
    if (a->mute & bit) {
        port_crit_exit(k);
        return;
    }
    /* the last two places are for releases (two keys at most are down): that of a press in the queue always fits. A press without
       room takes the rest of it along */
    if (a->head - a->tail < INAPP_Q - (type == APP_IN_RELEASE ? 0u : 2u)) {
        a->q[a->head % INAPP_Q] = (struct inapp_ev){ key, type, detents, t_ms };
        a->head++;
    } else {
        a->dropped++;
        if (type == APP_IN_PRESS) a->mute |= bit;
    }
    port_crit_exit(k);
    appsrv_signal(a->srv, APP_EV_INPUT);
}

uint32_t inapp_age(const struct inapp *a, uint32_t now_ms)
{
    uint32_t k = port_crit_enter();
    uint32_t age = a->head != a->tail ? now_ms - a->q[a->tail % INAPP_Q].t_ms : 0u;
    port_crit_exit(k);
    return age;
}

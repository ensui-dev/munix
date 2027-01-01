/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Endpoints: synchronous call / recv / reply (rendezvous).
 *
 *  - A caller blocks until a server has received its message and replied.
 *  - Callers queue on the endpoint by priority (FIFO among equals).
 *  - Priority inheritance: a server runs at least at the priority of the
 *    callers it has received (and not yet answered) and of the callers queued
 *    on the endpoint it last received on. One level only (a server calling
 *    another server does not pass its inherited priority on; M2 limit).
 *  - The reply token names the caller (id) and its call generation, so a stale
 *    or forged token is refused.
 * Design: specs architecture.md § 2.3, § 2.5.
 */
#include "kpriv.h"

static uint32_t token_of(const struct k_task *c)
{
    return ((uint32_t)c->gen << 8) | c->id;
}

static void copy_msg(k_msg_t *dst, const k_msg_t *src)
{
    for (unsigned i = 0; i < K_MSG_WORDS; i++)
        dst->w[i] = src->w[i];
}

static void queue_caller(struct k_endpoint *ep, struct k_task *c)
{
    struct k_task **pp = &ep->callers;
    while (*pp && (*pp)->prio >= c->prio)
        pp = &(*pp)->next;
    c->next = *pp;
    c->prev = 0;
    *pp = c;
}

static void unqueue_caller(struct k_endpoint *ep, struct k_task *c)
{
    for (struct k_task **pp = &ep->callers; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            c->next = 0;
            return;
        }
}

/* The priority a server should run at now. */
static uint8_t server_prio(const struct k_task *s)
{
    uint8_t p = s->base_prio;
    for (const struct k_task *c = s->served; c; c = c->served_next)
        if (c->prio > p)
            p = c->prio;
    if (s->ep && s->ep->owner == s && s->ep->callers && s->ep->callers->prio > p)
        p = s->ep->callers->prio;
    return p;
}

/* Server s takes caller c: copy the request, hand out the token. */
static void take_caller(struct k_task *s, struct k_task *c, k_msg_t *req, uint32_t *token)
{
    copy_msg(req, c->msg_in);
    if (c->stamp) {                             /* only now, in the server's memory: the request lies on the app's stack */
        req->w[0] = (req->w[0] & 0x00FFFFFFu) | c->stamp << 24;
        c->stamp = 0;
    }
    if (token)
        *token = token_of(c);
    c->state = K_WAIT_REPLY;
    c->served_next = s->served;
    s->served = c;
}

int k_call(struct k_endpoint *ep, const k_msg_t *req, k_msg_t *rep)
{
    if (!ep || !req || !rep)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    struct k_task *me = k_cur;
    me->msg_in = req;
    me->msg_out = rep;
    me->ep = ep;
    me->gen++;
    sched_block(K_WAIT_SEND, K_FOREVER);
    struct k_task *s = ep->server;
    if (s) {                                    /* a server is waiting: hand over */
        ep->server = 0;
        take_caller(s, me, s->msg_out, s->token_out);
        sched_wake(s, K_OK);
        sched_set_prio(s, server_prio(s));
    } else {
        queue_caller(ep, me);
        if (ep->owner && ep->owner->state != K_EXITED)
            sched_set_prio(ep->owner, server_prio(ep->owner));
    }
    port_crit_exit(c);
    return me->ret;                             /* resumes here after the reply */
}

int k_recv(struct k_endpoint *ep, k_msg_t *req, uint32_t *token)
{
    if (!ep || !req)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    struct k_task *me = k_cur;
    if (ep->server && ep->server != me) {       /* one receiver per endpoint */
        port_crit_exit(c);
        return K_ESTATE;
    }
    ep->owner = me;
    me->ep = ep;
    struct k_task *caller = ep->callers;
    if (caller) {
        ep->callers = caller->next;
        caller->next = 0;
        take_caller(me, caller, req, token);
        sched_set_prio(me, server_prio(me));
        port_crit_exit(c);
        return K_OK;
    }
    me->msg_out = req;
    me->token_out = token;
    ep->server = me;
    sched_block(K_WAIT_RECV, K_FOREVER);
    port_crit_exit(c);
    return me->ret;
}

int k_reply(uint32_t token, const k_msg_t *rep)
{
    if (!rep)
        return K_EINVAL;
    unsigned id = token & 0xFFu;
    if (id >= K_MAX_TASKS)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    struct k_task *me = k_cur;
    struct k_task *caller = k_tasks[id];
    struct k_task **pp = &me->served;
    while (*pp && *pp != caller)
        pp = &(*pp)->served_next;
    if (!caller || !*pp || caller->state != K_WAIT_REPLY ||
        token_of(caller) != token) {
        port_crit_exit(c);
        return K_EINVAL;
    }
    *pp = caller->served_next;
    caller->served_next = 0;
    copy_msg(caller->msg_out, rep);
    caller->ep = 0;
    sched_wake(caller, K_OK);
    sched_set_prio(me, server_prio(me));
    port_crit_exit(c);
    return K_OK;
}

struct k_task *k_caller(uint32_t token)
{
    unsigned id = token & 0xFFu;
    if (id >= K_MAX_TASKS)
        return 0;
    uint32_t c = port_crit_enter();
    struct k_task *caller = k_tasks[id], *found = 0;
    for (struct k_task *t = k_cur->served; t; t = t->served_next)
        if (t == caller && caller->state == K_WAIT_REPLY && token_of(caller) == token)
            found = caller;
    port_crit_exit(c);
    return found;
}

void ipc_reprio(struct k_task *s)
{
    sched_set_prio(s, server_prio(s));
}

void k_ep_init(struct k_endpoint *ep)
{
    ep->server = 0;
    ep->callers = 0;
    ep->owner = 0;
}

/* A wait ended without its event (timeout). M2 calls have no timeout, so this
 * only undoes a queued call or a pending receive for future use. */
void ipc_cancel(struct k_task *t)
{
    if (t->state == K_WAIT_SEND && t->ep)
        unqueue_caller(t->ep, t);
    else if (t->state == K_WAIT_RECV && t->ep && t->ep->server == t)
        t->ep->server = 0;
}

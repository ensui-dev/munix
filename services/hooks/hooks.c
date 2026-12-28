/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Hooks into a firmware's main loop: munix/hooks.h. */
#include "munix/hooks.h"

static struct svc_hook *first;
static uint8_t stopped;

void hooks_add(struct svc_hook *h)
{
    if (h->on) return;
    h->on = 1;
    h->next = 0;
    struct svc_hook **p = &first;
    while (*p) p = &(*p)->next;
    *p = h;
}

void hooks_run(uint32_t t)
{
    if (stopped) return;
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->tick && t - h->last_ms >= h->every_ms) {
            h->last_ms = t;
            h->tick(h->ctx, t);
        }
}

void hooks_status(void)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->status) h->status(h->ctx);
}

void hooks_stopping(void)
{
    if (stopped) return;
    stopped = 1;
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->stopping) h->stopping(h->ctx);
}

int hooks_busy(void)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->busy && h->busy(h->ctx)) return 1;
    return 0;
}

void hooks_setting(uint16_t key)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->setting) h->setting(h->ctx, key);
}

void hooks_keep(void)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->keep) h->keep(h->ctx);
}

void hooks_card(int in)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->card) h->card(h->ctx, in);
}

void hooks_off(void)
{
    for (struct svc_hook *h = first; h; h = h->next)
        if (h->off) h->off(h->ctx);
}

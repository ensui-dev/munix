/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* The display's light. See munix/light.h. */
#include "munix/light.h"

static uint8_t pct(unsigned p) { return (uint8_t)(p > 100u ? 100u : p); }

void light_init(struct light *l, void (*show)(unsigned percent), unsigned saved, unsigned start)
{
    *l = (struct light){ .show = show, .start = pct(start), .set = pct(saved) };
}

unsigned light_now(const struct light *l)
{
    if (!l->on) return 0;
    if (l->trying) return l->try_pct;
    return l->set || l->chosen ? l->set : l->start;
}

void light_choose(struct light *l, unsigned percent)
{
    if (l->trying || pct(percent) != l->set) l->chosen = 1;   /* the same without a trial: sent along with something else */
    l->set = pct(percent);
    l->trying = 0;
    l->news = 1;
}

void light_saved(struct light *l, unsigned percent)
{
    l->set = pct(percent);
    l->news = 1;
}

void light_try(struct light *l, unsigned percent, uint32_t ms, uint32_t now)
{
    l->trying = 0;                               /* light_step() may come between two of these */
    l->try_pct = pct(percent);
    l->try_end = now + ms;
    l->trying = ms != 0;
    l->news = 1;
}

void light_on(struct light *l, int on)
{
    l->on = on != 0;
    if (!on) l->trying = 0;
    l->news = 0;
    l->show(light_now(l));
}

void light_step(struct light *l, uint32_t now)
{
    if (l->trying && (int32_t)(now - l->try_end) >= 0) {
        l->trying = 0;
        l->news = 1;
    }
    if (!l->on || !l->news) return;
    l->news = 0;
    l->show(light_now(l));
}

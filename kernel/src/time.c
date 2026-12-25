/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Timers, tickless: one list sorted by deadline; the port's single hardware
 * deadline is always set to the earliest entry, and nothing runs while no
 * timer is due. A timer either posts notification bits to a task (periodic or
 * one-shot) or, with bits == 0, ends the blocking wait of its task (timeout).
 * Design: specs architecture.md § 2.6.
 */
#include "kpriv.h"

static struct k_timer *active;

static void reprogram(void)
{
    port_deadline(active ? active->deadline : K_TIME_NEVER);
}

void timer_reset_all(void)
{
    active = 0;
}

void timer_insert(struct k_timer *tm)
{
    if (tm->active)
        timer_remove(tm);
    struct k_timer **pp = &active;
    while (*pp && (*pp)->deadline <= tm->deadline)
        pp = &(*pp)->next;
    tm->next = *pp;
    *pp = tm;
    tm->active = 1;
    if (active == tm)
        reprogram();
}

void timer_remove(struct k_timer *tm)
{
    if (!tm->active)
        return;
    int was_first = active == tm;
    for (struct k_timer **pp = &active; *pp; pp = &(*pp)->next)
        if (*pp == tm) {
            *pp = tm->next;
            break;
        }
    tm->next = 0;
    tm->active = 0;
    if (was_first)
        reprogram();
}

static void expire(struct k_timer *tm)
{
    struct k_task *t = tm->task;
    if (!t) {                                   /* the watchdog timer (k_wd_kick_interval) */
        if (tm->bits)
            k_wd_timer_kick();
        return;
    }
    if (tm->bits) {
        notify_post(t, tm->bits);
        return;
    }
    /* timeout of a blocking wait */
    switch (t->state) {
    case K_SLEEP:
        sched_wake(t, K_OK);
        break;
    case K_PARKED:
        sched_wake(t, K_ETIMEOUT);
        break;
    case K_WAIT_NOTIFY:
        if (t->notify_out)
            *t->notify_out = 0;
        sched_wake(t, K_ETIMEOUT);
        break;
    case K_WAIT_SEND:
    case K_WAIT_RECV:
        ipc_cancel(t);
        sched_wake(t, K_ETIMEOUT);
        break;
    default:
        break;
    }
}

void k_timer_isr(void)
{
    uint32_t c = port_crit_enter();
    k_time_t now = port_now();
    while (active && active->deadline <= now) {
        struct k_timer *tm = active;
        active = tm->next;
        tm->next = 0;
        tm->active = 0;
        if (tm->period) {
            tm->deadline += tm->period;
            if (tm->deadline <= now)            /* fell behind: skip missed periods */
                tm->deadline = now + tm->period;
            timer_insert(tm);
        }
        expire(tm);
    }
    reprogram();
    port_crit_exit(c);
}

void k_timer_start(struct k_timer *tm, struct k_task *t, uint32_t bits,
                   uint32_t first, uint32_t period)
{
    if (!tm || !t || !bits)
        return;
    uint32_t c = port_crit_enter();
    timer_remove(tm);
    tm->task = t;
    tm->bits = bits;
    tm->period = period;
    tm->deadline = port_now() + first;
    timer_insert(tm);
    port_crit_exit(c);
}

void k_timer_stop(struct k_timer *tm)
{
    uint32_t c = port_crit_enter();
    timer_remove(tm);
    port_crit_exit(c);
}

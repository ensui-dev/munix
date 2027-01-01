/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Host stand-in for the CPU port and the SoC time driver: no real context
 * switch. A test plays the role of the CPU: it calls kernel functions "as" the
 * current task, then fake_switch() runs the scheduler the way PendSV would.
 */
#include "fake_port.h"

int fake_crit_depth;
int fake_switch_pending;
k_time_t fake_time;
k_time_t fake_deadline = K_TIME_NEVER;
int fake_kicks;
int fake_now_reads, fake_deadline_sets;
k_time_t fake_deadline_now;

uint32_t port_crit_enter(void) { return (uint32_t)fake_crit_depth++; }
void port_crit_exit(uint32_t old) { fake_crit_depth = (int)old; }
void port_switch_request(void) { fake_switch_pending = 1; }
void port_task_regs(struct k_task *t, const uint32_t *r) { (void)t; (void)r; }
void port_task_init(struct k_task *t, void (*entry)(void *), void *arg)
{
    (void)entry; (void)arg;
    t->sp = t->stack_base + t->stack_words;
}
void port_start(struct k_task *first) { (void)first; for (;;) ; }
k_time_t port_now(void) { fake_now_reads++; return fake_time; }
void port_deadline(k_time_t when, k_time_t now)
{
    fake_deadline_sets++;
    fake_deadline_now = now;
    fake_deadline = when;
}
void port_idle_wait(void) { }
void port_wd_kick(void) { fake_kicks++; }

struct k_task *fake_switch(void)
{
    fake_switch_pending = 0;
    return k_switch(k_current());
}

void fake_advance(k_time_t ticks)
{
    fake_time += ticks;
    if (fake_deadline != K_TIME_NEVER && fake_time >= fake_deadline)
        k_timer_isr();
}

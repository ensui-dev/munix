/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/* Kernel-internal interfaces between sched.c, ipc.c and time.c. */
#ifndef MUNIX_KPRIV_H
#define MUNIX_KPRIV_H

#include "munix/kernel.h"
#include "munix/port.h"

#define K_RET_PENDING   1               /* ret while a blocking call is in progress */

extern struct k_task *k_cur;            /* running task (read by the port's switch code) */
extern struct k_task *k_tasks[K_MAX_TASKS];

/* scheduler (call with the critical section held) */
void sched_ready(struct k_task *t);
void sched_unready(struct k_task *t);
void sched_set_prio(struct k_task *t, uint8_t prio);
void sched_block(uint8_t state, uint32_t timeout);
void sched_wake(struct k_task *t, int32_t ret);
void sched_preempt_check(void);
uint8_t sched_top_prio(void);

/* notifications */
void notify_post(struct k_task *t, uint32_t bits);

/* IPC: a blocked task's wait ended by timeout or teardown */
void ipc_cancel(struct k_task *t);
/* IPC: a server's set of callers changed outside ipc.c: recompute its inherited priority */
void ipc_reprio(struct k_task *s);

/* watchdog: the kick from the watchdog timer's expiry */
void k_wd_timer_kick(void);

/* timers */
void timer_insert(struct k_timer *tm, k_time_t now);
void timer_remove(struct k_timer *tm);
void timer_reset_all(void);
extern uint32_t timer_isr_ticks;

#endif /* MUNIX_KPRIV_H */

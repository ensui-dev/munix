/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) the MUNIX contributors */
/*
 * Tasks and the scheduler: fixed priority, pre-emptive, O(1).
 * One circular doubly linked ready list per priority plus a 32-bit bitmap;
 * the running task stays at the head of its list while it runs.
 * Design: specs architecture.md § 2.3, § 2.4.
 */
#include "kpriv.h"

struct k_task *k_cur;
struct k_task *k_tasks[K_MAX_TASKS];
volatile uint32_t k_switch_count;

static struct k_task *rq[K_PRIO_LEVELS];
static uint32_t rq_bitmap;
static unsigned ntasks;

static struct k_task idle_task;
static uint32_t idle_stack[128] __attribute__((aligned(8)));

uint8_t sched_top_prio(void)
{
    return rq_bitmap ? (uint8_t)(31u - (unsigned)__builtin_clz(rq_bitmap)) : 0u;
}

/* Insert t into its priority's ready list: at the tail, or at the head (the
 * running task keeps running when its priority changes). */
static void rq_insert(struct k_task *t, int at_head)
{
    struct k_task **head = &rq[t->prio];
    if (!*head) {
        t->next = t->prev = t;
        *head = t;
        rq_bitmap |= 1u << t->prio;
    } else {
        struct k_task *h = *head;
        t->next = h;
        t->prev = h->prev;
        h->prev->next = t;
        h->prev = t;
        if (at_head)
            *head = t;
    }
}

void sched_ready(struct k_task *t)
{
    rq_insert(t, 0);
    t->state = K_READY;
}

void sched_unready(struct k_task *t)
{
    struct k_task **head = &rq[t->prio];
    if (t->next == t) {
        *head = 0;
        rq_bitmap &= ~(1u << t->prio);
    } else {
        t->prev->next = t->next;
        t->next->prev = t->prev;
        if (*head == t)
            *head = t->next;
    }
    t->next = t->prev = 0;
}

/* A higher-priority task is ready: switch at the end of the critical section. */
void sched_preempt_check(void)
{
    if (k_cur && rq_bitmap && sched_top_prio() > k_cur->prio)
        port_switch_request();
    else if (k_cur && k_cur->state != K_READY)
        port_switch_request();
}

void sched_set_prio(struct k_task *t, uint8_t prio)
{
    if (t->prio == prio)
        return;
    if (t->state == K_READY) {
        sched_unready(t);
        t->prio = prio;
        rq_insert(t, t == k_cur);
        t->state = K_READY;
    } else {
        t->prio = prio;
    }
    sched_preempt_check();
}

/* Block the running task. timeout = K_FOREVER for none. */
void sched_block(uint8_t state, uint32_t timeout)
{
    struct k_task *t = k_cur;
    sched_unready(t);
    t->state = state;
    t->ret = K_RET_PENDING;
    if (timeout != K_FOREVER) {
        t->timeout.task = t;
        t->timeout.bits = 0;                    /* 0 bits = a timeout, not a notification */
        t->timeout.period = 0;
        t->timeout.deadline = port_now() + timeout;
        timer_insert(&t->timeout);
    }
    port_switch_request();
}

void sched_wake(struct k_task *t, int32_t ret)
{
    if (t->timeout.active)
        timer_remove(&t->timeout);
    t->ret = ret;
    sched_ready(t);
    sched_preempt_check();
}

/* Called by the port's context switch, with the critical section held. */
struct k_task *k_switch(struct k_task *cur)
{
    (void)cur;
    struct k_task *next = rq[sched_top_prio()];
    if (next != k_cur)
        k_switch_count++;
    k_cur = next;
    return next;
}

static void task_name(struct k_task *t, const char *n)
{
    unsigned i = 0;
    for (; n && n[i] && i < K_NAME_LEN - 1; i++)
        t->name[i] = n[i];
    for (; i < K_NAME_LEN; i++)
        t->name[i] = 0;
}

void k_init(void)
{
    for (unsigned i = 0; i < K_PRIO_LEVELS; i++)
        rq[i] = 0;
    for (unsigned i = 0; i < K_MAX_TASKS; i++)
        k_tasks[i] = 0;
    rq_bitmap = 0;
    ntasks = 0;
    k_cur = 0;
    k_switch_count = 0;
    timer_reset_all();
}

struct k_task *k_task_create(struct k_task *t, const struct k_task_def *def)
{
    if (!t || !def || !def->entry || !def->stack || def->stack_words < 32 ||
        def->prio >= K_PRIO_LEVELS || ntasks >= K_MAX_TASKS)
        return 0;
    uint8_t *p = (uint8_t *)t;
    for (size_t i = 0; i < sizeof *t; i++)
        p[i] = 0;
    t->id = (uint8_t)ntasks;
    k_tasks[ntasks++] = t;
    task_name(t, def->name);
    t->base_prio = t->prio = def->prio;
    t->stack_base = def->stack;
    t->stack_words = def->stack_words;
    for (uint32_t i = 0; i < def->stack_words; i++)
        def->stack[i] = 0x57AC57ACu;            /* stack watermark */
    port_task_init(t, def->entry, def->arg);
    uint32_t c = port_crit_enter();
    sched_ready(t);
    port_crit_exit(c);
    return t;
}

static void idle_entry(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t c = port_crit_enter();
        int ok = k_wd_all_ok(port_now());
        port_crit_exit(c);
        if (ok)
            port_wd_kick();
        port_idle_wait();
    }
}

void k_start(void)
{
    static const struct k_task_def idle_def = {
        .name = "idle", .entry = idle_entry, .stack = idle_stack,
        .stack_words = sizeof idle_stack / sizeof idle_stack[0], .prio = K_PRIO_IDLE,
    };
    k_task_create(&idle_task, &idle_def);
    port_start(rq[sched_top_prio()]);
}

struct k_task *k_self(void) { return k_cur; }
struct k_task *k_current(void) { return k_cur; }

void k_yield(void)
{
    uint32_t c = port_crit_enter();
    struct k_task *t = k_cur;
    if (rq[t->prio] == t && t->next != t) {
        rq[t->prio] = t->next;                  /* rotate: t moves to the tail */
        port_switch_request();
    }
    port_crit_exit(c);
}

void k_exit(void)
{
    uint32_t c = port_crit_enter();
    sched_unready(k_cur);
    k_cur->state = K_EXITED;
    port_switch_request();
    port_crit_exit(c);
    for (;;)
        ;
}

void k_sleep(uint32_t ticks)
{
    if (ticks == 0) {
        k_yield();
        return;
    }
    uint32_t c = port_crit_enter();
    sched_block(K_SLEEP, ticks == K_FOREVER ? K_FOREVER - 1u : ticks);
    port_crit_exit(c);
}

k_time_t k_now(void) { return port_now(); }

/* ---- notifications -------------------------------------------------------- */

void notify_post(struct k_task *t, uint32_t bits)
{
    t->notify_pending |= bits;
    if (t->state == K_WAIT_NOTIFY && (t->notify_pending & t->notify_mask)) {
        uint32_t got = t->notify_pending & t->notify_mask;
        t->notify_pending &= ~got;
        if (t->notify_out)
            *t->notify_out = got;
        sched_wake(t, K_OK);
    }
}

void k_signal(struct k_task *t, uint32_t bits)
{
    if (!t || !bits)
        return;
    uint32_t c = port_crit_enter();
    notify_post(t, bits);
    port_crit_exit(c);
}

int k_wait(uint32_t mask, uint32_t timeout, uint32_t *got)
{
    if (!mask)
        return K_EINVAL;
    uint32_t c = port_crit_enter();
    struct k_task *t = k_cur;
    uint32_t have = t->notify_pending & mask;
    if (have) {
        t->notify_pending &= ~have;
        if (got)
            *got = have;
        port_crit_exit(c);
        return K_OK;
    }
    if (timeout == K_NOWAIT) {
        port_crit_exit(c);
        return K_ETIMEOUT;
    }
    t->notify_mask = mask;
    t->notify_out = got;
    sched_block(K_WAIT_NOTIFY, timeout);
    port_crit_exit(c);
    return t->ret;                              /* resumes here once woken */
}

/* ---- watchdog -------------------------------------------------------------- */

void k_wd_register(struct k_task *t, uint32_t period)
{
    uint32_t c = port_crit_enter();
    t->wd_period = period;
    t->wd_last = port_now();
    port_crit_exit(c);
}

void k_wd_checkin(void)
{
    uint32_t c = port_crit_enter();
    k_cur->wd_last = port_now();
    port_crit_exit(c);
}

static struct k_timer wd_wake;                  /* no task, no bits: only wakes WFI */

void k_wd_kick_interval(uint32_t ticks)
{
    uint32_t c = port_crit_enter();
    timer_remove(&wd_wake);
    if (ticks) {
        wd_wake.task = 0;
        wd_wake.bits = 0;
        wd_wake.period = ticks;
        wd_wake.deadline = port_now() + ticks;
        timer_insert(&wd_wake);
    }
    port_crit_exit(c);
}

int k_wd_all_ok(k_time_t now)
{
    for (unsigned i = 0; i < ntasks; i++) {
        struct k_task *t = k_tasks[i];
        if (t && t->wd_period && t->state != K_EXITED && now - t->wd_last > t->wd_period)
            return 0;
    }
    return 1;
}
